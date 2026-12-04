/* Diagnostic: keep the AP watchdog armed so a hang resets the SoC with a warm
 * reset and ramoops survives. Remove once the log channel is proven. */
#define LK_KEEP_WATCHDOG 1

#include <lk/platform.h>
#include <lk/hardware.h>
#include <lk/xnu.h>
#include <lk/smp.h>
#include <lk/secure_rng.h>
#include <lk/fdt.h>
#include <platform/watchdog.h>
#include <lk/log.h>
#include <lk/device.h>
#include <lk/probe.h>

/* The inherited scanout is reserved, never reprogrammed in M1. */
int lk_device_framebuffer_region(const struct lk_fdt *tree, struct lk_memory_range *range);
void lk_device_framebuffer_mark(const struct lk_fdt *, lk_u32, lk_u32, lk_u32);

#define MT6989_STRIDE 1264U
#define MT6989_FB_LEGACY 0xfd72f000UL
#define MT6989_FB_SIMPLE 0x50000000UL

static void paint(volatile lk_u32 *base, lk_u32 color)
{
    if (!base) return;
    for (lk_u32 y = 0; y < 96; ++y)
        for (lk_u32 x = 0; x < 96; ++x)
            base[(lk_u64)y * MT6989_STRIDE + x] = color;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static void paint_both(lk_u32 legacy_color, lk_u32 simple_color)
{
    paint((volatile lk_u32 *)(lk_uptr)MT6989_FB_LEGACY, legacy_color);
    paint((volatile lk_u32 *)(lk_uptr)MT6989_FB_SIMPLE, simple_color);
}

/* RMX5060 ramoops: mblock-2-pstore at 0x48090000, console zone 0x40000. The
 * kernel exposes this zone as console-ramoops-0 on the next boot, including
 * whatever this kernel scribbled into it. The stock LK keeps rewriting the
 * zone header and the low half of the ring, so every note goes into the upper
 * half: one 4 KiB slot per note, which outlives the LK's own console write.
 * Runs from the entry stub before BSS exists: no globals, no libc. */
#define PSTORE_SLOT_BASE 0x480b0000UL
#define PSTORE_SLOT_STRIDE 0x1000UL

static void pstore_slot_write(lk_u32 slot, const char *text, lk_u32 limit, int tag)
{
    volatile lk_u32 *header =
        (volatile lk_u32 *)(lk_uptr)(PSTORE_SLOT_BASE + (lk_uptr)(slot & 31) * PSTORE_SLOT_STRIDE);
    volatile unsigned char *data = (volatile unsigned char *)header + 12;
    lk_u32 length = 0;
    if (tag) {
        static const char mark[] = "YXNU:";
        while (length + 1 < sizeof(mark)) { data[length] = (unsigned char)mark[length]; ++length; }
    }
    lk_u32 index = 0;
    while (text[index] && length < limit) { data[length++] = (unsigned char)text[index++]; }
    data[length++] = '\n';
    header[2] = length;
    header[1] = 0;
    header[0] = 0x43474244U;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

void lk_platform_stage(lk_u32 index, const char *text)
{
    pstore_slot_write(index, text, 48, 1);
}

/* Rolling window of the last sixteen console lines: the text itself says where
 * the kernel stopped, which no single breadcrumb can. */
void lk_platform_trace_line(const char *text)
{
    static lk_u32 sequence;
    pstore_slot_write(16 + (sequence++ & 7), text ? text : "", 200, 0);
}

void lk_platform_boot_marker(lk_u64 exception_level, lk_u64 sctlr)
{
    static const char prefix[] = "ENTRY el=";
    static const char mid[] = " sctlr=0x";
    char text[64];
    lk_u32 length = 0;
    const char digits[] = "0123456789abcdef";
    for (lk_u32 i = 0; i + 1 < sizeof(prefix); ++i) text[length++] = prefix[i];
    text[length++] = digits[exception_level & 15];
    for (lk_u32 i = 0; i + 1 < sizeof(mid); ++i) text[length++] = mid[i];
    for (lk_u32 i = 0; i < 16; ++i) text[length++] = digits[(sctlr >> (60 - 4 * i)) & 15];
    text[length] = 0;
    pstore_slot_write(0, text, 48, 1);
}


/* Display bring-up probe: the panel is DSI command mode, so the last frame
 * lives in its own GRAM until the AP sends a new one. Read the DSI/OVL state
 * the bootloader left behind and try the one register that asks for a frame
 * (mtk_dsi_trigger: writel 0 then 1 to DSI_START). Every value lands in its
 * own pstore slot first, so even a bus hang on the write stays diagnosable. */
static void probe_note(lk_u32 slot, const char *name, lk_u32 address)
{
    char text[56];
    lk_u32 length = 0;
    while (name[length] && length < 24) { text[length] = name[length]; ++length; }
    text[length++] = '=';
    text[length++] = '0';
    text[length++] = 'x';
    lk_u32 value = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)address, &value)) {
        text[length++] = 'f'; text[length++] = 'a'; text[length++] = 'i'; text[length++] = 'l';
    } else {
        const char digits[] = "0123456789abcdef";
        for (lk_u32 i = 0; i < 8; ++i) text[length++] = digits[(value >> (28 - 4 * i)) & 15];
    }
    text[length] = 0;
    pstore_slot_write(slot, text, 52, 1);
}


