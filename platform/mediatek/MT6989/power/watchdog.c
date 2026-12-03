#include <platform/watchdog.h>
#include <lk/fdt.h>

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
    *before = *mode;
    if (*before == ~(lk_u32)0) return -1;
    /* MTK top-RGU: MODE_KEY 0x22000000 unlocks the mode write; only EN
     * (bit 0) is cleared so the reset reason bits stay readable. */
    if (*before & 1U) {
        *mode = (*before & ~1U) | 0x22000000U;
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    }
    *after = *mode;
    return (*after & 1U) ? -1 : 0;
}
