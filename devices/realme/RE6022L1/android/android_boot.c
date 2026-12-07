/* RE6022L1 Android chainload: the stock Android Image is carried inside this
 * loader image, so booting Android never depends on a storage read at boot
 * time. The build extracts the kernel slot of the captured stock boot image
 * (inputs/realme-RE6022L1/boot.base.img) and links it as .android_image; the
 * payload keeps the LZ4 legacy frame the stock bootloader ships, because
 * inflating it at build time would triple the image for no gain.
 *
 * The live FDT and the inherited initrd are passed through untouched. The
 * bootloader already assembled exactly the pair the stock kernel expects: the
 * vendor_boot ramdisk, the init_boot generic ramdisk, the bootconfig tail and
 * the chosen bootargs that name this slot. Rewriting them here would only
 * break what Android's first-stage init and the bootconfig parser agree on.
 *
 * Loading follows the observed stock layout: vendor_boot declares
 * kernel_addr = 0x40000000, which is where this loader itself runs, so the
 * decoded Image is staged above the Image's own footprint and a
 * position-independent stub copies it down to 0x40000000 and enters it with
 * x0 = live FDT, per the arm64 boot protocol.
 *
 * Addresses come from the live device tree, not from taste: the reserved
 * blocks that bracket the staging area are mblock-1 aee_debug_kinfo at
 * 0x48080000 (and everything above it: pstore, minirdump, BL31 at 0x48800000,
 * crypto_hw) and mblock-15 framebuffer far above. The staging window ends
 * below 0x48000000 on purpose, so the cached decode window never touches the
 * BL31 or pstore lines.
 *
 * The window is also declared to the memory plan before anything else can
 * claim it (lk_platform_staging_reserve): the XNU allocator takes the lowest
 * fitting range, which is exactly where this window sits. Leaving it free is
 * what made the kernel claim land across 0x42400000 and split the window, so
 * the boot was refused with "staging window is not usable RAM". */

#include <lk/boot.h>
#include <lk/lzma.h>
#include <lk/cpu.h>
#include <lk/decode_window.h>
#include <lk/fdt.h>
#include <lk/gzip.h>
#include <lk/log.h>
#include <lk/lz4.h>
#include <lk/platform.h>
#include <lk/types.h>

extern char __image_start[] __attribute__((visibility("hidden")));
extern char __image_end[] __attribute__((visibility("hidden")));
extern char __android_image_start[] __attribute__((visibility("hidden")));
extern char __android_image_end[] __attribute__((visibility("hidden")));
extern char lk_android_chain_stub[] __attribute__((visibility("hidden")));
extern char lk_android_chain_stub_end[] __attribute__((visibility("hidden")));
void lk_android_chain_entry(void *fdt, void *source, lk_u64 bytes,
                            void *entry, void *stub)
    __attribute__((noreturn, visibility("hidden")));

/* The UFS probe keeps its own diagnostics; this product file only decides
 * whether the menu entry can be committed and what the handoff does. */
void re6022l1_android_probe_notify(const struct lk_fdt *tree);
void re6022l1_android_probe_run(void);

/* 0 = leave the UFS controller exactly as the bootloader handed it over.
 *
 * This is required for the kernel, not a preference. The probe raises the link
 * itself from HCE=0, reads the GPT and boot_a, and leaves the controller and
 * the device in the state it negotiated. The kernel then runs its own
 * ufshcd probe on top of that state and the device answers with a PHY adapter
 * LINERESET, so the power mode change fails and no /dev/block ever appears:
 *
 *   Host UIC Error Code (PHY Adapter Layer): 80000010 ... LINERESET
 *   pwr ctrl cmd 0x2 failed, host upmcrs:0x5
 *   ufshcd_probe_hba: Failed setting power mode, err = 5  (link is broken)
 *   init: partition(s) not found after polling timeout: boot_a, super, ...
 *   Kernel panic - not syncing: Attempted to kill init!
 *
 * Set to 1 only to re-run the storage bring-up evidence, and expect Android to
 * stop at the first-stage mount afterwards. */
#define AB_PROBE_UFS 0

/* vendor_boot boot_a kernel_addr, read from the captured header. */
#define AB_LOAD 0x40000000ULL
/* First free 2 MiB-aligned address past the largest Image this toolchain
 * produces (0x40000000 + 0x23d0000), clear of every reserved block. */
