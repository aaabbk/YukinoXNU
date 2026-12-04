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
 * whatever this kernel scribbled into it. Each stage owns one 32 KiB slot so
 * every stage that ran stays visible instead of overwriting the previous one.
 * Runs from the entry stub before BSS exists: no globals, no libc. */
static void pstore_note(lk_u32 slot, const char *text)
{
    volatile lk_u32 *header = (volatile lk_u32 *)(lk_uptr)(0x48090000UL + (lk_uptr)(slot & 7) * 0x8000UL);
    volatile unsigned char *data = (volatile unsigned char *)header + 12;
    static const char tag[] = "YXNU:";
    lk_u32 length = 0;
    while (length + 1 < sizeof(tag)) { data[length] = (unsigned char)tag[length]; ++length; }
    lk_u32 index = 0;
    while (text[index] && length < 56) { data[length++] = (unsigned char)text[index++]; }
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
    pstore_note(index, text);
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
    pstore_note(0, text);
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
    pstore_note(7, "reserved");
    /* The pstore console zone is the only channel that survives into the next
     * Android boot, so publish the log accumulated so far before touching the
     * watchdog or the panel: either can fault and end this kernel right here.
     */
#ifdef LK_DIAGNOSTIC_RAMOOPS
    struct lk_memory_range store;
    if (!lk_device_persistent_console(tree, &store)) {
        (void)lk_log_persist_attach((volatile void *)(lk_uptr)store.base,
                                    (lk_u32)store.size);
        struct lk_memory_range copy;
        if (!lk_device_persistent_console_alt(tree, &store, &copy))
            (void)lk_log_persist_attach((volatile void *)(lk_uptr)copy.base,
                                        (lk_u32)copy.size);
    }
#endif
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
    /* Reserved-memory stage beacon on both candidate scanouts. */
    paint_both(0x0000FF00U, 0x0000FF00U);
    struct lk_memory_range range;
    if (lk_device_framebuffer_region(tree, &range)) return 0;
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
