#include <platform/watchdog.h>
#include <lk/fdt.h>
#include <lk/probe.h>

int mt6989_watchdog_resource(const struct lk_fdt *tree, struct lk_memory_range *range)
{
    if (!range) return -1;
    struct lk_memory_range candidate;
    lk_u32 count = 0;
    int status = lk_fdt_root_resources(tree, "mediatek,mt6989-wdt", 0x1c00b000,
                                       &candidate, 1, &count);
    if (status) return status;
    if (count != 1 || candidate.size != 0x100) return -1;
    *range = candidate;
    return 0;
}

int mt6989_watchdog_stop(volatile void *mapping, lk_u64 size,
                         lk_u32 *before, lk_u32 *after)
{
    if (!mapping || ((lk_uptr)mapping & 3) || size < 4 || !before || !after) return -1;
    volatile lk_u32 *mode = mapping;
    /* Probe every access: this block can sit behind MTK DEVAPC, and a plain
     * store would abort with the watchdog still armed. */
    if (lk_probe_read32(mode, before)) return -1;
    if (*before == ~(lk_u32)0) return -1;
    if (*before & 1U) {
        if (lk_probe_write32(mode, (*before & ~1U) | 0x22000000U)) return -1;
    }
    if (lk_probe_read32(mode, after)) return -1;
    return (*after & 1U) ? -1 : 0;
}

int mt6989_watchdog_reboot(volatile void *mapping, lk_u64 size)
{
    if (!mapping || ((lk_uptr)mapping & 3) || size < 0x18) return -1;
    /* The node is compatible with "mediatek,mt6589-wdt", whose layout the
     * device tree confirms: reboot-mode reads NONRST at 0x24, so this is the
     * classic TOPRGU block, where WDT_SWRST is 0x14 (STATUS is 0x0C, and
     * writing the key there resets nothing). Probe first so a DEVAPC block
     * reports failure instead of aborting the loader. */
    volatile lk_u32 *swrst = (volatile lk_u32 *)((lk_uptr)mapping + 0x14);
    lk_u32 value = 0;
    if (lk_probe_read32(swrst, &value)) return -1;
    if (value == ~(lk_u32)0) return -1;
    return lk_probe_write32(swrst, 0x1971U);
}

int mt6989_watchdog_pet(volatile void *mapping, lk_u64 size)
{
    if (!mapping || ((lk_uptr)mapping & 3) || size < 0x0c) return -1;
    /* WDT_RESTART at 0x08: the same 0x1971 key reloads the counter without
     * touching MODE or LENGTH. */
    return lk_probe_write32((volatile lk_u32 *)((lk_uptr)mapping + 0x08), 0x1971U);
}

int mt6989_watchdog_arm(volatile void *mapping, lk_u64 size)
{
    if (!mapping || ((lk_uptr)mapping & 3) || size < 0x0c) return -1;
    volatile lk_u32 *mode = mapping;
    lk_u32 value = 0;
    if (lk_probe_read32(mode, &value)) return -1;
    if (value == ~(lk_u32)0) return -1;
    /* MODE bit0 with the 0x22 key in the top byte, then reload the counter so
     * the countdown starts at this call and not at bootloader entry. */
    if (lk_probe_write32(mode, (value | 1U) | 0x22000000U)) return -1;
    return mt6989_watchdog_pet(mapping, size);
}