#define AB_STAGE 0x42400000ULL
#define AB_STAGE_CAP 0x2400000ULL
/* The chain stub parks here; android_chain.S branches to whatever the caller
 * passes, and this address is not mapped by the decode window. */
#define AB_STUB 0x44800000ULL
#define AB_STUB_MAX 256ULL
/* Blocks that cover 0x40000000..AB_STUB: the loader, the staging window and
 * the decoder's own stack, and nothing beyond. */
#define AB_WINDOW_BLOCKS 36U
/* The stock Image declares text_offset = 0. */
#define AB_ENTRY AB_LOAD

static const unsigned char *payload;
static lk_u64 payload_bytes;
static int payload_format_memo;

enum { AB_FMT_NONE, AB_FMT_LZ4, AB_FMT_GZIP, AB_FMT_LZMA, AB_FMT_RAW };

/* Compressed payload container, byte-compatible with the corot chainloader:
 * "YKAL", text_offset (LE64), declared Image size (LE64), stream bytes
 * (LE64), then a plain LZMA1 alone stream. The header is 28 bytes. LZMA is
 * the only codec that fits both payloads inside the decompressed size this
 * loader has already proven (the stock Image alone is 34 MiB). */
#define AB_PAYLOAD_HEADER 28

static lk_u64 read_le64(const unsigned char *p)
{
    return (lk_u64)p[0] | (lk_u64)p[1] << 8 | (lk_u64)p[2] << 16 |
           (lk_u64)p[3] << 24 | (lk_u64)p[4] << 32 | (lk_u64)p[5] << 40 |
           (lk_u64)p[6] << 48 | (lk_u64)p[7] << 56;
}

static lk_u64 read_le32v(const unsigned char *p)
{
    return (lk_u64)p[0] | (lk_u64)p[1] << 8 | (lk_u64)p[2] << 16 |
           (lk_u64)p[3] << 24;
}

static int payload_header(const unsigned char **stream, lk_u64 *bytes)
{
    if (!payload || payload_bytes < AB_PAYLOAD_HEADER) return -1;
    if (payload[0] != 'Y' || payload[1] != 'K' || payload[2] != 'A' ||
        payload[3] != 'L') return -1;
    if (read_le64(payload + 4) != 0) return -1;
    lk_u64 declared = read_le64(payload + 12);
    lk_u64 stream_bytes = read_le64(payload + 20);
    if (!declared || declared > AB_STAGE_CAP) return -1;
    if (stream_bytes < 14 || stream_bytes > payload_bytes - AB_PAYLOAD_HEADER)
        return -1;
    *stream = payload + AB_PAYLOAD_HEADER;
    *bytes = stream_bytes;
    return 0;
}

/* Why the handoff refused, printed once the MMU is back off: a console write
 * with the window mapped would fault, because the framebuffer lives outside
 * the identity map. */
static const char *boot_refusal;

static int payload_format(void)
{
    if (payload_format_memo) return payload_format_memo;
    int format = AB_FMT_NONE;
    if (payload && payload_bytes >= 4 &&
        payload[0] == 0x02 && payload[1] == 0x21 &&
        payload[2] == 0x4c && payload[3] == 0x18)
        format = AB_FMT_LZ4;
    else if (payload && payload_bytes >= AB_PAYLOAD_HEADER &&
             payload[0] == 'Y' && payload[1] == 'K' && payload[2] == 'A' &&
             payload[3] == 'L')
        format = AB_FMT_LZMA;
    else if (payload && payload_bytes >= 3 &&
             payload[0] == 0x1f && payload[1] == 0x8b && payload[2] == 8)
        format = AB_FMT_GZIP;
    else if (payload && payload_bytes >= 64 && payload[56] == 'A' &&
             payload[57] == 'R' && payload[58] == 'M' && payload[59] == 'd')
        format = AB_FMT_RAW;
    payload_format_memo = format;
    return format;
}

static const char *format_name(int format)
{
    if (format == AB_FMT_LZ4) return "lz4";
    if (format == AB_FMT_GZIP) return "gzip";
    if (format == AB_FMT_LZMA) return "lzma";
    if (format == AB_FMT_RAW) return "raw";
    return "none";
}

