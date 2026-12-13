#pragma once

#include <lk/types.h>

/* Decode window with the D-cache on, for multi-megabyte payload inflation.
 *
 * LK runs with SCTLR_EL1.M=C=I=0, so every access is Device-nGnRnE and a
 * single byte costs a full DDR round trip with no write combining: inflating
 * tens of MiB that way takes minutes. This armour maps the one DRAM window
 * [LK_DECODE_WINDOW_BASE, LK_DECODE_WINDOW_BASE + blocks * 2 MiB) as a
 * private identity map with Normal write-back attributes, turns on the D- and
 * I-caches, and later cleans the whole window back to the point of coherency
 * and drops back to the MMU-off boot protocol. Only the blocks requested are
 * mapped, so a stray access outside them faults instead of silently picking
 * up the wrong memory attributes.
 *
 * The window must cover the decoder itself (the LK image), the output buffer
 * and the decoder's stack; the compressed input stream is read sequentially
 * and may live outside it. */

#define LK_DECODE_WINDOW_BASE 0x40000000ULL
#define LK_DECODE_WINDOW_MAX_BLOCKS 96U /* 96 * 2 MiB = 192 MiB */

/* Map `blocks` 2 MiB blocks starting at LK_DECODE_WINDOW_BASE and enable the
 * MMU with caches. `blocks` must be 1..LK_DECODE_WINDOW_MAX_BLOCKS; callers
 * pick it so every address they touch lands inside the window. */
void lk_decode_window_on(unsigned blocks);

/* Same window, two disjoint 2 MiB-block ranges inside the same 1 GiB region:
 * [LK_DECODE_WINDOW_BASE, + low_blocks) and [high_base, + high_blocks). The
 * embedded-collection inflate needs the loader's own image (code and stack)
 * and a destination far above it (0x60000000, the RAM window the kernel's
 * physmap covers), and mapping everything between them would also map the
 * reserved/secure blocks at 0x48080000 and 0x50000000. */
/* `low_blocks` keeps the single-range limit; `high_blocks` is bounded by the
 * table (512 x 2 MiB = the whole 1 GiB region). */
void lk_decode_window_on_two(unsigned low_blocks, lk_u64 high_base, unsigned high_blocks);

/* Clean the whole mapped window to the point of coherency (not only the
 * payload: the decoder's locals and the stack are cached here too, and the
 * MMU-off reader that resumes must see their values in DRAM), then return to
 * the MMU-off, D-cache-off, I-cache-off state the arm64 boot protocol
 * requires. */
void lk_decode_window_off(void);
