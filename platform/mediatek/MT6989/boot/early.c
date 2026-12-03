#include <lk/platform.h>
#include <lk/hardware.h>
#include <lk/xnu.h>
#include <lk/smp.h>
#include <lk/secure_rng.h>
#include <lk/fdt.h>
#include <platform/watchdog.h>

/* The inherited scanout is reserved, never reprogrammed in M1. */
int lk_device_framebuffer_region(const struct lk_fdt *tree, struct lk_memory_range *range);
void lk_device_framebuffer_mark(const struct lk_fdt *, lk_u32, lk_u32, lk_u32);

void lk_platform_puts(const char *text)
{
    /* MT6989 retail firmware leaves UART unmuxed and disables the kernel
     * console; logs reach the panel console once the framebuffer is bound. */
    (void)text;
}

int lk_platform_reserved(const struct lk_fdt *tree, struct lk_memory_range *ranges,
                         lk_u32 capacity, lk_u32 *count)
{
    if (!ranges || !capacity || !count) return -1;
    *count = 0;
    /* The bootloader leaves the AP watchdog armed; clear it before any
     * long-running work, or the loader is reset after roughly ten seconds. */
    struct lk_memory_range watchdog;
    if (!mt6989_watchdog_resource(tree, &watchdog)) {
        lk_u32 before = 0, after = 0;
        (void)mt6989_watchdog_stop((volatile void *)(lk_uptr)watchdog.base,
                                   watchdog.size, &before, &after);
    }
    lk_device_framebuffer_mark(tree, 0, 0, 0x0000FF00U);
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
