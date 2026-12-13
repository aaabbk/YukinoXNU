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
/* Fixed addresses this product writes at boot, independent of what the
 * bootloader's memory description says is free. The loader must exclude them
 * from the plan before any later claimant looks for space, because the XNU
 * allocator is a lowest-fit walk: an unclaimed staging window sitting just
 * above this image is the first thing it takes.
 * Returns the number of ranges written, or a negative status when the product
 * has nothing to declare. */
int lk_platform_staging_reserve(struct lk_memory_range *ranges, lk_u32 capacity);
/* True when the loader itself owns every byte of [base, base + size): real
 * DRAM, and no reservation inside it other than a staging window declared
 * above. This is the gate for writing to a fixed address that the plan
 * deliberately excludes from usable RAM. */
int lk_platform_range_owned(lk_u64 base, lk_u64 size);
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
/* Arm the same counter with an explicit window (seconds); 0 keeps the default. */
int lk_platform_watchdog_arm_seconds(unsigned seconds);
/* Result of the last frame submission: 0 accepted, negative refused or never
 * attempted. Lets the menu decide whether the panel is really under its
 * control before it disarms the watchdog. */
int lk_platform_display_last_present(void);
/* Stage numbers the previous boot's kernel left in its sticky slot, as one
 * short line, or NULL when that slot holds no record. The loader reads it
 * directly: the page is plain DRAM and the loader runs untranslated. */
const char *lk_platform_previous_stages(void);
/* The same record as every byte the kernel wrote, hex, no label. The menu
 * splits it across rows so the order of a long chain is visible. */
const char *lk_platform_previous_stages_all(void);
/* 上一轮内核写下的可读文字日志（粘性槽第 30 页 +0x200），没有就返回 0。 */
const char *lk_platform_previous_trace(void);
const char *lk_platform_previous_status(void);
/* 上一轮内核的第一次 panic（粘性槽第 30 页 +0x300），没有就返回 0。 */
const char *lk_platform_previous_panic(void);
/* Boot counter kept in its own sticky slot. The loader increments it before
 * the menu and appends whatever the handoff decided, so the next menu answers
 * two questions that no single byte can: does this window survive the reset at
 * all (the number grows), and did the handoff even run (the text is there).
 * Without the number an empty slot is ambiguous between "nothing was written"
 * and "the SoC reloaded the region from scratch". */
lk_u32 lk_platform_boot_cycle(void);
/* Append one word to the boot counter line, keeping the number. */
void lk_platform_boot_note(const char *text);
/* The counter line as one short string, or NULL when the slot has no record. */
const char *lk_platform_boot_note_text(void);
/* The same counter without incrementing it, so a diagnostic note can name the
 * boot it belongs to. 0 when the slot still holds no record. */
lk_u32 lk_platform_boot_count(void);
/* Words the platform observed when it handled the AP watchdog, so a reset that
 * happens mid-probe can be explained from the next boot's persistent note. */
int lk_platform_watchdog_words(lk_u32 *before, lk_u32 *after, lk_u32 *status);
/* The WDT_LENGTH word as it reads back after the last arm, so a window that
 * the hardware truncated is visible instead of guessed at. Returns -1 when the
 * platform never armed one. */
int lk_platform_watchdog_length(lk_u32 *raw);
/* WDT_MODE as the bootloader left it, before the loader armed anything. */
int lk_platform_watchdog_mode(lk_u32 *raw);
/* Completion state of the last storage read: overall command status, SCSI
 * status, retry count and the time spent waiting for the doorbell. A read that
 * is slow per byte and a read that is retrying look identical from the caller;
 * these four words separate them. Returns -1 without a storage stack. */
int lk_platform_ufs_command_stats(lk_u32 *ocs, lk_u32 *scsi_status,
                                  lk_u32 *retries, lk_u32 *doorbell_us);
/* One-shot link state of the same controller (auto-hibernate timer, UIC error
 * codes) as `kc:` lines in the persistent log. */
void lk_platform_ufs_log_link(void);
#ifdef LK_DIAGNOSTIC_WATCHDOG
/* Explicit diagnostic policy, separate from ordinary loader initialization. */
void lk_platform_watchdog_diagnostic(const struct lk_fdt *tree);
#endif
#ifdef LK_DIAGNOSTIC_USB
/* Read-only inventory of the USB device controller. A platform without a
 * probe keeps the weak default, which prints nothing. */
void lk_platform_usb_probe(void);
/* Power the device controller up and assert the pull-up. Read-write, so the
 * platform decides what it dares touch; the default does nothing. */
void lk_platform_usb_bringup(void);
#endif
