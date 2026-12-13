#pragma once

#include <lk/types.h>

/* Android's bootconfig blob: the bootloader appends it behind the ramdisks and
 * the kernel finds it by the "#BOOTCONFIG\n" trailer in the last bytes of the
 * initrd. It carries the androidboot.* options, including
 * `androidboot.bootreason`, which is the only place that says *why this boot
 * started* - i.e. why the previous run ended.
 *
 * Nothing in the loader depends on it: a missing or malformed tail returns an
 * error and the callers print "?" instead. The blob is read in place (the
 * loader runs untranslated, so the physical address in the FDT is the address
 * to read). */
int lk_bootconfig_get(lk_u64 initrd_end, const char *key, char *out, lk_u32 capacity);

/* The reason captured at startup, or NULL when the tail was absent. */
const char *lk_bootconfig_reason(void);
/* Keep a short copy (the source may live in memory that is reused later). */
void lk_bootconfig_note_reason(const char *reason);
