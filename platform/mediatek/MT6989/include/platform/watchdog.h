#pragma once

#include <lk/types.h>
#include <lk/memory_map.h>

struct lk_fdt;

/* MT6989 top-RGU watchdog at 0x1c00b000, compatible mediatek,mt6989-wdt. */
int mt6989_watchdog_resource(const struct lk_fdt *tree, struct lk_memory_range *range);
/* Clear EN only, preserving the rest of the mode word. Returns -1 if the
 * readback still reports an enabled watchdog (or the register reads all ones).
 */
int mt6989_watchdog_stop(volatile void *mapping, lk_u64 size,
                         lk_u32 *before, lk_u32 *after);
/* Software reset through the same block. The MTK watchdog takes a keyed value
 * in SWRST; the reset is warm, so ramoops still holds the previous log. */
int mt6989_watchdog_reboot(volatile void *mapping, lk_u64 size);

/* WDT_RESTART (0x08) with the 0x1971 key: reload the armed counter. Used as a
 * liveness proof, so a path that stops producing frames still resets. */
int mt6989_watchdog_pet(volatile void *mapping, lk_u64 size);

/* Re-arm MODE bit0 and reload the counter: used when the loader hands the SoC
 * to a kernel, so a handoff that never comes back still resets the SoC and
 * leaves the persistent log behind. */
int mt6989_watchdog_arm(volatile void *mapping, lk_u64 size);
int mt6989_watchdog_arm_seconds(volatile void *mapping, lk_u64 size, lk_u32 seconds);
/* The LENGTH word as read back after the last arm, so a window the hardware
 * truncated can be reported instead of assumed. */
int mt6989_watchdog_length(lk_u32 *raw);
/* The MODE word as the bootloader left it, before any arm of ours touched it. */
int mt6989_watchdog_mode(lk_u32 *raw);
