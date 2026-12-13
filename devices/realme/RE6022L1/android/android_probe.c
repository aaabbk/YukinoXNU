/* realme Neo7 (RMX5060 / MT6989) Android chainload, stage 1: read-only proof.
 *
 * The stock loader leaves the UFS link running, and the official kernel log
 * shows the kernel only taking it over ("device reset done", probe at 1.59 s),
 * so an inherited read needs no link training. This module takes the link,
 * walks the LUNs, finds the boot partition by GPT name and reads its header.
 * Nothing jumps anywhere: the menu entry stays unavailable until the read is
 * proven on hardware, and the result lands in a sticky slot so one boot
 * answers whether the storage path is usable.
 *
 * Partition names captured on the running device: boot_a = /dev/block/sdc41
 * (64 MiB), boot_b = /dev/block/sdc77, init_boot_a = sdc43, dtbo_a = sdc44.
 */
#include <lk/block.h>
#include <lk/boot.h>
#include <lk/cpu.h>
#include <lk/fdt.h>
#include <lk/log.h>
#include <lk/platform.h>
#include <lk/probe.h>
#include <lk/ufs.h>
#include <lk/xnu_logdisk.h>
#include <platform/ufs.h>

/* The host API requires a bounce window of at least LK_UFS_DMA_BYTES. LK runs
 * with the MMU and D-cache off, so this array's link address is already its DMA
 * address and the sync hook only has to order stores. */
/* The host API needs a staging window of at least LK_UFS_DMA_BYTES, which is
 * larger than the loader's whole 1 MiB ADR-reachable core (the linker enforces
 * that bound), so the window cannot be static storage. Claim two megabytes
 * right after this image instead, where the bootloader placed nothing of its
 * own, and refuse the probe if the window would touch the initrd, the ramoops
 * zone or the inherited framebuffer.
 */
/* Hidden: a default-visibility extern would land in .got, and the loader
 * forbids GOT entries because it never runs a dynamic relocator. */
extern char __core_end[] __attribute__((visibility("hidden")));
/* The embedded Android kernel rides past __core_end, so the scratch window has
 * to clear the whole loaded image, not just the loader's own data. */
extern char __image_end[] __attribute__((visibility("hidden")));
static unsigned char *dma;
static unsigned char scratch[8192] __attribute__((aligned(8)));

static int claim_dma(void)
{
    /* The staging window must not overlap anything the bootloader still owns.
     * Placing it right after this image was wrong: the initrd (63 MiB on this
     * product) starts immediately past the loader, so the overlap test refused
     * the window on every boot and the probe never ran. Put it past the initrd
     * instead, which is free RAM by construction, and fall back to the image
     * tail only when no initrd was located.
     */
    const lk_u64 alignment = 0x1fffffULL;
    lk_u64 base;
    if (lk_boot_status.initrd_end > lk_boot_status.initrd_start)
        base = (lk_boot_status.initrd_end + alignment) & ~alignment;
    else
        base = ((lk_u64)(lk_uptr)__image_end + alignment) & ~alignment;
    lk_u64 end = base + LK_UFS_DMA_BYTES;
    if (end <= base) return -1;
    if (lk_boot_status.initrd_end > lk_boot_status.initrd_start &&
        !(end <= lk_boot_status.initrd_start || base >= lk_boot_status.initrd_end)) return -2;
    if (!(end <= 0x48090000ULL || base >= 0x48170000ULL)) return -3;
    if (!(end <= 0xfd72f000ULL || base >= 0xfffff000ULL)) return -4;
    dma = (unsigned char *)(lk_uptr)base;
    return 0;
}

static struct lk_fdt tree_copy;
static int have_tree;
static int probed;
static char ufs_detail[160];   /* survives into the final summary line */
static lk_u32 ufs_stage;       /* last step reached, for the summary line */
/* Probe state at file scope: the probe runs exactly once, ufs_report has to see
 * the same objects on every exit path, and these structs are large enough that
 * keeping them off the stack is worth it on its own. */
static struct lk_ufs_host host;
static struct lk_ufs_device device;
static struct lk_block disk;
static struct lk_memory_range reg;
static struct lk_dma_io io;
static int io_ready;
/* Per-LUN outcome trace: one digit per enabled LUN, in LUN order.
 * 0 opened+GPT read, 1 TUR refused, 2 open refused, 3 no boot_a, 4 read failed. */
static char ufs_path[16];
static lk_u32 ufs_path_len, ufs_enabled, ufs_spec, ufs_manufacturer;
static int ufs_init_error;
static lk_u32 ufs_ua, ufs_start;
static lk_u64 ufs_part_first, ufs_part_blocks;
/* The carved iOS root partition, found by GPT name in the same scan. The
 * kernel collection lives at its first megabyte, so this address is separate
 * from the Android boot partition that this probe itself reads. A stock layout
 * has no such entry and leaves these zero. */
