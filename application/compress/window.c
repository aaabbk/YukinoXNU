/* Decode window with the D-cache on: a private identity map of one DRAM
 * window around the LK image, so payload inflation runs at cache speed. See
 * include/lk/decode_window.h for the protocol. The mapping tables are static
 * (4 KiB each) and only the requested 2 MiB blocks are ever populated. */

#include <lk/decode_window.h>
#include <lk/types.h>

#if defined(__aarch64__)

static lk_u64 window_l1[512] __attribute__((aligned(4096)));
static lk_u64 window_l2[512] __attribute__((aligned(4096)));
static unsigned window_blocks;

static unsigned window_cache_line(void)
{
    lk_u64 ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    return 4U << ((ctr >> 16) & 0xf);
}

static lk_u64 window_high_base;
static unsigned window_high_blocks;

void __attribute__((noinline)) lk_decode_window_on(unsigned blocks)
{
    if (!blocks || blocks > LK_DECODE_WINDOW_MAX_BLOCKS) blocks = 1;
    window_blocks = blocks;
    window_high_base = 0;
    window_high_blocks = 0;
    lk_u64 mmfr0;
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    lk_u64 ips = mmfr0 & 0xf;
    for (unsigned i = 0; i < blocks; i++)
        window_l2[i] = (LK_DECODE_WINDOW_BASE + (lk_u64)i * 0x200000ULL) |
                       0x705ULL; /* block, AF, inner-shareable, AttrIndx 1 */
    window_l1[(unsigned)(LK_DECODE_WINDOW_BASE >> 30)] =
        (lk_u64)(lk_uptr)window_l2 | 0x3ULL;
    /* 39-bit VA, 4 KiB granule, write-back inner/outer, TTBR1 walks disabled. */
    lk_u64 tcr1 = 25ULL | 1ULL << 8 | 1ULL << 10 | 3ULL << 12 |
                 25ULL << 16 | 1ULL << 23 | 2ULL << 30 | ips << 32;
    lk_u64 tcr2 = 25ULL | 1ULL << 8 | 1ULL << 10 | 3ULL << 12 | ips << 16;
    /* Attr0 = Device-nGnRnE, Attr1 = Normal write-back non-transient. */
    lk_u64 l1 = (lk_u64)(lk_uptr)window_l1;
    /* Drop any line the bootloader may have left behind in this window: with
     * the MMU off the VA is the PA, so plain invalidation is enough. */
    unsigned line = window_cache_line();
    for (lk_u64 at = LK_DECODE_WINDOW_BASE;
         at < LK_DECODE_WINDOW_BASE + (lk_u64)blocks * 0x200000ULL;
         at += line)
        __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    __asm__ volatile(
        "dsb sy\n"
        "mrs x9, CurrentEL\n"
        "lsr x9, x9, #2\n"
        "cmp x9, #2\n"
        "b.eq 1f\n"
        "msr mair_el1, %0\n"
        "msr tcr_el1, %1\n"
        "msr ttbr0_el1, %2\n"
        "dsb sy\n"
        "tlbi vmalle1\n"
        "dsb sy\n"
        "isb\n"
        "mrs x9, sctlr_el1\n"
        "orr x9, x9, #1\n"
        "orr x9, x9, #4\n"
        "orr x9, x9, #0x1000\n"
        "msr sctlr_el1, x9\n"
        "isb\n"
        "b 2f\n"
        "1:\n"
        "msr mair_el2, %0\n"
        "msr tcr_el2, %3\n"
        "msr ttbr0_el2, %2\n"
        "dsb sy\n"
        "tlbi alle2\n"
        "dsb sy\n"
        "isb\n"
        "mrs x9, sctlr_el2\n"
        "orr x9, x9, #1\n"
        "orr x9, x9, #4\n"
        "orr x9, x9, #0x1000\n"
        "msr sctlr_el2, x9\n"
        "isb\n"
        "2:\n"
        "ic iallu\n"
        "dsb sy\n"
        "isb\n"
        :
        : "r"(0xFF00ULL), "r"(tcr1), "r"(l1), "r"(tcr2)
        : "x9", "memory");
}