/* Full register snapshot of the two blocks that decide whether the panel ever
 * shows our pixels: DSI0 (0x1420a000) and OVL0 (0x14402000), 256 words each,
 * written as one binary blob with a magic so the host can find it inside the
 * console dump. Reading is probe-guarded; a gated block yields 0xdeadbeef. */
static void dump_display_regs(void)
{
    volatile lk_u32 *out = (volatile lk_u32 *)(lk_uptr)0x480cf000UL;
    out[0] = 0x31444752U; /* 'RGD1' */
    out[1] = 256;
    for (lk_u32 i = 0; i < 256; ++i) {
        lk_u32 value = 0xdeadbeefU;
        (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(0x1420a000UL + i * 4), &value);
        out[2 + i] = value;
    }
    out[258] = 0x31444752U;
    out[259] = 256;
    for (lk_u32 i = 0; i < 256; ++i) {
        lk_u32 value = 0xdeadbeefU;
        (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(0x14402000UL + i * 4), &value);
        out[260 + i] = value;
    }
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static void display_probe(void)
{
    probe_note(24, "dsi_start", 0x1420a000);
    probe_note(25, "dsi_intsta", 0x1420a00c);
    probe_note(26, "dsi_comctrl", 0x1420a010);
    probe_note(27, "dsi_vmcmd", 0x1420a030);
    probe_note(28, "ovl_ctrl", 0x14402000);
    probe_note(29, "ovl_rdma", 0x14402f00);
    probe_note(30, "ovl_rdma2", 0x14402f04);
    lk_u32 start = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)0x1420a000, &start)) {
        pstore_slot_write(31, "trigger_readfail", 48, 1);
        return;
    }
    (void)lk_probe_write32((volatile lk_u32 *)(lk_uptr)0x1420a000, 0);
    (void)lk_probe_write32((volatile lk_u32 *)(lk_uptr)0x1420a000, 1);
    pstore_slot_write(31, "trigger_sent", 48, 1);
}

void lk_platform_puts(const char *text)
{
    /* First output happens in lk_main before any DT parse: paint the two
     * candidate scanouts red so the panel itself tells us entry happened. */
    static int marked;
    (void)text;
    if (!marked) {
        marked = 1;
        paint_both(0x00FF0000U, 0x00FF0000U);
    }
}

int lk_platform_reserved(const struct lk_fdt *tree, struct lk_memory_range *ranges,
                         lk_u32 capacity, lk_u32 *count)
{
    if (!ranges || !capacity || !count) return -1;
    *count = 0;
    pstore_slot_write(7, "reserved", 48, 1);
    /* Each call on the way to the log bind gets its own breadcrumb: the first
     * missing one is the call that faulted. */
    pstore_slot_write(11, "wdt_begin", 48, 1);
    /* The bootloader leaves the AP watchdog armed; clear it before any
     * long-running work, or the loader is reset after roughly ten seconds. */
    struct lk_memory_range watchdog;
    if (!mt6989_watchdog_resource(tree, &watchdog)) {
        lk_u32 before = 0, after = 0;
#if defined(LK_KEEP_WATCHDOG)
        /* Diagnostic build: leave the AP watchdog armed so the SoC resets
         * itself (warm reset keeps ramoops) instead of waiting for a forced
         * power-key reset, which can drop DRAM contents. */
        (void)after;
        (void)lk_probe_read32((volatile void *)(lk_uptr)watchdog.base, &before);
        lk_puts("YukinoXNU: watchdog left armed for a warm reset\n");
        lk_puthex(before); lk_puts("\n");
#else
        (void)mt6989_watchdog_stop((volatile void *)(lk_uptr)watchdog.base,
                                   watchdog.size, &before, &after);
#endif
    }
    lk_device_framebuffer_mark(tree, 0, 0, 0x0000FF00U);
    pstore_slot_write(12, "mark", 48, 1);
    /* Reserved-memory stage beacon on both candidate scanouts. */
    paint_both(0x0000FF00U, 0x0000FF00U);
    pstore_slot_write(13, "paint", 48, 1);
    display_probe();
    dump_display_regs();
    struct lk_memory_range range;
    if (lk_device_framebuffer_region(tree, &range)) { pstore_slot_write(14, "fb_fail", 48, 1); return 0; }
    pstore_slot_write(14, "fb_ok", 48, 1);
    pstore_slot_write(15, "done", 48, 1);
    ranges[0] = range;
    *count = 1;
    return 0;
}

void lk_platform_hardware_layout(struct lk_hardware_layout *layout)
{
    if (!layout) return;
    /* No verified MT6989 EMI/DSU layout yet: the inventory probe reports
     * unknown instead of reading guessed addresses. RAM comes from the FDT. */
    *layout = (struct lk_hardware_layout){0};
}

int lk_platform_smp_config(lk_u32 hardware_pes, struct lk_smp_config *config)
{
    (void)hardware_pes;
    (void)config;
    /* PSCI affinity map for MT6989 is not verified; stay single-CPU. */
    return -1;
}

void lk_platform_xnu_profile(struct lk_xnu_profile *profile)
{
    if (!profile) return;
    *profile = (struct lk_xnu_profile){0};
    profile->model = "YukinoXNU MT6989";
    profile->compatible = "mediatek,mt6989";
    profile->unavailable = "MT6989 XNU: not built in this M1 image";
}

int lk_platform_secure_rng_config(const struct lk_fdt *tree, struct lk_secure_rng_config *cfg)
{
    (void)tree;
    if (cfg) *cfg = (struct lk_secure_rng_config){0};
    /* M1 has no ADT consumer yet; leave the SMC source disabled. */
    return -1;
}