/* A dtb or a reserved zone cannot overlap the copy window: the kernel would be
 * entered with its own device tree or the bootloader's ramdisk overwritten. */
static int overlaps(lk_u64 base, lk_u64 bytes, lk_u64 other, lk_u64 other_bytes)
{
    return bytes && other_bytes && base < other + other_bytes && other < base + bytes;
}

/* The Image header is only trustworthy after the magic matches, so every
 * field is read after that check. Returns 0 or a refusal reason. */
static const char *inspect_image(const unsigned char *image, lk_u64 bytes,
                                 lk_u64 *image_size)
{
    if (bytes < 64) return "decoded payload is shorter than an arm64 Image";
    if (read_le32v(image + 56) != 0x644d5241ULL)
        return "decoded payload is not an arm64 Image";
    if (read_le64(image + 8) != 0)
        return "Image wants a non-zero text_offset";
    /* The vendor kernel's own arch/arm64/kernel/head.S puts
     *     efi_signature_nop          // "special NOP to identity as PE/COFF"
     *     b   primary_entry          // the branch that actually starts Linux
     * at the image start, and efi-header.S defines that macro as
     *     ccmp x18, #0, #0xd, pl
     * "so its opcode forms the magic MZ signature required by UEFI". code0 is
     * therefore deliberately not a branch whenever CONFIG_EFI is on, and only
     * the second word branches. The stock MT6989 loader does not check at all;
     * accepting a branch in either of the first two words keeps the sanity test
     * without rejecting this kernel. */
    if ((read_le32v(image) & 0xfc000000ULL) != 0x14000000ULL &&
        (read_le32v(image + 4) & 0xfc000000ULL) != 0x14000000ULL)
        return "Image entry is not a branch";
    lk_u64 size = read_le64(image + 16);
    if (size < bytes) return "Image size is smaller than its payload";
    if (size > AB_STAGE_CAP) return "Image is larger than the staging window";
    *image_size = size;
    return 0;
}

static _Noreturn void refused(const char *reason)
{
    lk_puts("YukinoXNU: ");
    lk_puts(reason);
    lk_puts("\n");
    lk_platform_note_long(7, reason);
    /* A refusal is evidence, not a resting place: keep the counter armed so the
     * SoC resets in about ten seconds and the note survives the warm reset. */
    lk_platform_watchdog_arm();
    for (;;) __asm__ volatile("wfe");
}

void lk_platform_android_notify(struct lk_fdt *tree)
{
    re6022l1_android_probe_notify(tree);
}

int lk_platform_android_present(void)
{
    payload = (const unsigned char *)(lk_uptr)__android_image_start;
    payload_bytes = (lk_u64)(lk_uptr)__android_image_end -
                    (lk_u64)(lk_uptr)__android_image_start;
    /* The kernel that boots Android is in this image, so the storage path no
     * longer gates the entry; see AB_PROBE_UFS for why it stays off. */
#if AB_PROBE_UFS
    re6022l1_android_probe_run();
#endif
    return payload_bytes && payload_format() != AB_FMT_NONE;
}

const char *lk_platform_android_detail(void)
{
    if (!payload_bytes) return "no embedded kernel";
    if (payload_format() == AB_FMT_NONE) return "unknown kernel format";
    return 0;
}

/* The chainload stages the decoded Image at AB_STAGE and parks its copy stub
 * at AB_STUB, both at compile-time addresses the FDT never mentions. Declaring
 * them lets the plan exclude them before XNU's lowest-fit allocator looks for
 * RAM: without this the kernel claim lands immediately above this image and
 * eats the bottom of the staging window, which then fails the "usable RAM"
 * gate at boot time with no trace of the thief. */
int lk_platform_staging_reserve(struct lk_memory_range *ranges, lk_u32 capacity)
{
    if (!ranges || capacity < 2) return -1;
    /* Only when there is something to stage: a product built without an
     * Android payload must not lose 36 MiB of the plan to a window nobody
     * uses. The section bounds are link-time, so this works before
     * lk_platform_android_present() has parsed anything. */
    if ((lk_uptr)__android_image_end <= (lk_uptr)__android_image_start) return -1;
    ranges[0] = (struct lk_memory_range){AB_STAGE, AB_STAGE_CAP};
    ranges[1] = (struct lk_memory_range){AB_STUB, AB_STUB_MAX};
    return 2;
}