/* Two disjoint ranges inside the same 1 GiB region the tables cover. */
void __attribute__((noinline)) lk_decode_window_on_two(unsigned low_blocks,
                                                       lk_u64 high_base,
                                                       unsigned high_blocks)
{
    if (!low_blocks || low_blocks > LK_DECODE_WINDOW_MAX_BLOCKS) low_blocks = 1;
    const lk_u64 region = LK_DECODE_WINDOW_BASE;
    /* The table covers the whole 1 GiB region (512 blocks), not just the 96
     * blocks the single-range API reaches: the output buffer sits at
     * 0x60000000, index 256, far beyond that. */
    if (high_base < region || !high_blocks || high_blocks > 512U ||
        ((high_base - region) >> 21) + high_blocks > 512U)
        return lk_decode_window_on(low_blocks);
    window_blocks = low_blocks;
    window_high_base = high_base;
    window_high_blocks = high_blocks;
    /* Start from an empty table: a previous mapping (the XNU console capsule
     * uses the same tables) must not leave a block mapped between the two
     * ranges we are about to describe. */
    for (unsigned i = 0; i < 512; ++i) window_l2[i] = 0;
    lk_u64 mmfr0;
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    lk_u64 ips = mmfr0 & 0xf;
    for (unsigned i = 0; i < low_blocks; i++)
        window_l2[i] = (region + (lk_u64)i * 0x200000ULL) | 0x705ULL;
    const unsigned first = (unsigned)((high_base - region) >> 21);
    for (unsigned i = 0; i < high_blocks; ++i)
        window_l2[first + i] = (high_base + (lk_u64)i * 0x200000ULL) | 0x705ULL;
    window_l1[(unsigned)(region >> 30)] = (lk_u64)(lk_uptr)window_l2 | 0x3ULL;
    lk_u64 tcr1 = 25ULL | 1ULL << 8 | 1ULL << 10 | 3ULL << 12 |
                 25ULL << 16 | 1ULL << 23 | 2ULL << 30 | ips << 32;
    lk_u64 tcr2 = 25ULL | 1ULL << 8 | 1ULL << 10 | 3ULL << 12 | ips << 16;
    unsigned line = window_cache_line();
    for (unsigned i = 0; i < low_blocks; i++)
        for (lk_u64 at = region + (lk_u64)i * 0x200000ULL;
             at < region + (lk_u64)(i + 1) * 0x200000ULL; at += line)
            __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    for (unsigned i = 0; i < high_blocks; ++i)
        for (lk_u64 at = high_base + (lk_u64)i * 0x200000ULL;
             at < high_base + (lk_u64)(i + 1) * 0x200000ULL; at += line)
            __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    lk_u64 l1 = (lk_u64)(lk_uptr)window_l1;
    __asm__ volatile(
        "dsb sy\n"
        "mrs x9, CurrentEL\n"
        "lsr x9, x9, #2\n"
        "cmp x9, #2\n"
        "b.eq 1f\n"
        "msr mair_el1, %0\n"
        "msr tcr_el1, %1\n"
        "msr ttbr0_el1, %2\n"
        "dsb sy\n"
        "tlbi vmalle1\n"
        "dsb sy\n"
        "isb\n"
        "mrs x9, sctlr_el1\n"
        "orr x9, x9, #1\n"
        "orr x9, x9, #4\n"
        "orr x9, x9, #0x1000\n"
        "msr sctlr_el1, x9\n"
        "isb\n"
        "b 2f\n"
        "1:\n"
        "msr mair_el2, %0\n"
        "msr tcr_el2, %3\n"
        "msr ttbr0_el2, %2\n"
        "dsb sy\n"
        "tlbi alle2\n"
        "dsb sy\n"
        "isb\n"
        "mrs x9, sctlr_el2\n"
        "orr x9, x9, #1\n"
        "orr x9, x9, #4\n"
        "orr x9, x9, #0x1000\n"
        "msr sctlr_el2, x9\n"
        "isb\n"
        "2:\n"
        "ic iallu\n"
        "dsb sy\n"
        "isb\n"
        :
        : "r"(0xFF00ULL), "r"(tcr1), "r"(l1), "r"(tcr2)
        : "x9", "memory");
}

void __attribute__((noinline)) lk_decode_window_off(void)
{
    unsigned blocks = window_blocks;
    if (!blocks) return;
    unsigned line = window_cache_line();
    lk_u64 end = LK_DECODE_WINDOW_BASE + (lk_u64)blocks * 0x200000ULL;
    for (lk_u64 at = LK_DECODE_WINDOW_BASE; at < end; at += line)
        __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
    if (window_high_blocks) {
        lk_u64 high_end = window_high_base + (lk_u64)window_high_blocks * 0x200000ULL;
        for (lk_u64 at = window_high_base; at < high_end; at += line)
            __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
        window_high_blocks = 0;
    }
    __asm__ volatile(
        "dsb sy\n"
        "mrs x9, CurrentEL\n"
        "lsr x9, x9, #2\n"
        "cmp x9, #2\n"
        "b.eq 1f\n"
        "mrs x9, sctlr_el1\n"
        "bic x9, x9, #1\n"
        "bic x9, x9, #4\n"
        "bic x9, x9, #0x1000\n"
        "msr sctlr_el1, x9\n"
        "isb\n"
        "tlbi vmalle1\n"
        "dsb sy\n"
        "isb\n"
        "b 2f\n"
        "1:\n"
        "mrs x9, sctlr_el2\n"
        "bic x9, x9, #1\n"
        "bic x9, x9, #4\n"
        "bic x9, x9, #0x1000\n"
        "msr sctlr_el2, x9\n"
        "isb\n"
        "tlbi alle2\n"
        "dsb sy\n"
        "isb\n"
        "2:\n"
        ::: "x9", "memory");
}

#else

void lk_decode_window_on(unsigned blocks) { (void)blocks; }
void lk_decode_window_on_two(unsigned low_blocks, lk_u64 high_base, unsigned high_blocks)
{
    (void)low_blocks; (void)high_base; (void)high_blocks;
}
void lk_decode_window_off(void) {}

#endif
