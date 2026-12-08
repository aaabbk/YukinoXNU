#pragma once

#include <lk/types.h>

int lk_cpu_dsu110_decode(lk_u64 config, lk_u32 *cores, lk_u32 *pes);
const char *lk_cpu_arm_part(lk_u32 part);
/* Report the executing ARM64 CPU only; does not start other cores. */
void lk_cpu_log_info(const char *role);
/* Local I-cache only. MMU, D-cache and firmware frequency controls untouched. */
lk_u64 lk_cpu_enable_icache(lk_u64 exception_level);
/* arm64 boot protocol requires EL1 access to the physical counter. */
lk_u64 lk_cpu_ticks(void) __attribute__((visibility("hidden")));
lk_u32 lk_cpu_counter_frequency(void);
lk_u64 lk_cpu_ticks_to_us(lk_u64 ticks, lk_u32 frequency);
/* Whether SCTLR_ELx.M is set, i.e. addresses are being translated. Device code
 * that runs both before and after the XNU handoff uses this to tell "the VA is
 * the PA" from "someone else's page tables are in charge": after the handoff a
 * physical firmware address such as the TOPRGU block or a sticky slot is no
 * longer mapped, and a blind store there faults instead of doing anything. */
int lk_cpu_translation_on(void);