_Noreturn void lk_platform_android_boot(void *fdt, int recovery)
{
    const struct lk_fdt *tree = fdt;
    if (recovery)
        refused("Android recovery refused; bootargs rewrite not wired");
    if (!tree || !tree->data)
        refused("Android boot refused; live FDT unusable");

    /* The ramdisks must be the ones the bootloader placed: entering a kernel
     * without an initrd panics before anything can be logged. */
    lk_u64 initrd_start = 0, initrd_end = 0;
    if (lk_fdt_chosen_u64(tree, "linux,initrd-start", &initrd_start) ||
        lk_fdt_chosen_u64(tree, "linux,initrd-end", &initrd_end) ||
        !initrd_start || initrd_end <= initrd_start)
        refused("Android boot refused; live FDT has no usable initrd");

    int format = payload_format();
    if (!payload_bytes || format == AB_FMT_NONE)
        refused("Android boot refused; embedded kernel missing");
    /* A raw Image would need its declared .bss tail zeroed inside this loader's
     * own text, which only the copy stub can do safely. The stock slot is
     * compressed, so this stays a guard rather than a missing feature. */
    if (format == AB_FMT_RAW)
        refused("Android boot refused; raw payload cannot be staged");

    const lk_u64 lk_begin = (lk_u64)(lk_uptr)__image_start;
    const lk_u64 lk_end = (lk_u64)(lk_uptr)__image_end;
    const lk_u64 fdt_begin = (lk_u64)(lk_uptr)tree->data;
    const lk_u64 stage_end = AB_STAGE + AB_STAGE_CAP;

    if (overlaps(AB_STAGE, AB_STAGE_CAP, lk_begin, lk_end - lk_begin) ||
        overlaps(AB_STAGE, AB_STAGE_CAP, fdt_begin, tree->total_size) ||
        overlaps(AB_STAGE, AB_STAGE_CAP, initrd_start, initrd_end - initrd_start) ||
        overlaps(AB_STAGE, AB_STAGE_CAP, 0x48080000ULL, 0x10000ULL) ||
        overlaps(AB_STAGE, AB_STAGE_CAP, 0x48090000ULL, 0xe0000ULL) ||
        overlaps(AB_STAGE, AB_STAGE_CAP, 0x48800000ULL, 0x200000ULL))
        refused("Android boot refused; staging window is occupied");
    if (stage_end > initrd_start && AB_STAGE < initrd_start)
        refused("Android boot refused; staging window reaches the initrd");
    /* The staging window is a fixed bet on where this product's RAM sits; the
     * memory plan is the evidence that the bet is still true. It is also
     * reserved by this product at plan time, so it is expected to be outside
     * every usable range: "usable" means nobody claimed it, "owned" means the
     * only claim on it is ours. */
    if (!lk_platform_range_usable(AB_STAGE, AB_STAGE_CAP) &&
        !lk_platform_range_owned(AB_STAGE, AB_STAGE_CAP))
        refused("Android boot refused; staging window is not usable RAM");
    if (!lk_platform_range_usable(AB_STUB, AB_STUB_MAX) &&
        !lk_platform_range_owned(AB_STUB, AB_STUB_MAX))
        refused("Android boot refused; stub slot is not usable RAM");

    lk_puts("YukinoXNU: Android payload=");
    lk_puts(format_name(format));
    lk_puts(" bytes=");
    lk_putdec(payload_bytes);
    lk_puts(" initrd=");
    lk_puthex(initrd_start);
    lk_puts("-");
    lk_puthex(initrd_end);
    lk_puts(" stage=");
    lk_puthex(AB_STAGE);
    lk_puts("\n");

    /* Decode, validate and zero the Image's declared tail while the window is
     * mapped: the framebuffer is outside the identity map, so nothing here may
     * print. Everything is reported once the window is down again. */
    const unsigned char *source = (const unsigned char *)(lk_uptr)AB_STAGE;
    lk_u64 produced = 0;
    lk_u64 image_size = 0;
    lk_u64 t0 = lk_cpu_ticks();
    /* A range-coded 34 MiB Image takes about a second on the host and longer
     * on the device. The AP watchdog was re-armed when this boot was
     * committed, so reload it on both sides of the decode rather than hoping
     * the frame that started it is recent enough. */
    lk_platform_watchdog_pet();
    lk_decode_window_on(AB_WINDOW_BLOCKS);
    const unsigned char *stream = payload;
    lk_u64 stream_bytes = payload_bytes;
    int error = 0;
    if (format == AB_FMT_LZMA && payload_header(&stream, &stream_bytes))
        error = -1;
    else if (format == AB_FMT_LZ4)
        error = lk_lz4_legacy_decode(stream, stream_bytes,
                                     (void *)(lk_uptr)AB_STAGE, AB_STAGE_CAP, &produced);
    else if (format == AB_FMT_LZMA)
        error = lk_lzma_alone_decode(stream, stream_bytes,
                                     (void *)(lk_uptr)AB_STAGE, AB_STAGE_CAP, &produced);
    else
        error = lk_gzip_inflate(stream, stream_bytes,
                                (void *)(lk_uptr)AB_STAGE, AB_STAGE_CAP, &produced);
    if (error) {
        boot_refusal = error == -2 ? "payload magic mismatch"
                                   : "payload decode failed";
    } else if ((boot_refusal = inspect_image(source, produced, &image_size))) {
        /* inspect_image already names the reason. */
    } else {
        /* The Image's size covers text, rodata, data and bss; the compressed
         * stream stops at the end of data. The kernel expects the whole
         * footprint present and zero-filled, exactly as the stock loader
         * leaves it. */
        volatile unsigned char *tail =
            (volatile unsigned char *)(lk_uptr)(AB_STAGE + produced);
        for (lk_u64 i = produced; i < image_size; ++i) tail[i - produced] = 0;
    }
    lk_decode_window_off();
    lk_platform_watchdog_pet();
    lk_u64 t_decode = lk_cpu_ticks();
    if (boot_refusal)
        refused(boot_refusal);

    /* Copying to 0x40000000 destroys this loader, so first prove that the
     * bootloader really put us there: a wrong assumption would overwrite
     * unrelated firmware memory with a kernel image. */
    if (*(const volatile lk_u32 *)(lk_uptr)AB_LOAD !=
        *(const lk_u32 *)(const void *)__image_start)
        refused("Android boot refused; loader is not at kernel_addr");

    lk_u64 stub_bytes = (lk_u64)(lk_uptr)lk_android_chain_stub_end -
                        (lk_u64)(lk_uptr)lk_android_chain_stub;
    if (!stub_bytes || stub_bytes > AB_STUB_MAX)
        refused("Android boot refused; chain stub size unexpected");
    const unsigned char *stub_source =
        (const unsigned char *)(lk_uptr)lk_android_chain_stub;
    for (lk_u64 i = 0; i < stub_bytes; ++i)
        ((unsigned char *)(lk_uptr)AB_STUB)[i] = stub_source[i];

    lk_puts("YukinoXNU: Android Image decoded=");
    lk_putdec(produced);
    lk_puts(" size=");
    lk_putdec(image_size);
    lk_puts(" entry=");
    lk_puthex(AB_ENTRY);
    lk_puts(" decode_ms=");
    {
        lk_u32 frequency = lk_cpu_counter_frequency();
        lk_putdec(frequency ? lk_cpu_ticks_to_us(t_decode - t0, frequency) / 1000U : 0);
    }
    lk_puts("\n");

    char note[96];
    lk_u32 n = 0;
    {
        const char *text = "aboot image=";
        while (*text) note[n++] = *text++;
        char digits[20];
        unsigned count = 0;
        lk_u64 value = image_size;
        do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
        while (count) note[n++] = digits[--count];
        const char *tail = " fdt=1";
        while (*tail) note[n++] = *tail++;
    }
    lk_platform_note_long(7, note);

    /* Last note before control leaves this loader: if the next boot's pstore
     * holds "ab jump" and no kernel log, the handoff completed and the kernel
     * died before it could print. */
    lk_platform_note_long(7, "ab smc c2000115 entry fdt");
    lk_puts("YukinoXNU: Android entering stock kernel\n");
    lk_android_chain_entry((void *)(lk_uptr)tree->data, (void *)(lk_uptr)source,
                           image_size, (void *)(lk_uptr)AB_ENTRY,
                           (void *)(lk_uptr)AB_STUB);
}
