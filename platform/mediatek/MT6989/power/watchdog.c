#include <platform/watchdog.h>

#include <lk/log.h>

/* MTK TOPRGU length encoding (drivers/watchdog/mtk_wdt.c:33-36): the field
 * starts at bit 5, counts 512-tick units at 32 kHz, so one second is 64 units
 * and the low three bits carry the write key. */
#define WDT_LENGTH 0x04
#define WDT_LENGTH_KEY 0x8U
/* Vendor encoding (本机源码/解压/wdt/mtk_wdt.c): reg = timeout<<11 | 0x8, i.e.
 * one second is 64 units of 512 ticks at 32.768 kHz. The vendor driver caps the
 * window at WDT_MAX_TIMEOUT = 31 s, so anything wider than the implemented
 * field is out of spec: 180 s sets bits above it and leaves the register dirty.
 * Keep this macro identical to WDT_LENGTH_TIMEOUT((n) << 6). */
#define WDT_SECONDS(n) ((((lk_u32)(n)) * 64U) << 5 | WDT_LENGTH_KEY)
/* WDT_MODE bits, same file. The vendor's mtk_wdt_start() clears IRQ_EN and
 * DUAL_EN when there is no pre-timeout and enables with EN|KEY; AUTO_START is
 * a bootloader-set bit that keeps the counter running across a stop, which is
 * why clearing EN alone did not stop the resets in v90/v93. */
#define WDT_MODE_EN          (1U << 0)
#define WDT_MODE_EXRST_EN    (1U << 2)
#define WDT_MODE_IRQ_EN      (1U << 3)
#define WDT_MODE_AUTO_START  (1U << 4)
#define WDT_MODE_DUAL_EN     (1U << 6)
#define WDT_MODE_KEY         0x22000000U
/* WDT_SWRST(0x14) takes 0x1209; 0x1971 is the WDT_RST(0x08) reload key. */
#define WDT_SWRST 0x14
#define WDT_SWRST_KEY 0x1209U
/* Twenty seconds is the hung-kernel budget, not the boot length any more: the
 * kernel now feeds WDT_RESTART from its own thread (bsd/dev/yukino_storage.c)
 * once the early storage probe runs, so a live kernel never expires and this
 * value only decides how long a *stopped* kernel takes to hand the record
 * back. 10 s cut v23 off mid-IOKit and the probe runs before that point, so
 * 20 s is enough runway to reach the first pet while keeping resets quick.
 * The reset, not a silent freeze, is what hands the record to the next boot;
 * a warm reset keeps DRAM, which is how the sticky notes survive. */
/* The window the loader arms before a boot entry. It has to outlast any
 * diagnostic hold the kernel takes after the console exists (YUKINO_HOLD_SECONDS),
 * which is what device.mk adds on top of this default. */
#ifndef LK_WDT_ARM_SECONDS
#define LK_WDT_ARM_SECONDS 20U
#endif
#define WDT_ARM_SECONDS ((lk_u32)LK_WDT_ARM_SECONDS)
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
    volatile lk_u32 *swrst = (volatile lk_u32 *)((lk_uptr)mapping + WDT_SWRST);
    lk_u32 value = 0;
    if (lk_probe_read32(swrst, &value)) return -1;
    if (value == ~(lk_u32)0) return -1;
    /* 0x1209 is the SWRST key; 0x1971 (the reload key) reset nothing here.
     * The vendor driver writes it in a loop with a 5 ms delay, so repeat a few
     * times in case the first store is lost before the reset takes over. */
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (!lk_probe_write32(swrst, WDT_SWRST_KEY)) break;
    }
    return 0;
}

int mt6989_watchdog_pet(volatile void *mapping, lk_u64 size)
{
    if (!mapping || ((lk_uptr)mapping & 3) || size < 0x0c) return -1;
    /* WDT_RESTART at 0x08: the same 0x1971 key reloads the counter without
     * touching MODE or LENGTH. */
    return lk_probe_write32((volatile lk_u32 *)((lk_uptr)mapping + 0x08), 0x1971U);
}

/* Arm with an explicit window. The collection read needs a long one, while the
 * handoff wants the short hung-kernel budget back: the window lives in TOPRGU's
 * LENGTH register and the kernel only reloads the counter (WDT_RESTART), so
 * whatever is programmed here is what XNU inherits. */
/* Last LENGTH word read back after an arm, and whether there is one. Kept here
 * instead of in early.c so the register access and its readback stay together;
 * the loader logs it with the collection-read progress. */
static lk_u32 wdt_length_word;
static int wdt_length_valid;
static lk_u32 wdt_mode_before;
static int wdt_mode_valid;

int mt6989_watchdog_arm_seconds(volatile void *mapping, lk_u64 size, lk_u32 seconds)
{
    if (!seconds) seconds = WDT_ARM_SECONDS;
    if (!mapping || ((lk_uptr)mapping & 3) || size < 0x0c) return -1;
    volatile lk_u32 *mode = mapping;
    lk_u32 value = 0;
    if (lk_probe_read32(mode, &value)) return -1;
    if (value == ~(lk_u32)0) return -1;
    wdt_mode_before = value;
    wdt_mode_valid = 1;
    /* Follow the vendor's mtk_wdt_start() with no pre-timeout: LENGTH first,
     * then a MODE word that keeps the external-reset configuration the
     * bootloader chose but clears the dual/pre-timeout and auto-start bits,
     * then one reload. Order matters only in that the enable is written last. */
    volatile lk_u32 *length = (volatile lk_u32 *)((lk_uptr)mapping + WDT_LENGTH);
    if (lk_probe_write32(length, WDT_SECONDS(seconds))) return -1;
    value &= ~(WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN | WDT_MODE_AUTO_START);
    if (lk_probe_write32(mode, value | WDT_MODE_EN | WDT_MODE_KEY)) return -1;
    /* Report what the hardware really holds: the field is small, so a window
     * wider than it silently becomes a shorter one. */
    lk_u32 after = 0;
    if (!lk_probe_read32(length, &after)) {
        wdt_length_word = after;
        wdt_length_valid = 1;
        lk_puts("YukinoXNU: wdt len="); lk_puthex(after);
        lk_puts(" s="); lk_putdec((unsigned)(((after >> 5) & 0xfffU) / 64U));
        lk_puts("\n");
    }
    return mt6989_watchdog_pet(mapping, size);
}

int mt6989_watchdog_mode(lk_u32 *raw)
{
    if (!wdt_mode_valid) return -1;
    if (raw) *raw = wdt_mode_before;
    return 0;
}

int mt6989_watchdog_length(lk_u32 *raw)
{
    if (!wdt_length_valid) return -1;
    if (raw) *raw = wdt_length_word;
    return 0;
}

int mt6989_watchdog_arm(volatile void *mapping, lk_u64 size)
{
    return mt6989_watchdog_arm_seconds(mapping, size, WDT_ARM_SECONDS);
}