static lk_u64 xnu_part_first, xnu_part_blocks;
/* Link state line for the persistent record; filled by raise_link_gear(). */
static char gear_note[80];
static lk_u64 ufs_base;

static lk_u32 mmio_read(void *context, lk_u32 offset)
{
    (void)context;
    return *(volatile lk_u32 *)(lk_uptr)(ufs_base + offset);
}

static void mmio_write(void *context, lk_u32 offset, lk_u32 value)
{
    (void)context;
    __asm__ volatile("dmb oshst" ::: "memory");
    *(volatile lk_u32 *)(lk_uptr)(ufs_base + offset) = value;
    __asm__ volatile("dsb osh" ::: "memory");
}

static void dma_sync(void *context, lk_u32 offset, lk_u32 size, int cpu)
{
    (void)context; (void)offset; (void)size; (void)cpu;
    __asm__ volatile("dsb sy" ::: "memory");
}

static lk_u64 now_us(void *context)
{
    (void)context;
    return lk_cpu_ticks_to_us(lk_cpu_ticks(), lk_cpu_counter_frequency());
}

/* Every caller builds its diagnostic line in a fixed local array and then
 * hands it to a note slot that truncates at 220 bytes. The field list grew past
 * one of those arrays once already: a 216-byte line went into char[200] and
 * overwrote the saved return address, which is why the loader jumped into the
 * middle of its own note text. The writers therefore take the destination
 * capacity and stop writing instead of trusting the field list to stay short.
 * The last 24 bytes stay free for the separators the callers append by hand
 * and for the terminator. */
#define PUT_RESERVE 24U

static lk_u32 put(lk_u32 n, char *out, lk_u32 capacity, const char *text)
{
    while (*text && n + PUT_RESERVE < capacity) out[n++] = *text++;
    return n;
}

static lk_u32 put_dec(lk_u32 n, char *out, lk_u32 capacity, lk_u32 value)
{
    char tmp[10];
    lk_u32 digits = 0;
    if (n + PUT_RESERVE >= capacity) return n;
    do { tmp[digits++] = (char)('0' + value % 10U); value /= 10U; } while (value);
    while (digits && n + PUT_RESERVE < capacity) out[n++] = tmp[--digits];
    return n;
}

static lk_u32 put_hex(lk_u32 n, char *out, lk_u32 capacity, lk_u32 value)
{
    const char digits[] = "0123456789abcdef";
    if (n + PUT_RESERVE >= capacity) return n;
    for (int shift = 28; shift >= 0 && n + PUT_RESERVE < capacity; shift -= 4)
        out[n++] = digits[(value >> shift) & 15];
    return n;
}

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | ((lk_u32)p[1] << 8) | ((lk_u32)p[2] << 16) | ((lk_u32)p[3] << 24);
}

/* Register block in a sticky slot: {magic, count, base_lo, base_hi, words}.
 * Slots 0..2 and 6 are free on a successful boot (0 is a stage marker, 6 is
 * only used when the display capture refuses), so the whole storage path can
 * be reconstructed from one dump without another boot. */
