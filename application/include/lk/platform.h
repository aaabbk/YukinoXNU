#pragma once

#include <lk/types.h>
#include <lk/memory_map.h>
#include <lk/fdt.h>

/* Never touch an MMIO address until a platform implementation verifies it. */
void lk_platform_puts(const char *text);
/* Optional bring-up breadcrumb: publish early boot stages to persistent
 * memory before any other console exists. */
void lk_platform_stage(lk_u32 index, const char *text);
/* Sticky persistent note that the rolling console window cannot evict. */
void lk_platform_note(lk_u32 slot, const char *text);
/* Same sticky slot, but room for a whole diagnostic line. */
void lk_platform_note_long(lk_u32 slot, const char *text);
/* Optional rolling copy of the newest console lines in persistent memory. */
void lk_platform_trace_line(const char *text);
/* True when [base, base + size) lies inside one usable range of this boot's
 * memory plan. Platforms that have no plan yet report 0, so a platform must
 * not treat this as a hint: it is the gate before writing to an address the
 * bootloader did not describe. */
int lk_platform_range_usable(lk_u64 base, lk_u64 size);
/* Additional firmware-owned regions derived from the current boot's FDT. */
int lk_platform_reserved(const struct lk_fdt *tree, struct lk_memory_range *ranges,
                          lk_u32 capacity, lk_u32 *count);
/* Optional platform boot targets. Weak defaults are provided by main.c so a
 * platform without Android support still builds; a platform with a stock
 * Android image overrides them with strong definitions. */
void lk_platform_android_notify(struct lk_fdt *tree);
int lk_platform_android_present(void);
_Noreturn void lk_platform_android_boot(void *fdt, int recovery);
_Noreturn void lk_platform_power_off(void);
/* Warm reset: keeps persistent memory, so the boot log survives into the next
 * boot. Platforms without a reset primitive fall back to a halt. */
_Noreturn void lk_platform_reboot(void);
/* Reload the platform watchdog counter. Called from the frame submission path:
 * a loader that keeps presenting stays alive, one that blocks does not. */
int lk_platform_watchdog_pet(void);
/* Clear the counter once the menu owns the panel and nothing else can block. */
int lk_platform_watchdog_disarm(void);
/* Put the counter back before a handoff, so a kernel that never comes back (or
 * a refused boot that spins) still resets into a readable log. */
int lk_platform_watchdog_arm(void);
/* Result of the last frame submission: 0 accepted, negative refused or never
 * attempted. Lets the menu decide whether the panel is really under its
 * control before it disarms the watchdog. */
int lk_platform_display_last_present(void);
/* Words the platform observed when it handled the AP watchdog, so a reset that
 * happens mid-probe can be explained from the next boot's persistent note. */
int lk_platform_watchdog_words(lk_u32 *before, lk_u32 *after, lk_u32 *status);
#ifdef LK_DIAGNOSTIC_WATCHDOG
/* Explicit diagnostic policy, separate from ordinary loader initialization. */
void lk_platform_watchdog_diagnostic(const struct lk_fdt *tree);
#endif
