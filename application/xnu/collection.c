/* XNU kernel collection, carried inside the boot image.
 *
 * A prelinked collection is 80.09 MB, far more than a boot image may claim in
 * its declared front: that front has to end before the stock vbmeta. The
 * loader therefore ships it in the spare tail of its own v4 kernel slot, LZMA
 * compressed to 16.10 MB (build/augment-payload.py), which the vendor
 * bootloader decompresses into DRAM together with the rest of the slot. This
 * module finds that trailer at __image_end and inflates it in place.
 *
 * It used to read the same bytes back from the first megabyte of `xnu`
 * through the inherited UFS stack. That path is gone: see the comment on
 * lk_xnu_collection_payload below for the record that removed it.
 *
 * Progress goes to the Log window (lk_logdisk_line), not to sticky slots: the
 * panel and the ramoops ring die with the reset, the partition does not.
 */
#include <lk/xnu_payload.h>
#include <lk/xnu_logdisk.h>
#include <lk/xnu_embedded.h>
#include <lk/memory_map.h>
#include <lk/endian.h>
#include <lk/boot.h>
#include <lk/platform.h>
#include <lk/log.h>

#define COLLECTION_VERSION 1U
/* First four bytes of the YUKXNU01 container the trailer holds. */
#define COLLECTION_CONTAINER_MAGIC 0x584b5559U /* "YUKX", little endian */
/* Reported sizes are decimal MB, the same unit the docs use. */
#define MB (1000ULL * 1000ULL)

/* 0 = the collection was handed over, 1 = no hook on this platform,
 * 10 = the boot image carries no trailer, 11 = the inflate refused,
 * 12 = the inflate produced something that is not a YUKXNU01 container.
 * The value travels into the boot arguments so the kernel log names it. */
/* Hidden: a default-visibility global lands in .got through the cross-unit
 * reference, and the loader's linker script forbids GOT entries (it has no
 * dynamic relocator). */
__attribute__((visibility("hidden"))) int lk_xnu_collection_status = 1;
/* An integer, not a char*: a pointer initialised with a string literal is an
 * R_AARCH64_ABS64 relocation, and check-image.py forbids absolute pointers
 * (the loader runs from a fixed physical base with no relocator). */
__attribute__((visibility("hidden"))) int lk_xnu_payload_source;

static lk_u32 kc_put(lk_u32 at, char *line, lk_u32 size, const char *text)
{
    for (lk_u32 i = 0; text && text[i] && at + 1 < size; ++i) line[at++] = text[i];
    return at;
}

static lk_u32 kc_put_dec(lk_u32 at, char *line, lk_u32 size, lk_u64 value)
{
    char digits[20];
    lk_u32 n = 0;
    if (!value) digits[n++] = '0';
    while (value && n < sizeof(digits)) { digits[n++] = (char)('0' + value % 10); value /= 10; }
    while (n && at + 1 < size) line[at++] = digits[--n];
    return at;
}

/* "kc: <tag> <number>" into the persistent loader log. */
static void kc_log(const char *tag, lk_u64 value)
{
    char line[80];
    lk_u32 at = kc_put(0, line, sizeof(line), "kc: ");
    at = kc_put(at, line, sizeof(line), tag);
    at = kc_put(at, line, sizeof(line), " ");
    at = kc_put_dec(at, line, sizeof(line), value);
    line[at] = 0;
    lk_logdisk_line(line);
}

static void kc_log_word(const char *tag)
{
    char line[80];
    lk_u32 at = kc_put(0, line, sizeof(line), "kc: ");
    at = kc_put(at, line, sizeof(line), tag);
    line[at] = 0;
    lk_logdisk_line(line);
}

/* 上一次启动死前留下的粘性槽记录，抄进 Log 窗口最后一块。
 *
 * 四个读取器早就在（platform/mediatek/MT6989/boot/early.c），菜单也在用它们，
 * 但只有在屏幕前的人能看见。这里把它们写成文字落到盘上：内核下一次启动只从
 * 窗口开头写，走不到最后一块，所以这份"死前快照"能一直留着。
 */
static void kc_prev_boot_page(void)
{
    static char text[3800];
    lk_u32 at = 0;
    at = kc_put(at, text, sizeof(text), "== prev boot page (from sticky slot 30) ==\n");
    const char *stages = lk_platform_previous_stages_all();
    if (stages) {
        at = kc_put(at, text, sizeof(text), "stages ");
        at = kc_put(at, text, sizeof(text), stages);
        at = kc_put(at, text, sizeof(text), "\n");
    }
    const char *status = lk_platform_previous_status();
    if (status) {
        at = kc_put(at, text, sizeof(text), "status ");
        at = kc_put(at, text, sizeof(text), status);
        at = kc_put(at, text, sizeof(text), "\n");
    }
    const char *panic = lk_platform_previous_panic();
    if (panic) {
        at = kc_put(at, text, sizeof(text), "panic ");
        at = kc_put(at, text, sizeof(text), panic);
        at = kc_put(at, text, sizeof(text), "\n");
    }
    const char *trace = lk_platform_previous_trace();
    if (trace) {
        at = kc_put(at, text, sizeof(text), "trace\n");
        at = kc_put(at, text, sizeof(text), trace);
        at = kc_put(at, text, sizeof(text), "\n");
    }
    if (at) {
        at = kc_put(at, text, sizeof(text), "== end ==\n");
        (void)lk_logdisk_tail_text(text, at);
    }
}