#define BLOB_SLOT_BASE 0x480b0000UL
#define BLOB_STRIDE 0x1000UL
static void blob(lk_u32 slot, lk_u32 magic, lk_u64 base, lk_u32 words)
{
    volatile lk_u32 *out = (volatile lk_u32 *)(lk_uptr)(BLOB_SLOT_BASE +
                                                        (lk_uptr)(slot & 31) * BLOB_STRIDE);
    if (words > 250) words = 250;
    out[0] = magic;
    out[1] = words;
    out[2] = (lk_u32)base;
    out[3] = (lk_u32)(base >> 32);
    for (lk_u32 i = 0; i < words; ++i) {
        lk_u32 value = 0xdeadbeefU;
        (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(base + (lk_u64)i * 4), &value);
        out[4 + i] = value;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

#define UFS_AO 0x112b8000UL
#define UFS_PDN 0x112bb000UL

static lk_u32 window_read(void *context, lk_u32 offset)
{
    return *(volatile lk_u32 *)((lk_uptr)context + offset);
}

static void window_write(void *context, lk_u32 offset, lk_u32 value)
{
    *(volatile lk_u32 *)((lk_uptr)context + offset) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}


/* One place that records the outcome, so no early return can skip the report.
 * Slots: 4 summary, 7 host block after, 30 host block above 0x100 after,
 * 31 always-on syscon after. Blocks are written even on failure because the
 * post state is what names the refusing register.
 */
static void ufs_report(int status)
{
    if (io_ready && status) {
        /* The transport failed, so the request descriptor and the response UPIU
         * hold the reason (OCS byte, response code, sense). Slots 22/23 hold
         * the rolling trace, whose breadcrumbs have already served their
         * purpose by this point. */
        /* Slots 1/2, not 22/23: the rolling trace keeps writing 16..23 for the
         * rest of the boot and would erase these before pstore is read. */
        blob(1, 0x45474552U, io.physical, 16);              /* REGE: UTRD */
        blob(2, 0x46474552U, io.physical + 0x1200UL, 16);   /* REGF: response */
    }
    if (reg.base) {
        blob(7, 0x44474552U, reg.base, 0x100U / 4U);
        blob(30, 0x42474552U, reg.base + 0x100UL, 0x80U / 4U);
        blob(31, 0x43474552U, UFS_AO, 8U);
    }
    char line[256];
    lk_u32 n = put(0, line, sizeof(line), status ? "ufs fail stage=" : "ufs ok stage=");
    n = put_dec(n, line, sizeof(line), ufs_stage);
    if (status) {
        n = put(n, line, sizeof(line), " ref=");
        if (status < 0) n = put(n, line, sizeof(line), "-");
        n = put_dec(n, line, sizeof(line), (lk_u32)(status < 0 ? -status : status));
    }
    /* path and the host stage come first: the note slot truncates at 220 bytes
     * and these two decide what the next step is. */
    n = put(n, line, sizeof(line), " path=");
    if (ufs_path_len) { for (lk_u32 i = 0; i < ufs_path_len; ++i) line[n++] = ufs_path[i]; }
    else line[n++] = '-';
    n = put(n, line, sizeof(line), " htree=");
    line[n++] = (char)('0' + (have_tree ? 1 : 0));
    if (io_ready) {
        n = put(n, line, sizeof(line), " hst=");
        n = put_dec(n, line, sizeof(line), host.stage);
        n = put(n, line, sizeof(line), " hce=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x34));
        n = put(n, line, sizeof(line), " hcs=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x30));
        n = put(n, line, sizeof(line), " dbw=");
        n = put_dec(n, line, sizeof(line), host.db_wait_us);
        n = put(n, line, sizeof(line), " is=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x20));
        n = put(n, line, sizeof(line), " ocs=");
        n = put_dec(n, line, sizeof(line), host.ocs);
        n = put(n, line, sizeof(line), " ss=");
        n = put_dec(n, line, sizeof(line), host.scsi_status);
        n = put(n, line, sizeof(line), " sk=");
        n = put_dec(n, line, sizeof(line), host.sense_key);
        n = put(n, line, sizeof(line), " asc=");
        n = put_hex(n, line, sizeof(line), host.asc);
        line[n++] = '/';
        n = put_hex(n, line, sizeof(line), host.ascq);
    }
    n = put(n, line, sizeof(line), " part=");
    n = put_hex(n, line, sizeof(line), (lk_u32)ufs_part_first);
    line[n++] = '+';
    n = put_hex(n, line, sizeof(line), (lk_u32)ufs_part_blocks);
    n = put(n, line, sizeof(line), " ua=");
    n = put_dec(n, line, sizeof(line), ufs_ua);
    n = put(n, line, sizeof(line), " st=");
    n = put_dec(n, line, sizeof(line), ufs_start);
    n = put(n, line, sizeof(line), " init=");
    if (ufs_init_error < 0) n = put(n, line, sizeof(line), "-");
    n = put_dec(n, line, sizeof(line), (lk_u32)(ufs_init_error < 0 ? -ufs_init_error : ufs_init_error));
    n = put(n, line, sizeof(line), " en=");
    n = put_hex(n, line, sizeof(line), ufs_enabled);
    {
        lk_u32 wb = 0, wa = 0, ws = 0;
        (void)lk_platform_watchdog_words(&wb, &wa, &ws);
        n = put(n, line, sizeof(line), " wdt=");
        n = put_hex(n, line, sizeof(line), wb);
        line[n++] = '/';
        n = put_hex(n, line, sizeof(line), wa);
        line[n++] = '/';
        n = put_hex(n, line, sizeof(line), ws);
    }
    n = put(n, line, sizeof(line), " dma=");
    if (io_ready) n = put_hex(n, line, sizeof(line), (lk_u32)io.physical);
    line[n] = 0;
    if (ufs_detail[0]) {
        /* Cold-probe detail is longer than one line allows; it lives in its own
         * slot so both survive. */
        lk_platform_note_long(8, ufs_detail);
    }
    lk_platform_note_long(4, line);
}

/* Vendor power-mode change, already compiled into this loader for the kernel
 * side (platform/mediatek/MT6985/storage/ufs.c, adapted from uit's
 * ufs_mtk_pre_pwr_change + ufshcd_change_power_mode). The bootloader hands the
 * link over in a low gear; the kernel raises it during probe, and without the
 * same step here the loader reads 80 MB at a fraction of the device's speed.
 * Failure is recorded, never fatal: a slow read still boots. */
__attribute__((unused)) static void raise_link_gear(void)
{
    struct lk_ufs_power_state power;
    int error = mt6985_ufs_power(&io, &power, 5);
    lk_u32 n = put(0, gear_note, sizeof(gear_note), "kc: gear ");
    if (error) {
        n = put(n, gear_note, sizeof(gear_note), "fail st=");
        n = put_dec(n, gear_note, sizeof(gear_note), (lk_u32)(error < 0 ? -error : error));
    } else {
        n = put(n, gear_note, sizeof(gear_note), "mode=0x");
        n = put_hex(n, gear_note, sizeof(gear_note), power.mode);
        n = put(n, gear_note, sizeof(gear_note), " rx=G");
        n = put_dec(n, gear_note, sizeof(gear_note), power.rx_gear);
        n = put(n, gear_note, sizeof(gear_note), "x");
        n = put_dec(n, gear_note, sizeof(gear_note), power.rx_lanes);
        n = put(n, gear_note, sizeof(gear_note), " tx=G");
        n = put_dec(n, gear_note, sizeof(gear_note), power.tx_gear);
        n = put(n, gear_note, sizeof(gear_note), "x");
        n = put_dec(n, gear_note, sizeof(gear_note), power.tx_lanes);
    }
    gear_note[n] = 0;
    lk_puts("YukinoXNU: ");
    lk_puts(gear_note);
    lk_puts("\n");
}

static int ufs_probe(void)
{
    ufs_stage = 1;
    if (!have_tree) return -2;
    ufs_stage = 2;
    if (mt6989_ufs_resources(&tree_copy, &reg)) return -2;
    ufs_base = reg.base;
    ufs_stage = 3;
    int claimed = claim_dma();
    if (claimed) return claimed;
    io = (struct lk_dma_io){0};
    io.read32 = mmio_read;
    io.write32 = mmio_write;
    io.time_us = now_us;
    io.sync = dma_sync;
    io.memory = dma;
    io.physical = (lk_u64)(lk_uptr)dma;
    io.bytes = LK_UFS_DMA_BYTES;
    io_ready = 1;
    /* Snapshot first: when the takeover is refused, these five words say
     * which precondition failed (capability, version, enable, HCS, doorbell)
     * without another boot. */
    ufs_stage = 4;
    struct lk_ufs_snapshot snap;
    if (!lk_ufs_snapshot(&io, &snap)) {
        char line[64];
        lk_u32 n = put(0, line, sizeof(line), "ufs r ");
        n = put_hex(n, line, sizeof(line), snap.cap);    line[n++] = ' ';
        n = put_hex(n, line, sizeof(line), snap.version); line[n++] = ' ';
        n = put_hex(n, line, sizeof(line), snap.enable);  line[n++] = ' ';
        n = put_hex(n, line, sizeof(line), snap.status);  line[n++] = ' ';
        n = put_hex(n, line, sizeof(line), snap.doorbell);
        /* MT6985 decides "legacy queue vs vendor MCQ" from 0x28 bit 0, and the
         * IP generation from 0x2240. MT6989 has no such helper yet, so record
         * both words and decide from the value instead of assuming. */
        n = put(n, line, sizeof(line), " q=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x28));
        n = put(n, line, sizeof(line), " ip=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x2240));
        n = put(n, line, sizeof(line), " dma=");
        n = put_hex(n, line, sizeof(line), (lk_u32)io.physical);
        n = put(n, line, sizeof(line), " dbw=");
    n = put_dec(n, line, sizeof(line), host.db_wait_us);
    n = put(n, line, sizeof(line), " part=");
    n = put_hex(n, line, sizeof(line), (lk_u32)ufs_part_first);
    line[n++] = '+';
    n = put_hex(n, line, sizeof(line), (lk_u32)ufs_part_blocks);
    n = put(n, line, sizeof(line), " ua=");
    n = put_dec(n, line, sizeof(line), ufs_ua);
    n = put(n, line, sizeof(line), " st=");
    n = put_dec(n, line, sizeof(line), ufs_start);
    n = put(n, line, sizeof(line), " init=");
    if (ufs_init_error < 0) n = put(n, line, sizeof(line), "-");
    n = put_dec(n, line, sizeof(line), (lk_u32)(ufs_init_error < 0 ? -ufs_init_error : ufs_init_error));
    n = put(n, line, sizeof(line), " en=");
    n = put_hex(n, line, sizeof(line), ufs_enabled);
    {
        lk_u32 wb = 0, wa = 0, ws = 0;
        (void)lk_platform_watchdog_words(&wb, &wa, &ws);
        n = put(n, line, sizeof(line), " wdt=");
        n = put_hex(n, line, sizeof(line), wb);
        line[n++] = '/';
        n = put_hex(n, line, sizeof(line), wa);
        line[n++] = '/';
        n = put_hex(n, line, sizeof(line), ws);
    }
    n = put(n, line, sizeof(line), " spec=");
    n = put_hex(n, line, sizeof(line), ufs_spec);
    n = put(n, line, sizeof(line), " mf=");
    n = put_hex(n, line, sizeof(line), ufs_manufacturer);
    n = put(n, line, sizeof(line), " path=");
    if (ufs_path_len) { for (lk_u32 i = 0; i < ufs_path_len; ++i) line[n++] = ufs_path[i]; }
    else line[n++] = '-';
    n = put(n, line, sizeof(line), " ir=");
        n = put_hex(n, line, sizeof(line), (lk_u32)lk_boot_status.initrd_start);
        line[n++] = '-';
        n = put_hex(n, line, sizeof(line), (lk_u32)lk_boot_status.initrd_end);
        n = put(n, line, sizeof(line), " ce=");
        n = put_hex(n, line, sizeof(line), (lk_u32)(lk_uptr)__core_end);
        line[n] = 0;
        lk_platform_note_long(3, line);
    }
    /* Dump the three windows before touching anything: the host block, the
     * always-on clock/reset syscon and the power-down syscon. Together they
     * show whether the controller is gated off, held in reset, or simply left
     * disabled by the bootloader. */
    blob(0, 0x37474552U, reg.base, 0x100U / 4U);   /* REG7: UFS HCI 0x00..0xff */
    blob(1, 0x38474552U, UFS_AO, 0x80U / 4U);      /* REG8: ufscfg_ao */
    blob(2, 0x39474552U, UFS_PDN, 0x80U / 4U);     /* REG9: ufscfg_pdn */
    blob(6, 0x41474552U, 0x10005000UL + 0x200UL, 8U); /* REG10: GPIO data-in */

    struct lk_dma_io ao = {0}, pdn = {0};
    ao.context = (void *)(lk_uptr)UFS_AO;
    ao.read32 = window_read;
    ao.write32 = window_write;
    ao.time_us = now_us;
    ao.sync = dma_sync;
    pdn = ao;
    pdn.context = (void *)(lk_uptr)UFS_PDN;

    /* The last boot proved the handover is cold: HCE=0 and HCS=0, so the
     * inherited path can never open it. Run the shared cold-probe sequence
     * (firmware power, clock gates, refclk, host reset, link startup) and
     * record every observable it produced, so a failure names the exact step
     * instead of costing another boot. */
    ufs_stage = 5;
    struct lk_ufs_link_state link;
    int error = mt6985_ufs_prepare(&io, &ao, &pdn, &link, LK_UFS_COLD);
    /* Post-attempt windows: REGB is the high half of the host block (refclk and
     * reset live there), REGC is the always-on syscon after the sequence tried
     * to ungate it. Comparing them with REG7/REG8 says which register refused. */
    blob(30, 0x42474552U, reg.base + 0x100UL, 0x80U / 4U); /* REGB */
    blob(31, 0x43474552U, UFS_AO, 8U);                     /* REGC */
    if (error) {
        char line[256];
        lk_u32 n = put(0, line, sizeof(line), "ufs cold fail st=");
        n = put_dec(n, line, sizeof(line), link.stage);
        n = put(n, line, sizeof(line), " e=-");
        n = put_dec(n, line, sizeof(line), (lk_u32)(error < 0 ? -error : error));
        n = put(n, line, sizeof(line), " fw=");
        n = put_dec(n, line, sizeof(line), link.firmware_command);
        line[n++] = ':';
        n = put_hex(n, line, sizeof(line), (lk_u32)link.firmware_result);
        n = put(n, line, sizeof(line), " rc=");
        n = put_hex(n, line, sizeof(line), link.refclk_before);
        line[n++] = '/';
        n = put_hex(n, line, sizeof(line), link.refclk_after);
        n = put(n, line, sizeof(line), " ao=");
        n = put_hex(n, line, sizeof(line), window_read(ao.context, 0xc));
        n = put(n, line, sizeof(line), " pdn=");
        n = put_hex(n, line, sizeof(line), window_read(pdn.context, 0xc));
        n = put(n, line, sizeof(line), " hce=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x34));
        n = put(n, line, sizeof(line), " hcs=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x30));
        n = put(n, line, sizeof(line), " su=");
        n = put_dec(n, line, sizeof(line), link.startup_count);
        line[n] = 0;
        /* Keep it for the caller's summary: the previous build wrote the same
         * slot twice and the failure description was lost. */
        for (lk_u32 i = 0; i <= n && i < sizeof(ufs_detail); ++i) ufs_detail[i] = line[i];
        return error;
    }
    ufs_stage = 6;
    error = lk_ufs_open_inherited(&host, &io);
    if (error) {
        /* The cold sequence got this far, so the refusal is in the queue
         * setup. Record the handoff registers and the host stage: stage 4
         * means the UTRL base/run-stop readback disagreed, 3 means a queue
         * was still busy, 2 means the controller state itself was rejected. */
        blob(7, 0x44474552U, reg.base, 0x100U / 4U);   /* REGD: HCI low after */
        char line[256];
        lk_u32 n = put(0, line, sizeof(line), "ufs open st=");
        n = put_dec(n, line, sizeof(line), host.stage);
        n = put(n, line, sizeof(line), " dma=");
        n = put_hex(n, line, sizeof(line), (lk_u32)io.physical);
        n = put(n, line, sizeof(line), " u50=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x50));
        n = put(n, line, sizeof(line), " u54=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x54));
        n = put(n, line, sizeof(line), " u60=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x60));
        n = put(n, line, sizeof(line), " i58=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x58));
        n = put(n, line, sizeof(line), " i78=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x78));
        n = put(n, line, sizeof(line), " hce=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x34));
        n = put(n, line, sizeof(line), " hcs=");
        n = put_hex(n, line, sizeof(line), io.read32(io.context, 0x30));
        line[n] = 0;
        for (lk_u32 i = 0; i <= n && i < sizeof(ufs_detail); ++i) ufs_detail[i] = line[i];
        return error;
    }
    /* Enumerate first, then talk to a LUN that actually exists. The previous
     * order sent TEST UNIT READY to LUN 0 before asking which LUNs are
     * enabled, and the device answered CHECK CONDITION with response code 1:
     * a completed transport carrying a refused command, not a link fault.
     */
    /* Official order (drivers/ufs/core/ufshcd.c): verify the device UTP layer
     * with a NOP OUT before any SCSI command, then set fDeviceInit and poll it
     * until the device clears it. Until that completes every logical unit
     * answers NOT READY / ASC 0x04 / ASCQ 0x02, which is exactly what the last
     * boot reported for all three LUNs. */
    ufs_stage = 6;
    error = -1;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        error = lk_ufs_nop(&host);
        /* ufshcd_verify_dev_init treats a timeout as "keep going". */
        if (!error || error == LK_BLOCK_TIMEOUT) { error = 0; break; }
    }
    ufs_stage = 7;
    ufs_init_error = lk_ufs_device_init(&host);
    struct lk_ufs_device_info info;
    error = lk_ufs_read_device_info(&host, &info);
    if (error) return error;
    ufs_enabled = info.enabled_luns;
    /* Sense key 2 / ASC 4 / ASCQ 2 on every LUN means the logical units are
     * still initialising after the reset the cold start performed. Linux sends
     * START STOP UNIT with the ACTIVE power condition and keeps asking, so do
     * the same once here and then give each LUN time. */
    (void)lk_ufs_device_activate(&host);
    ufs_spec = info.spec_version;
    ufs_manufacturer = info.manufacturer;
    if (!info.enabled_luns) { ufs_stage = 8; return -6; }
    for (unsigned lun = 0; lun < 8; ++lun) {
        if (!(info.enabled_luns & (1U << lun))) continue;
        ufs_stage = 8;
        const unsigned char tur[6] = {0};
        /* Retry policy taken from drivers/scsi/scsi_error.c
         * scsi_check_sense():
         *   key 2 / ASC 4 / ASCQ 1 -> NEEDS_RETRY (becoming ready)
         *   key 2 / ASC 4 / ASCQ 2 -> device not started; the midlayer wakes
         *                             the error handler to start it
         *   key 6 (UNIT ATTENTION) -> reported as SUCCESS and reissued once by
         *                             the completion path, not looped on
         * Anything else is a real refusal and repeating it only burns boot
         * time, so the loop stops there.
         */
        error = -1;
        unsigned ua_retries = 0, start_retries = 0;
        for (unsigned wait = 0; wait < 12; ++wait) {
            error = lk_ufs_scsi_read(&host, (unsigned char)lun, tur, 6, 0, 0);
            if (!error) break;
            if (!host.ready) break;
            if (host.sense_key == 6) {
                /* One reissue consumes the latched condition. */
                if (ua_retries++) break;
                continue;
            }
            if (host.sense_key == 2 && host.asc == 4) {
                if (host.ascq == 2) {
                    /* Not started: start it, as the error handler would. */
                    if (start_retries >= 2) break;
                    ++start_retries;
                    (void)lk_ufs_device_activate(&host);
                } else if (host.ascq != 1) {
                    break;
                }
                lk_u64 pause = now_us(0);
                while (now_us(0) - pause < 100000) { __asm__ volatile("yield"); }
                continue;
            }
            break;
        }
        ufs_ua += ua_retries;
        ufs_start += start_retries;
        if (error) { if (ufs_path_len < sizeof(ufs_path) - 1) ufs_path[ufs_path_len++] = '1'; continue; }
        ufs_stage = 9;
        if (lk_ufs_device_open(&host, lun, &device, &disk)) {
            if (ufs_path_len < sizeof(ufs_path) - 1) ufs_path[ufs_path_len++] = '2';
            continue;
        }
        ufs_stage = 10;
        struct lk_gpt_partition partition;
        if (lk_gpt_find(&disk, "boot_a", scratch, sizeof(scratch), &partition)) {
            if (ufs_path_len < sizeof(ufs_path) - 1) ufs_path[ufs_path_len++] = '3';
            continue;
        }
        /* Second lookup in the same scan: the prelinked collection rides in
         * the carved iOS root partition, not in the boot image. Missing is a
         * normal state (stock layout), and the reader then reports it. */
        struct lk_gpt_partition xnu;
        if (!lk_gpt_find(&disk, "xnu", scratch, sizeof(scratch), &xnu)) {
            xnu_part_first = xnu.first;
            xnu_part_blocks = xnu.count;
        }
        ufs_stage = 11;
        /* The offset is the partition's own first LBA: reading block 0 of the
         * whole device returns the GPT header, not the Android boot header. */
        ufs_part_first = partition.first;
        ufs_part_blocks = partition.count;
        error = lk_block_read_bytes(&disk, partition.first * disk.size, 512, dma, scratch,
                                    sizeof(scratch));
        if (error) { if (ufs_path_len < sizeof(ufs_path) - 1) ufs_path[ufs_path_len++] = '4'; return error; }
        if (ufs_path_len < sizeof(ufs_path) - 1) ufs_path[ufs_path_len++] = '0';
        static const char magic[8] = {'A', 'N', 'D', 'R', 'O', 'I', 'D', '!'};
        /* -8 is this probe's own "wrong content" code; -5 would read as
         * LK_BLOCK_BUSY in the summary. */
        for (unsigned i = 0; i < 8; ++i)
            if (dma[i] != (unsigned char)magic[i]) return -8;
        char line[96];
        lk_u32 n = put(0, line, sizeof(line), "ufs boot_a lun=");
        n = put_dec(n, line, sizeof(line), lun);
        n = put(n, line, sizeof(line), " k=");
        n = put_dec(n, line, sizeof(line), read_le32(dma + 8));
        n = put(n, line, sizeof(line), " r=");
        n = put_dec(n, line, sizeof(line), read_le32(dma + 12));
        n = put(n, line, sizeof(line), " h=");
        n = put_dec(n, line, sizeof(line), read_le32(dma + 40));
        n = put(n, line, sizeof(line), " xn=");
        if (xnu_part_first) n = put_dec(n, line, sizeof(line), xnu_part_first);
        else n = put(n, line, sizeof(line), "none");
        line[n] = 0;
        /* Keep the header next to the snapshot instead of replacing it. */
        lk_platform_note_long(9, line);
#if defined(LK_UFS_RAISE_GEAR) && LK_UFS_RAISE_GEAR
        /* Off by default: the renegotiation hung the link on hardware
         * (2026-12-12, v81: selecting iOS parked the loader in the console
         * page, the probe never completed and the collection was never read).
         * Keep the routine compiled and switchable until the sequence is
         * proven on this device. */
        raise_link_gear();
#endif
        return 0;
    }
    return -4;
}

/* The Android handoff lives in android_boot.c; this file keeps the storage
 * evidence that proves the chain is talking to the right partition. */
void re6022l1_android_probe_notify(const struct lk_fdt *tree)
{
    if (!tree) return;
    tree_copy = *tree;
    have_tree = 1;
}

/* Diagnostic only: the bootable kernel is embedded in this image, so a probe
 * failure is recorded but must never take the menu entry down with it. */
void re6022l1_android_probe_run(void)
{
    if (probed) return;
    probed = 1;
    int status = ufs_probe();
    ufs_report(status);
    if (status) {
        lk_puts("YukinoXNU: ufs probe failed stage=");
        lk_putdec(ufs_stage);
        lk_puts("\n");
    } else {
        lk_puts("YukinoXNU: ufs read boot_a header ok\n");
    }
}

/* XNU kernel-collection window inside the iOS root partition.
 *
 * A prelinked collection is tens of megabytes, so it cannot ride in the boot
 * image front (which has to end before the stock vbmeta). The root image puts
 * it at the first megabyte of `xnu` (build-userdata.py writes a "YKKC" header
 * followed by the gzip stream), and this reader pulls it back through the same
 * inherited UFS stack the probe just proved.
 *
 * Codes are the caller's, not the block layer's: -1 means the hook is not
 * compiled in or the probe never opened the disk, -2 a window larger than one
 * DMA bounce buffer, -3 a disk without the carved partition. Compiling without
 * LK_XNU_COLLECTION_OFFSET leaves the weak default in place, so an ordinary
 * image never touches the controller on the XNU path.
 */
#ifndef LK_XNU_COLLECTION_OFFSET
#define LK_XNU_COLLECTION_OFFSET 0ULL
#endif

int lk_platform_xnu_collection_read(lk_u64 offset, void *out, lk_u32 bytes)
{
    if (!LK_XNU_COLLECTION_OFFSET) return -1;
    if (!probed) re6022l1_android_probe_run();
    if (ufs_init_error < 0 || !disk.read || !disk.size) return -1;
    if (!xnu_part_first) return -3;
    if (!bytes || bytes > LK_UFS_DMA_BYTES) return -2;
    lk_u64 at = xnu_part_first * disk.size + LK_XNU_COLLECTION_OFFSET + offset;
    return lk_block_read_bytes(&disk, at, bytes, out, scratch, sizeof(scratch));
}

/* Loader log inside the root partition's Log window.
 *
 * The window sits at a fixed offset in the carved partition (the root image
 * manifest names it; the loader only needs the address). Writes are armed for
 * exactly that LBA range, so a bug here cannot reach Data or the system
 * windows. Cache is switched to write-through before the first block for the
 * same reason the kernel side does it: a WRITE completion must mean the bytes
 * are on the medium, or the log disappears with the reset it was written for.
 */
#ifndef LK_XNU_LOG_OFFSET
#define LK_XNU_LOG_OFFSET 0ULL
#endif
#ifndef LK_XNU_LOG_BYTES
#define LK_XNU_LOG_BYTES 0ULL
#endif

static int log_armed;
/* 1 = the device still needs an explicit SYNCHRONIZE CACHE after every block;
 * 0 = its write cache is off, so a completed WRITE is already on the medium
 * (SCSI WCE=0) and the flush only costs latency. The read is competing with
 * these writes, so the difference is not academic: one line per MiB means one
 * flush per MiB for the whole 80 MB read. */
static int log_flush;

int lk_platform_log_arm(void)
{
    if (log_armed) return LK_XNU_LOG_BYTES > 0x7fffffffULL ? 0 : (int)LK_XNU_LOG_BYTES;
    if (!LK_XNU_LOG_OFFSET || !LK_XNU_LOG_BYTES) return 0;
    if (!probed) re6022l1_android_probe_run();
    if (ufs_init_error < 0 || !xnu_part_first || !disk.read || !disk.size) return 0;
    lk_u64 first = xnu_part_first + LK_XNU_LOG_OFFSET / disk.size;
    lk_u64 blocks = LK_XNU_LOG_BYTES / disk.size;
    if (!blocks) return 0;
    if (lk_ufs_device_enable_writes(&device, &disk, first, blocks)) return 0;
    int wb_on = -1;
    int wb = lk_ufs_device_wb_disable(&device, &wb_on);
    int cache = lk_ufs_device_disable_cache(&device);
    /* Keep the flush whenever either step could not be confirmed. With both
     * clean, WCE=0 is the platform's promise that the data is persistent, and
     * the per-block flush becomes pure latency in the middle of the read. */
    log_flush = (cache != 0) || (wb != 0);
    log_armed = 1;
    return (int)(blocks * disk.size);
}

int lk_platform_log_flush_mode(void)
{
    return log_armed ? log_flush : -1;
}

/* What the last READ command actually did. `execute()` resets retries per
 * attempt and stores the completion words on the host, so these are the last
 * command's, not a running total. */
int lk_platform_ufs_command_stats(lk_u32 *ocs, lk_u32 *scsi_status,
                                  lk_u32 *retries, lk_u32 *doorbell_us)
{
    struct lk_ufs_host *h = device.host;
    if (!h) return -1;
    if (ocs) *ocs = h->ocs;
    if (scsi_status) *scsi_status = h->scsi_status;
    if (retries) *retries = h->retries;
    if (doorbell_us) *doorbell_us = h->db_wait_us;
    return 0;
}

void lk_platform_ufs_log_link(void)
{
    struct lk_ufs_snapshot s;
    if (lk_ufs_snapshot(&io, &s)) return;
    (void)lk_logdisk_hex("kc: ahit", s.ahit);
    (void)lk_logdisk_hex("kc: hcs", s.running);
    (void)lk_logdisk_hex("kc: uic1", s.uic[0]);
    (void)lk_logdisk_hex("kc: uic2", s.uic[1]);
    (void)lk_logdisk_hex("kc: uic3", s.uic[2]);
}

int lk_platform_log_write(lk_u64 offset, const void *data, lk_u32 bytes)
{
    if (!log_armed || !disk.write) return -1;
    if (!bytes || (offset & 4095ULL) || (bytes & 4095U)) return -2;
    if (offset > LK_XNU_LOG_BYTES || bytes > LK_XNU_LOG_BYTES - offset) return -2;
    lk_u64 at = xnu_part_first * disk.size + LK_XNU_LOG_OFFSET + offset;
    int error = lk_block_write_bytes(&disk, at, bytes, data, scratch, sizeof(scratch));
    if (!error && disk.flush && log_flush) error = disk.flush(disk.context);
    return error;
}

/* One-line link state for the persistent record. The gear is the difference
 * between the 1 GB/s the same hardware does under Android and the crawl the
 * loader gets from the bootloader's leftover gear, so a slow read must name
 * it. */
const char *lk_platform_log_note(void)
{
    return gear_note[0] ? gear_note : 0;
}
