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
#include <lk/ufs.h>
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
static unsigned char *dma;
static unsigned char scratch[8192] __attribute__((aligned(8)));

static int claim_dma(void)
{
    lk_u64 base = ((lk_u64)(lk_uptr)__core_end + 0x1fffffULL) & ~0x1fffffULL;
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

static lk_u32 put(lk_u32 n, char *out, const char *text)
{
    while (*text) out[n++] = *text++;
    return n;
}

static lk_u32 put_dec(lk_u32 n, char *out, lk_u32 value)
{
    char tmp[10];
    lk_u32 digits = 0;
    do { tmp[digits++] = (char)('0' + value % 10U); value /= 10U; } while (value);
    while (digits) out[n++] = tmp[--digits];
    return n;
}

static lk_u32 put_hex(lk_u32 n, char *out, lk_u32 value)
{
    const char digits[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4) out[n++] = digits[(value >> shift) & 15];
    return n;
}

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | ((lk_u32)p[1] << 8) | ((lk_u32)p[2] << 16) | ((lk_u32)p[3] << 24);
}

static int ufs_probe(void)
{
    struct lk_ufs_host host;
    struct lk_ufs_device device;
    struct lk_block disk;
    struct lk_memory_range reg;
    if (!have_tree || mt6989_ufs_resources(&tree_copy, &reg)) return -2;
    ufs_base = reg.base;
    int claimed = claim_dma();
    if (claimed) return claimed;
    struct lk_dma_io io = {0};
    io.read32 = mmio_read;
    io.write32 = mmio_write;
    io.time_us = now_us;
    io.sync = dma_sync;
    io.memory = dma;
    io.physical = (lk_u64)(lk_uptr)dma;
    io.bytes = LK_UFS_DMA_BYTES;
    /* Snapshot first: when the takeover is refused, these five words say
     * which precondition failed (capability, version, enable, HCS, doorbell)
     * without another boot. */
    struct lk_ufs_snapshot snap;
    if (!lk_ufs_snapshot(&io, &snap)) {
        char line[64];
        lk_u32 n = put(0, line, "ufs r ");
        n = put_hex(n, line, snap.cap);    line[n++] = ' ';
        n = put_hex(n, line, snap.version); line[n++] = ' ';
        n = put_hex(n, line, snap.enable);  line[n++] = ' ';
        n = put_hex(n, line, snap.status);  line[n++] = ' ';
        n = put_hex(n, line, snap.doorbell);
        /* MT6985 decides "legacy queue vs vendor MCQ" from 0x28 bit 0, and the
         * IP generation from 0x2240. MT6989 has no such helper yet, so record
         * both words and decide from the value instead of assuming. */
        n = put(n, line, " q=");
        n = put_hex(n, line, io.read32(io.context, 0x28));
        n = put(n, line, " ip=");
        n = put_hex(n, line, io.read32(io.context, 0x2240));
        line[n] = 0;
        lk_platform_note_long(3, line);
    }
    int error = lk_ufs_open_inherited(&host, &io);
    if (error) return error;
    const unsigned char nop[6] = {0};
    error = lk_ufs_scsi_read(&host, 0, nop, 6, 0, 0);
    if (error) return error;
    struct lk_ufs_device_info info;
    error = lk_ufs_read_device_info(&host, &info);
    if (error) return error;
    for (unsigned lun = 0; lun < 8; ++lun) {
        if (!(info.enabled_luns & (1U << lun))) continue;
        if (lk_ufs_device_open(&host, lun, &device, &disk)) continue;
        struct lk_gpt_partition partition;
        if (lk_gpt_find(&disk, "boot_a", scratch, sizeof(scratch), &partition)) continue;
        error = lk_block_read_bytes(&disk, 0, 512, dma, scratch, sizeof(scratch));
        if (error) return error;
        static const char magic[8] = {'A', 'N', 'D', 'R', 'O', 'I', 'D', '!'};
        for (unsigned i = 0; i < 8; ++i)
            if (dma[i] != (unsigned char)magic[i]) return -5;
        char line[64];
        lk_u32 n = put(0, line, "ufs boot_a k=");
        n = put_dec(n, line, read_le32(dma + 8));
        n = put(n, line, " r=");
        n = put_dec(n, line, read_le32(dma + 12));
        n = put(n, line, " h=");
        n = put_dec(n, line, read_le32(dma + 40));
        line[n] = 0;
        lk_platform_note_long(4, line);
        return 0;
    }
    return -4;
}

void lk_platform_android_notify(struct lk_fdt *tree)
{
    if (!tree) return;
    tree_copy = *tree;
    have_tree = 1;
}

/* Stage 1 only reports; nothing is bootable until this read is proven. */
int lk_platform_android_present(void)
{
    if (probed) return 0;
    probed = 1;
    if (!have_tree) {
        lk_platform_note_long(4, "ufs no fdt");
        return 0;
    }
    int status = ufs_probe();
    if (status) {
        char line[40];
        lk_u32 n = put(0, line, "ufs fail ref=");
        if (status < 0) n = put(n, line, "-");
        n = put_dec(n, line, (lk_u32)(status < 0 ? -status : status));
        line[n] = 0;
        lk_platform_note_long(4, line);
        lk_puts("YukinoXNU: "); lk_puts(line); lk_puts("\n");
    } else {
        lk_puts("YukinoXNU: ufs read boot_a header ok\n");
    }
    return 0;
}

const char *lk_platform_android_detail(void)
{
    return "ufs probe only";
}