/* The collection has exactly one source now: the boot image's own tail.
 *
 * The `xnu` partition path that read the same 80 MB back through the inherited
 * UFS stack is gone on purpose, not because the payload changed. That read
 * never finished on this device: from v86 on the SoC reset 71-76 s into it
 * (44 MB was the best case), with every READ command completing without a
 * retry and without an error code, at 1.68 s per MiB; the two hardware-side
 * explanations were tried and neither moved the point of death - the TOPRGU
 * window in LENGTH (v88-v94) and the UFS link gear. A loader that must not
 * hang on storage cannot keep a path whose only observed behaviour is dying.
 *
 * So the loader inflates what the bootloader already placed in DRAM and
 * refuses to start XNU from anything else. If the trailer is missing, main.c
 * falls through to the embedded kernel / stock initrd, which is a boot failure
 * with a name in the log instead of a half-read window.
 *
 * Codes travel into the kernel boot arguments as yukino-kc-fail:
 *   0  handed over
 *  10  the boot image carries no collection trailer
 *  11  the trailer is there but the inflate refused (see kc: emb_st)
 *  12  the inflate produced bytes that are not a YUKXNU01 container
 */
struct lk_memory_range lk_xnu_collection_payload(struct lk_memory_map *map)
{
    if (!map) return (struct lk_memory_range){0};
    /* Arm the persistent loader log first: if the inflate kills the loader,
     * "begin" is the line that proves it got this far. */
    (void)lk_logdisk_arm();
    /* 先把上一次的死前记录钉到窗口最后一块，再开始写这次的日志。 */
    kc_prev_boot_page();
    kc_log_word("begin");
    struct lk_embedded_collection embedded;
    if (lk_embedded_collection_find(&embedded)) {
        lk_xnu_collection_status = 10;
        kc_log_word("emb_none");
        lk_puts("YukinoXNU: boot image carries no kernel collection\n");
        return (struct lk_memory_range){0};
    }
    struct lk_memory_range range;
    const lk_u64 started = lk_boot_uptime_ms();
    /* Not a fallback any more: if this fails there is nothing behind it. */
    lk_xnu_collection_status = 11;
    const int status = lk_embedded_collection_inflate(&embedded, map, &range);
    kc_log("emb_raw", embedded.raw);
    kc_log("emb_gz", embedded.compressed);
    kc_log("emb_st", (lk_u64)(status < 0 ? -status : 0));
    /* How long the 16 -> 80 MB inflate took, against the 136 s the same bytes
     * cost over UFS: it is the whole argument for the trailer. */
    kc_log("emb_t", lk_boot_uptime_ms() - started);
    if (status) {
        kc_log_word("emb_fail");
        lk_puts("YukinoXNU: kernel collection inflate failed\n");
        return (struct lk_memory_range){0};
    }
    const unsigned char *head = (const unsigned char *)(lk_uptr)range.base;
    const lk_u32 magic = lk_read_le32(head);
    /* The trailer holds the YUKXNU01 container itself. The 16-byte "YKKU"/
     * "YKKC" wrapper only ever existed on the `xnu` partition, to describe the
     * storage read, so it cannot be what comes out of the inflate: v96 checked
     * for it anyway and threw away a good decode (its own "kc: emb_bad" read
     * 0x584b5559, i.e. "YUKX"). Check the container header, same fields
     * payload.c insists on: magic, u32 version at 8, u32 header size at 12,
     * u64 total size at 16. */
    if (magic == COLLECTION_CONTAINER_MAGIC &&
        lk_read_le32(head + 8) == COLLECTION_VERSION &&
        lk_read_le32(head + 12) == LK_XNU_PAYLOAD_HEADER &&
        lk_read_le64(head + 16) == range.size) {
        lk_xnu_collection_status = 0;
        kc_log("emb", range.base);
        kc_log("ok", range.size);
        lk_puts("YukinoXNU: embedded collection ");
        lk_putdec(range.size / MB);
        lk_puts(" MB at ");
        lk_puthex(range.base);
        lk_puts("\n");
        return range;
    }
    lk_xnu_collection_status = 12;
    kc_log("emb_bad", magic);
    lk_puts("YukinoXNU: embedded collection is not a YUKXNU01 container\n");
    return (struct lk_memory_range){0};
}
