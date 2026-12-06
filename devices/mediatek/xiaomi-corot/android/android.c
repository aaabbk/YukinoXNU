/* corot (MT6985) Android chainload: the strong platform hooks behind the
 * boot-menu Android and Recovery entries, following docs/lk-boot-menu.md.
 *
 * The corot loader accepts only the legacy v2 boot header and caps both the
 * gzip kernel output (~15 MiB) and the ramdisk it will map (below 44.6 MiB),
 * so the LK image stays tiny and nothing bulky rides in the boot ramdisk.
 * The loader also verifies this partition's AVB footer and vbmeta, so the
 * boot image must end before the captured vbmeta offset; the Android Image
 * therefore rides at a fixed 2 MiB offset, written as a self-describing
 * "YKAL" payload (text_offset, declared image size, stream bytes) followed
 * by a gzip-compressed stream. The stock initrd is not stored here at all: LK
 * keeps the initrd the loader already placed and pointed the live FDT at
 * (that copy still owns the load-time bootconfig tail), falls back to reading
 * init_boot_b and vendor_boot_b through the inherited UFS controller only when
 * that region holds no ramdisk, inflates the gzip stream straight to a
 * 2 MiB-aligned target well above LK, the FDT and the initrd, and enters it
 * with the live FDT. Recovery additionally rewrites the chosen bootargs,
 * dropping the androidboot tokens and the bootconfig token, so the ramdisk's
 * force_normal_boot cannot override the recovery request. */
#include <lk/boot.h>
#include <lk/cpu.h>
#include <lk/fdt.h>
#include <lk/gzip.h>
#include <lk/log.h>
#include <lk/memory.h>
#include <lk/platform.h>
#include <lk/types.h>
#include <platform/watchdog.h>

extern char __image_start[] __attribute__((visibility("hidden")));
extern char __image_end[] __attribute__((visibility("hidden")));
void lk_android_chain_entry(void *fdt, void *source, lk_u64 bytes,
                            void *entry, void *stub)
    __attribute__((visibility("hidden")));
extern char lk_android_chain_stub[] __attribute__((visibility("hidden")));
extern char lk_android_chain_stub_end[] __attribute__((visibility("hidden")));

/* The Image is first decoded to a staging address above the FDT and the
 * payload staging window, then a self-contained stub copies it to the
 * standard kernel base 0x40000000 right before entry (the copy overwrites
 * LK, which is fine because the stub never returns). The final location
 * matches what the stock bootloader and Pearl use; some MTK kernels hang
 * early when loaded elsewhere. */
#define ANDROID_IMAGE_TARGET 0x49000000ULL
#define ANDROID_CHAIN_DST 0x40000000ULL
#define ANDROID_CHAIN_STUB 0x4C000000ULL

/* Payload header inside the concatenated initrd: "YKAL" magic,
 * text_offset (LE64), declared image size (LE64), stream bytes (LE64),
 * then a plain LZMA1 alone stream. The payload rides as a DLKM vendor
 * ramdisk fragment, which lands deep inside the initrd behind the
 * generic and platform ramdisks, so the scan covers the whole region. */
#define ANDROID_PAYLOAD_HEADER 28

static struct lk_fdt chain_tree;
static struct lk_fdt *payload_tree;
static char rebuilt_bootargs[2048];
/* Short failure tag ("ufs-1", "rd-3", ...) shown beneath the menu entry. */
static char android_detail[20];
/* Set when the loader's bootconfig blob behind the ramdisks is still intact. */
static int android_bootconfig_tail;

static int bootconfig_tail_end(lk_u64 end);
static int write_android_bootargs(lk_u64 initrd_bytes, int bootconfig);

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | (lk_u32)p[1] << 8 | (lk_u32)p[2] << 16 |
           (lk_u32)p[3] << 24;
}

static lk_u64 read_le64(const unsigned char *p)
{
    return (lk_u64)read_le32(p) | (lk_u64)read_le32(p + 4) << 32;
}

_Noreturn static void android_refused(const char *reason)
{
    lk_puts(reason);
    /* The reason alone does not say where the lookup stopped; print the tag
     * the failing helper recorded so one boot is enough to locate it. */
    if (android_detail[0]) {
        lk_puts("YukinoXNU: android detail=");
        lk_puts(android_detail);
        lk_puts("\n");
    }
#if defined(__aarch64__)
    for (;;) __asm__ volatile("wfe");
#else
    for (;;) ;
#endif
}

void lk_platform_android_notify(struct lk_fdt *tree)
{
    payload_tree = tree;
}

/* --- Minimal LZMA1 alone decoder (range coder, literal/match/rep) --- */

#define LZMA_NUM_STATES 12
#define LZMA_NUM_POS_STATES 16
#define LZMA_NUM_LEN_TO_POS_STATES 4
#define LZMA_END_POS_MODEL 14
#define LZMA_NUM_FULL_DISTANCES (1 << (LZMA_END_POS_MODEL >> 1))

struct lzma_length_model {
    lk_u16 choice[2];
    lk_u16 high[256];
    lk_u16 low[LZMA_NUM_POS_STATES][8];
    lk_u16 mid[LZMA_NUM_POS_STATES][8];
};

struct lzma_decoder {
    const unsigned char *in;
    lk_u64 in_len, in_pos;
    unsigned char *out;
    lk_u64 out_cap, out_len;
    int in_overrun, out_full;
    lk_u32 range, code;
    unsigned lc, lp, pb;
    unsigned state;
    lk_u32 rep0, rep1, rep2, rep3;
    lk_u16 is_match[LZMA_NUM_STATES][LZMA_NUM_POS_STATES];
    lk_u16 is_rep[LZMA_NUM_STATES];
    lk_u16 is_rep_g0[LZMA_NUM_STATES];
    lk_u16 is_rep_g1[LZMA_NUM_STATES];
    lk_u16 is_rep_g2[LZMA_NUM_STATES];
    lk_u16 is_rep0_long[LZMA_NUM_STATES][LZMA_NUM_POS_STATES];
    lk_u16 pos_slot[LZMA_NUM_LEN_TO_POS_STATES][64];
    lk_u16 spec_pos[LZMA_NUM_FULL_DISTANCES - LZMA_END_POS_MODEL];
    lk_u16 align_bits[16];
    /* Matches and rep-matches carry two fully independent length
     * models, exactly like the reference decoders. */
    struct lzma_length_model match_len, rep_len;
    lk_u16 literal[0x300 << 4];
};

static int lzma_in_byte(struct lzma_decoder *s)
{
    if (s->in_pos >= s->in_len) {
        s->in_overrun = 1;
        return 0;
    }
    return s->in[s->in_pos++];
}

static void lzma_normalize(struct lzma_decoder *s)
{
    if (s->range < (lk_u32)1 << 24) {
        s->range <<= 8;
        s->code = (s->code << 8) | (unsigned)lzma_in_byte(s);
    }
}

static int lzma_bit(struct lzma_decoder *s, lk_u16 *prob)
{
    lk_u32 bound = (s->range >> 11) * *prob;
    int bit;
    if (s->code < bound) {
        s->range = bound;
        *prob = (lk_u16)(*prob + ((2048 - *prob) >> 5));
        bit = 0;
    } else {
        s->range -= bound;
        s->code -= bound;
        *prob = (lk_u16)(*prob - (*prob >> 5));
        bit = 1;
    }
    lzma_normalize(s);
    return bit;
}

/* MSB-first bittree: `bits` levels under probs[1..]. */
static unsigned lzma_tree(struct lzma_decoder *s, lk_u16 *probs, unsigned bits)
{
    unsigned symbol = 1;
    do {
        symbol = (symbol << 1) | (unsigned)lzma_bit(s, &probs[symbol]);
    } while (symbol < (unsigned)1 << bits);
    return symbol - ((unsigned)1 << bits);
}

/* LSB-first bittree starting at probs[start]; collects `bits` bits. */
static unsigned lzma_tree_reverse(struct lzma_decoder *s, lk_u16 *probs,
                                  unsigned bits, unsigned start)
{
    unsigned symbol = start, result = 0;
    for (unsigned i = 0; i < bits; i++) {
        unsigned bit = (unsigned)lzma_bit(s, &probs[symbol]);
        symbol = (symbol << 1) | bit;
        result |= bit << i;
    }
    return result;
}

/* Probability-free direct bits from the range coder. */
static unsigned lzma_direct_bits(struct lzma_decoder *s, unsigned bits)
{
    unsigned result = 0;
    do {
        s->range >>= 1;
        s->code -= s->range;
        unsigned carry = (unsigned)0 - (s->code >> 31);
        s->code += s->range & carry;
        lzma_normalize(s);
        result = (result << 1) + (carry + 1);
    } while (--bits);
    return result;
}

/* Length decoder: choice[2] + low/mid[16][8] + a 256-entry high tree,
 * selected per match flavour. */
static unsigned lzma_decode_length(struct lzma_decoder *s,
                                   struct lzma_length_model *len,
                                   unsigned pos_state)
{
    if (!lzma_bit(s, &len->choice[0]))
        return 2 + lzma_tree(s, len->low[pos_state], 3);
    if (!lzma_bit(s, &len->choice[1]))
        return 10 + lzma_tree(s, len->mid[pos_state], 3);
    return 18 + lzma_tree(s, len->high, 8);
}

static void lzma_emit(struct lzma_decoder *s, unsigned char byte)
{
    if (s->out_len == s->out_cap) {
        s->out_full = 1;
        return;
    }
    s->out[s->out_len++] = byte;
}

static void lzma_copy_match(struct lzma_decoder *s, lk_u32 distance,
                            unsigned length)
{
    /* distance 0 (the previous byte) is legal; only distances reaching
     * past the produced output are malformed. */
    if (distance >= s->out_len) {
        s->in_overrun = 1;
        return;
    }
    for (unsigned i = 0; i < length; i++) {
        if (s->out_len == s->out_cap) {
            s->out_full = 1;
            return;
        }
        s->out[s->out_len] = s->out[s->out_len - distance - 1];
        s->out_len++;
    }
}

/* Decode one LZMA1 alone stream into out. Returns 0 when the stream
 * terminates cleanly (end marker or output cap reached), -1 on any
 * malformed input. The produced byte count lands in *produced.
 * The range coder needs several DRAM-resident probability updates per output
 * byte, which is far too slow with the MMU and D-cache off, so the shipped
 * payload is gzip and this decoder is retained only as a reference. */
static int __attribute__((unused))
lzma_decode(const unsigned char *stream, lk_u64 stream_len,
            unsigned char *out, lk_u64 out_cap, lk_u64 *produced)
{
    if (stream_len < 14 || out_cap < 1) return -1;
    unsigned props = stream[0];
    if (props >= 9 * 5 * 5) return -1;
    lk_u64 dict_size = read_le32(stream + 1);
    if (!dict_size || dict_size > (lk_u64)1 << 33) return -1;
    static struct lzma_decoder decoder;
    struct lzma_decoder *s = &decoder;
    s->lc = props % 9;
    s->lp = props / 9 % 5;
    s->pb = props / 45;
    if (s->lc + s->lp > 4) return -1;
    s->in = stream;
    s->in_len = stream_len;
    s->in_pos = 13;
    s->out = out;
    s->out_cap = out_cap;
    s->out_len = 0;
    s->in_overrun = s->out_full = 0;
    s->range = 0xffffffffU;
    s->code = 0;
    s->state = 0;
    s->rep0 = s->rep1 = s->rep2 = s->rep3 = 0;
    for (unsigned i = 0; i < LZMA_NUM_STATES; i++) {
        for (unsigned j = 0; j < LZMA_NUM_POS_STATES; j++) {
            s->is_match[i][j] = 1024;
            s->is_rep0_long[i][j] = 1024;
        }
        s->is_rep[i] = s->is_rep_g0[i] = s->is_rep_g1[i] = s->is_rep_g2[i] = 1024;
    }
    for (unsigned i = 0; i < LZMA_NUM_LEN_TO_POS_STATES; i++)
        for (unsigned j = 0; j < 64; j++) s->pos_slot[i][j] = 1024;
    for (unsigned i = 0; i < LZMA_NUM_FULL_DISTANCES - LZMA_END_POS_MODEL; i++)
        s->spec_pos[i] = 1024;
    for (unsigned i = 0; i < 16; i++) s->align_bits[i] = 1024;
    for (unsigned i = 0; i < 2; i++) {
        s->match_len.choice[i] = 1024;
        s->rep_len.choice[i] = 1024;
    }
    for (unsigned i = 0; i < 256; i++) {
        s->match_len.high[i] = 1024;
        s->rep_len.high[i] = 1024;
    }
    for (unsigned i = 0; i < LZMA_NUM_POS_STATES; i++)
        for (unsigned j = 0; j < 8; j++) {
            s->match_len.low[i][j] = s->match_len.mid[i][j] = 1024;
            s->rep_len.low[i][j] = s->rep_len.mid[i][j] = 1024;
        }
    for (unsigned i = 0; i < (unsigned)(0x300 << 4); i++)
        s->literal[i] = 1024;
    if (lzma_in_byte(s)) return -1; /* range coder init byte must be 0 */
    for (int i = 0; i < 4; i++)
        s->code = (s->code << 8) | (unsigned)lzma_in_byte(s);
    if (s->in_overrun) return -1;

    /* Inflating 48 MiB with the MMU and D-cache off takes a while, so report
     * every 4 MiB. Without it a long decode is indistinguishable from a hang. */
    lk_u64 progress = 0;
    for (;;) {
        if (s->out_len >= progress) {
            progress = s->out_len + 0x400000ULL;
#ifdef LK_DEBUG
            lk_puts("YukinoXNU: Android decode ");
            lk_putdec(s->out_len);
            lk_puts("\n");
#endif
        }
        if (s->in_overrun) return -1;
        if (s->out_full) break; /* cap reached: caller checks the count */
        unsigned pos_state =
            (unsigned)(s->out_len & (((lk_u64)1 << s->pb) - 1));
        if (!lzma_bit(s, &s->is_match[s->state][pos_state])) {
            unsigned prev = s->out_len ? s->out[s->out_len - 1] : 0;
            lk_u16 *probs =
                s->literal +
                (unsigned)(0x300 *
                    (((s->out_len & (((lk_u64)1 << s->lp) - 1)) << s->lc) |
                     (prev >> (8 - s->lc))));
            unsigned symbol = 1;
            if (s->state >= 7) {
                if (s->rep0 >= s->out_len) return -1;
                unsigned match_byte = s->out[s->out_len - s->rep0 - 1];
                do {
                    unsigned match_bit = (match_byte >> 7) & 1;
                    match_byte <<= 1;
                    unsigned bit = (unsigned)lzma_bit(
                        s, &probs[((1 + match_bit) << 8) + symbol]);
                    symbol = (symbol << 1) | bit;
                    if (match_bit != bit) break;
                } while (symbol < 0x100);
            }
            while (symbol < 0x100)
                symbol = (symbol << 1) |
                         (unsigned)lzma_bit(s, &probs[symbol]);
            lzma_emit(s, (unsigned char)(symbol - 0x100));
            s->state = s->state < 4 ? 0 : s->state < 10 ? s->state - 3
                                                        : s->state - 6;
            continue;
        }
        unsigned length;
        if (lzma_bit(s, &s->is_rep[s->state])) {
            if (!lzma_bit(s, &s->is_rep_g0[s->state])) {
                if (!lzma_bit(s,
                        &s->is_rep0_long[s->state][pos_state])) {
                    /* short rep: a single repeated byte */
                    s->state = s->state < 7 ? 9 : 11;
                    if (s->rep0 >= s->out_len) return -1;
                    lzma_emit(s, s->out[s->out_len - s->rep0 - 1]);
                    continue;
                }
                length = lzma_decode_length(s, &s->rep_len, pos_state);
            } else {
                lk_u32 distance;
                if (!lzma_bit(s, &s->is_rep_g1[s->state])) {
                    distance = s->rep1;
                    s->rep1 = s->rep0;
                } else {
                    if (!lzma_bit(s, &s->is_rep_g2[s->state])) {
                        distance = s->rep2;
                        s->rep2 = s->rep1;
                    } else {
                        distance = s->rep3;
                        s->rep3 = s->rep2;
                    }
                    s->rep2 = s->rep1;
                }
                s->rep1 = s->rep0;
                s->rep0 = distance;
                length = lzma_decode_length(s, &s->rep_len, pos_state);
            }
            s->state = s->state < 7 ? 8 : 11;
            if (s->out_full || s->in_overrun) break;
            lzma_copy_match(s, s->rep0, length);
            continue;
        }
        /* new match */
        s->rep3 = s->rep2;
        s->rep2 = s->rep1;
        s->rep1 = s->rep0;
        length = lzma_decode_length(s, &s->match_len, pos_state);
        unsigned len_state = length - 2 < LZMA_NUM_LEN_TO_POS_STATES
                                 ? length - 2
                                 : LZMA_NUM_LEN_TO_POS_STATES - 1;
        unsigned slot = lzma_tree(s, s->pos_slot[len_state], 6);
        lk_u32 distance;
        if (slot < 4) {
            distance = slot;
        } else {
            unsigned direct = (slot >> 1) - 1;
            distance = (2 | (slot & 1)) << direct;
            if (slot < LZMA_END_POS_MODEL) {
                /* The base lands one element before spec_pos[0] when
                 * slot == 4; like xz's decoder we rely on the tree
                 * starting at index 1, so the first read hits [0].
                 * Left-associative pointer math keeps slot == 4 from
                 * wrapping an unsigned subtraction. */
                distance += lzma_tree_reverse(
                    s, s->spec_pos + distance - slot - 1, direct, 1);
            } else {
                distance += lzma_direct_bits(s, direct - 4) << 4;
                distance += lzma_tree_reverse(s, s->align_bits, 4, 1);
            }
        }
        if (distance == 0xffffffffU) break; /* end marker */
        s->rep0 = distance;
        s->state = s->state < 7 ? 7 : 10;
        if (s->out_full || s->in_overrun) break;
        lzma_copy_match(s, distance, length);
    }
    if (s->in_overrun) return -1;
    *produced = s->out_len;
    return 0;
}

/* The gzip/deflate inflate lives in application/compress/gzip.c now and is
 * shared with the XNU payload path; see include/lk/gzip.h. The decode-window
 * MMU armour below stays private to this chainloader. */

#if defined(__aarch64__)
/* --- Decode window with the D-cache on ---
 *
 * LK runs with SCTLR_EL1.M=C=I=0, so every access is Device-nGnRnE: a single
 * byte costs a full DDR round trip with no write combining, and every
 * instruction fetch is another one. Inflating 47.5 MiB that way takes minutes.
 * Armour the decode with a private identity map of the one 128 MiB DRAM window
 * it touches (LK, the Image target and the staging buffer) as Normal write-back
 * and turn on the D- and I-caches, run the decoder from cache, clean the whole
 * window back to the point of coherency and drop back to the MMU-off boot
 * protocol before any console or UFS access. Two 4 KiB tables hold 2 MiB
 * blocks, so nothing else in the address space is mapped and a stray access
 * faults instead of silently picking up the wrong memory attributes. */
#define ANDROID_MMU_BASE 0x40000000ULL
#define ANDROID_MMU_BLOCKS 96U /* 96 * 2 MiB = 192 MiB: LK..decode target */

static lk_u64 android_l1[512] __attribute__((aligned(4096)));
static lk_u64 android_l2[512] __attribute__((aligned(4096)));

static unsigned android_cache_line(void)
{
    lk_u64 ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    return 4U << ((ctr >> 16) & 0xf);
}

static void __attribute__((noinline)) android_mmu_enable(void)
{
    lk_u64 mmfr0;
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    lk_u64 ips = mmfr0 & 0xf;
    for (unsigned i = 0; i < ANDROID_MMU_BLOCKS; i++)
        android_l2[i] = (ANDROID_MMU_BASE + (lk_u64)i * 0x200000ULL) |
                        0x705ULL; /* block, AF, inner-shareable, AttrIndx 1 */
    android_l1[(unsigned)(ANDROID_MMU_BASE >> 30)] =
        (lk_u64)(lk_uptr)android_l2 | 0x3ULL;
    /* 39-bit VA, 4 KiB granule, write-back inner/outer, TTBR1 walks disabled. */
    lk_u64 tcr1 = 25ULL | 1ULL << 8 | 1ULL << 10 | 3ULL << 12 |
                 25ULL << 16 | 1ULL << 23 | 2ULL << 30 | ips << 32;
    lk_u64 tcr2 = 25ULL | 1ULL << 8 | 1ULL << 10 | 3ULL << 12 | ips << 16;
    /* Attr0 = Device-nGnRnE, Attr1 = Normal write-back non-transient. */
    lk_u64 l1 = (lk_u64)(lk_uptr)android_l1;
    /* Drop any line the bootloader may have left behind in this window: with
     * the MMU off the VA is the PA, so plain invalidation is enough. */
    unsigned line = android_cache_line();
    for (lk_u64 at = ANDROID_MMU_BASE;
         at < ANDROID_MMU_BASE + (lk_u64)ANDROID_MMU_BLOCKS * 0x200000ULL;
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

/* Write back the whole mapped window (not only the Image: the decoder's
 * locals and the stack are cached here too, and the MMU-off reader that
 * resumes below must see their values in DRAM), then return to the MMU-off,
 * D-cache-off, I-cache-off state the arm64 boot protocol requires. */
static void __attribute__((noinline)) android_mmu_disable(void)
{
    unsigned line = android_cache_line();
    lk_u64 end = ANDROID_MMU_BASE + (lk_u64)ANDROID_MMU_BLOCKS * 0x200000ULL;
    for (lk_u64 at = ANDROID_MMU_BASE; at < end; at += line)
        __asm__ volatile("dc cvac, %0" :: "r"(at) : "memory");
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
static void android_mmu_enable(void) {}
static void android_mmu_disable(void) {}
#endif

/* The loader caps the ramdisk it will map (the stock initrd already claims
 * 44.6 of its ~48 MiB) and verifies this partition's AVB footer and vbmeta,
 * so the boot image must end before the captured vbmeta offset (0x17dd000).
 * Nothing bulky rides in the boot ramdisk; the Android Image lives at a
 * fixed offset with a 28-byte "YKAL" header, and the stock initrd is
 * read straight from init_boot_b and vendor_boot_b through UFS when Android
 * is selected, so the menu never powers up the controller itself. The offset
 * itself is derived from the image front by build/lk.mk: 6 MiB when the XNU
 * payload is embedded in the kernel slot, the historical 2 MiB otherwise. */
#ifndef LK_ANDROID_FLASH_PAYLOAD_OFFSET
#define LK_ANDROID_FLASH_PAYLOAD_OFFSET 0x200000ULL
#endif
#define ANDROID_FLASH_STAGE 0x45000000ULL
#define ANDROID_FLASH_STAGE_BYTES 0x1800000ULL /* 24 MiB payload staging window */
#define ANDROID_FLASH_PARTITION "boot_b"
#define ANDROID_INIT_PARTITION "init_boot_b"
#define ANDROID_VENDOR_PARTITION "vendor_boot_b"
#define ANDROID_INITRAMFS_TARGET 0x66f00000ULL
#define ANDROID_RAMDISK_MAX 0x4000000ULL

extern int lk_platform_android_storage_partition(const char *, lk_u64 *, lk_u64 *);
extern int lk_platform_android_storage_read(const char *, lk_u64, lk_u32, void *);
extern int lk_platform_android_storage_status(void);

static const unsigned char *cached_stream;
static lk_u64 cached_fields[3];
static unsigned char boot_header[4096] __attribute__((aligned(8)));

static void set_detail(const char *tag, int error)
{
    char *p = android_detail;
    while (*tag) *p++ = *tag++;
    if (error < 0) {
        *p++ = '-';
        error = -error;
    }
    *p++ = (char)('0' + error % 10);
    *p = 0;
}

/* Find a valid YKAL header in [begin, limit) and return its LZMA stream. */
static const unsigned char *scan_payload(lk_u64 begin, lk_u64 limit,
                                         lk_u64 *stream_bytes,
                                         lk_u64 *text_offset,
                                         lk_u64 *declared)
{
    for (lk_u64 p = begin; p + ANDROID_PAYLOAD_HEADER + 14 <= limit; p += 4) {
        const unsigned char *q = (const unsigned char *)(lk_uptr)p;
        if (q[0] != 'Y' || q[1] != 'K' || q[2] != 'A' || q[3] != 'L')
            continue;
        lk_u64 offset = read_le64(q + 4);
        lk_u64 size = read_le64(q + 12);
        lk_u64 bytes = read_le64(q + 20);
        if (offset > 0x200000 || size < 0x100000 ||
            size > 0x10000000ULL || bytes < 14 ||
            p + ANDROID_PAYLOAD_HEADER + bytes > limit)
            continue;
        *stream_bytes = bytes;
        *text_offset = offset;
        *declared = size;
        return q + ANDROID_PAYLOAD_HEADER;
    }
    return 0;
}

/* The payload is read in page-aligned spans straight into the staging window:
 * the 28-byte header sits at the start of the first span, so the gzip stream
 * stays contiguous at stage + 28 and neither the file offset nor the DRAM
 * destination ever needs an unaligned bounce copy. */
#define ANDROID_FLASH_FIRST_CHUNK 0x100000U

static const unsigned char *flash_payload(lk_u64 *stream_bytes,
                                          lk_u64 *text_offset,
                                          lk_u64 *declared)
{
    unsigned char *stage = (unsigned char *)(lk_uptr)ANDROID_FLASH_STAGE;
    int error = lk_platform_android_storage_read(ANDROID_FLASH_PARTITION,
                                                 LK_ANDROID_FLASH_PAYLOAD_OFFSET,
                                                 ANDROID_FLASH_FIRST_CHUNK,
                                                 stage);
    if (error) {
        set_detail("ufs", error);
        return 0;
    }
    if (stage[0] != 'Y' || stage[1] != 'K' || stage[2] != 'A' ||
        stage[3] != 'L') {
        set_detail("mb", 0);
        return 0;
    }
    lk_u64 offset = read_le64(stage + 4);
    lk_u64 size = read_le64(stage + 12);
    lk_u64 bytes = read_le64(stage + 20);
    if (offset > 0x200000 || size < 0x100000 || size > 0x10000000ULL ||
        bytes < 14 || bytes > ANDROID_FLASH_STAGE_BYTES - ANDROID_PAYLOAD_HEADER) {
        set_detail("sz", 0);
        return 0;
    }
    if (ANDROID_PAYLOAD_HEADER + bytes > ANDROID_FLASH_FIRST_CHUNK) {
        lk_u64 head = ANDROID_FLASH_FIRST_CHUNK - ANDROID_PAYLOAD_HEADER;
        error = lk_platform_android_storage_read(
            ANDROID_FLASH_PARTITION,
            LK_ANDROID_FLASH_PAYLOAD_OFFSET + ANDROID_FLASH_FIRST_CHUNK,
            (lk_u32)(bytes - head), stage + ANDROID_FLASH_FIRST_CHUNK);
        if (error) {
            set_detail("rd", error);
            return 0;
        }
    }
    *stream_bytes = bytes;
    *text_offset = offset;
    *declared = size;
    return stage + ANDROID_PAYLOAD_HEADER;
}

/* Locate the Android payload: at the fixed offset the boot image carries it
 * at, read back through UFS. The live initrd is scanned only when that fails,
 * because a bytewise scan of the 60 MiB initrd costs seconds with the caches
 * off. The result is cached so repeated probes share one flash pass. */
static const unsigned char *payload_stream(lk_u64 *stream_bytes,
                                           lk_u64 *text_offset,
                                           lk_u64 *declared)
{
    if (cached_stream) {
        *stream_bytes = cached_fields[0];
        *text_offset = cached_fields[1];
        *declared = cached_fields[2];
        return cached_stream;
    }
    const unsigned char *stream = flash_payload(stream_bytes, text_offset, declared);
    if (!stream && payload_tree) {
        lk_u64 start = 0, end = 0;
        if (!lk_fdt_chosen_u64(payload_tree, "linux,initrd-start", &start) &&
            !lk_fdt_chosen_u64(payload_tree, "linux,initrd-end", &end) &&
            end > start) {
            lk_u64 limit = end;
            /* The loader can report an initrd-end that stops at the stock
             * ramdisk's tail, leaving a payload appended inside the same frame
             * just past it. Widen only into the RAM bank that backs the initrd,
             * so every read stays valid DRAM and never wanders into MMIO. */
            lk_u64 bank_end = lk_boot_status.initrd_scan_end;
            if (bank_end > end) {
                lk_u64 widened = end + 0x2000000ULL; /* 32 MiB */
                if (widened < end || widened > bank_end) widened = bank_end;
                limit = widened;
            }
            stream = scan_payload(start, limit, stream_bytes, text_offset, declared);
        }
    }
    if (stream) {
        cached_stream = stream;
        cached_fields[0] = *stream_bytes;
        cached_fields[1] = *text_offset;
        cached_fields[2] = *declared;
    }
    return stream;
}

const char *lk_platform_android_detail(void)
{
    return android_detail[0] ? android_detail : 0;
}

/* Every printk lands in the kernel's own log buffer (log_buf_len=2M from the
 * stock command line), which lives in the kernel's .bss, and .bss is inside
 * the Image that was decoded to ANDROID_IMAGE_TARGET. The buffer survives a
 * warm reset untouched, and LK only overwrites that range when it decodes the
 * next Image, so reading it before decoding shows exactly how far the previous
 * kernel got and what it said. This works without a console, a UART or a
 * ramoops node, none of which this device offers. */
#define ANDROID_KLOG_REGION_BYTES 0x2DF0000ULL
#define ANDROID_KLOG_WINDOW 0x200000U

#ifdef LK_DEBUG
static int klog_printable(unsigned char c)
{
    return (c >= 32 && c < 127) || c == '\n' || c == '\r' || c == '\t';
}

/* The banner is the first record in the buffer, so its address locates the
 * buffer. Device memory forbids unaligned loads, so the search runs on aligned
 * 64-bit words and tests all eight byte offsets inside each word. */
static const unsigned char *find_klog_banner(void)
{
    static const char banner[14] = "Linux version ";
    const lk_u64 *word = (const lk_u64 *)(lk_uptr)ANDROID_CHAIN_DST;
    lk_u64 words = ANDROID_KLOG_REGION_BYTES / 8;
    lk_u64 want[8];
    for (unsigned k = 0; k < 8; ++k) {
        want[k] = 0;
        for (unsigned j = 0; j + k < 8; ++j)
            want[k] |= (lk_u64)(unsigned char)banner[j] << (8 * j);
    }
    for (lk_u64 i = 0; i < words; ++i) {
        lk_u64 value = word[i];
        for (unsigned k = 0; k < 8; ++k) {
            if ((value >> (8 * k)) != want[k]) continue;
            const unsigned char *p = (const unsigned char *)(word + i) + k;
            int ok = 1;
            for (unsigned j = 8 - k; j < 14; ++j)
                if (p[j] != (unsigned char)banner[j]) { ok = 0; break; }
            if (ok && p[14] >= '0' && p[14] <= '9') return p;
        }
    }
    return 0;
}

static void kernel_log_emit(const char *prefix, const unsigned char *source,
                            lk_u32 bytes)
{
    static char line[72];
    lk_u32 used = 0;
    for (lk_u32 i = 0; i < bytes; ++i) {
        unsigned char c = source[i];
        if (c == '\n' || used == sizeof(line) - 2) {
            if (used) {
                line[used] = 0;
                lk_puts(prefix);
                lk_puts(line);
                lk_puts("\n");
                used = 0;
            }
            if (c != '\n') line[used++] = (char)c;
            continue;
        }
        if (c == '\r') continue;
        line[used++] = klog_printable(c) ? (char)c : '.';
    }
    if (used) {
        line[used] = 0;
        lk_puts(prefix);
        lk_puts(line);
        lk_puts("\n");
    }
}
#endif

/* Report the tail of the previous kernel's log: the last thing it printed is
 * the reason it stopped, no matter whether it panicked or was reset. */
static void report_previous_kernel_log(void)
{
#ifdef LK_DEBUG
    const unsigned char *log = find_klog_banner();
    lk_puts("YukinoXNU: klog banner=");
    lk_puts(log ? "1" : "0");
    lk_puts(" at=");
    lk_puthex((lk_u64)(lk_uptr)log);
    lk_puts("\n");
    if (!log) return;
    lk_u32 last = 0;
    for (lk_u32 i = 0; i < ANDROID_KLOG_WINDOW; ++i)
        if (klog_printable(log[i])) last = i;
    if (last > 500) {
        kernel_log_emit("YukinoXNU: klog| ", log + last - 500, 500);
    } else if (last) {
        kernel_log_emit("YukinoXNU: klog| ", log, last);
    }
#endif
}

/* One-shot trace printed before the chainload so a single boot shows where
 * the payload lookup stopped: controller state, partition geometry, the boot
 * header and the payload header. Nothing here changes the boot outcome. */
static void android_diagnose(void)
{
    int error = lk_platform_android_storage_status();
    lk_puts("YukinoXNU: android diag storage=");
    lk_putdec((lk_u64)(error < 0 ? -error : error));
    lk_puts("\n");
    if (error) return;
    lk_u64 base = 0, total = 0;
    error = lk_platform_android_storage_partition(ANDROID_FLASH_PARTITION,
                                                  &base, &total);
    lk_puts("YukinoXNU: android diag boot_b off=");
    lk_puthex(base);
    lk_puts(" bytes=");
    lk_putdec(total);
    lk_puts(" err=");
    lk_putdec((lk_u64)(error < 0 ? -error : error));
    lk_puts("\n");
    if (error) return;
    error = lk_platform_android_storage_read(ANDROID_FLASH_PARTITION, 0,
                                             (lk_u32)sizeof(boot_header),
                                             boot_header);
    lk_puts("YukinoXNU: android diag hdr err=");
    lk_putdec((lk_u64)(error < 0 ? -error : error));
    if (!error) {
        lk_puts(" magic=");
        lk_puthex(read_le32(boot_header));
        lk_puts(" hv=");
        lk_putdec(read_le32(boot_header + 40));
        lk_puts(" ramdisk=");
        lk_putdec(read_le32(boot_header + 16));
        lk_puts(" ramaddr=");
        lk_puthex(read_le32(boot_header + 20));
    }
    lk_puts("\n");
    error = lk_platform_android_storage_read(ANDROID_FLASH_PARTITION,
                                             LK_ANDROID_FLASH_PAYLOAD_OFFSET,
                                             ANDROID_PAYLOAD_HEADER, boot_header);
    lk_puts("YukinoXNU: android diag payload err=");
    lk_putdec((lk_u64)(error < 0 ? -error : error));
    if (!error) {
        lk_puts(" magic=");
        lk_puthex(read_le32(boot_header));
        lk_puts(" size=");
        lk_putdec(read_le64(boot_header + 12));
        lk_puts(" bytes=");
        lk_putdec(read_le64(boot_header + 20));
    }
    lk_puts("\n");
}

/* The corot loader loads the v2 boot ramdisk but reports a shortened, often
 * zero-length initrd in the live FDT (the menu prints "initrd 0M" for a real
 * 15.7 MiB ramdisk).  Recover the true placement from the header of the boot
 * image it just consumed: ramdisk load address and size are declared there. */
static int boot_ramdisk_bounds(lk_u64 *address, lk_u64 *size)
{
    static const char magic[8] = {'A', 'N', 'D', 'R', 'O', 'I', 'D', '!'};
    if (lk_platform_android_storage_read(ANDROID_FLASH_PARTITION, 0,
                                         (lk_u32)sizeof(boot_header), boot_header))
        return -1;
    for (unsigned i = 0; i < sizeof(magic); ++i)
        if (boot_header[i] != (unsigned char)magic[i]) return -1;
    if (read_le32(boot_header + 40) != 2) return -1;
    lk_u64 bytes = read_le32(boot_header + 16);
    lk_u64 base = read_le32(boot_header + 20);
    if (bytes < 0x100000 || !base || base + bytes < base) return -1;
    *address = base;
    *size = bytes;
    return 0;
}

static int write_chosen_u64(struct lk_fdt *tree, const char *name, lk_u64 value)
{
    const unsigned char *current;
    lk_u32 size;
    if (lk_fdt_chosen_property(tree, name, &current, &size) || !current)
        return -1;
    if (size != 4 && size != 8) return -1;
    if (size == 4 && value > 0xffffffffU) return -1;
    unsigned char *p = (unsigned char *)current;
    for (lk_u32 i = 0; i < size; ++i) p[i] = (unsigned char)(value >> (8 * i));
    return 0;
}

static int bytes_equal(const unsigned char *p, const char *text, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        if (p[i] != (unsigned char)text[i]) return 0;
    return 1;
}

static lk_u64 align_up(lk_u64 value, lk_u64 alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

/* Read the ramdisk a stock boot/vendor_boot v4 partition declares into target
 * and return its size, or -1. */
static int ramdisk_geometry(const char *name, int vendor, lk_u64 *offset,
                            lk_u64 *bytes)
{
    if (lk_platform_android_storage_read(name, 0, (lk_u32)sizeof(boot_header),
                                         boot_header))
        return -1;
    lk_u64 at, size;
    if (!vendor) {
        if (!bytes_equal(boot_header, "ANDROID!", 8) ||
            read_le32(boot_header + 40) != 4)
            return -1;
        lk_u64 kernel_bytes = read_le32(boot_header + 8);
        lk_u64 header_bytes = read_le32(boot_header + 20);
        size = read_le32(boot_header + 12);
        at = align_up(header_bytes, 4096) + align_up(kernel_bytes, 4096);
    } else {
        if (!bytes_equal(boot_header, "VNDRBOOT", 8) ||
            read_le32(boot_header + 8) != 4)
            return -1;
        lk_u64 page = read_le32(boot_header + 12);
        lk_u64 header_bytes = read_le32(boot_header + 2096);
        size = read_le32(boot_header + 24);
        if (!page || page > 65536 || (page & (page - 1))) return -1;
        at = align_up(header_bytes, page);
    }
    if (!size || size > ANDROID_RAMDISK_MAX || at + size < at) return -1;
    *offset = at;
    *bytes = size;
    return 0;
}

/* Rebuild the loader's initrd from the stock generic (init_boot) and vendor
 * (vendor_boot) ramdisks, in the order the factory loader concatenates. */
static int load_stock_initramfs(lk_u64 *start, lk_u64 *end)
{
    lk_u64 init_offset = 0, init_bytes = 0;
    lk_u64 vendor_offset = 0, vendor_bytes = 0;
    if (ramdisk_geometry(ANDROID_INIT_PARTITION, 0, &init_offset, &init_bytes) ||
        ramdisk_geometry(ANDROID_VENDOR_PARTITION, 1, &vendor_offset,
                         &vendor_bytes))
        return -1;
    /* The vendor ramdisk is by far the biggest read, so its destination must
     * sit on a 4-byte boundary for the PRDT: the compressed stream is a byte
     * sequence, so shifting the whole initrd start by up to 3 bytes keeps the
     * layout valid while letting that DMA go straight into place. */
    lk_u64 base = ANDROID_INITRAMFS_TARGET;
    while ((base + init_bytes) & 3) base++;
    if (lk_platform_android_storage_read(ANDROID_INIT_PARTITION, init_offset,
                                         (lk_u32)init_bytes,
                                         (void *)(lk_uptr)base))
        return -1;
    if (lk_platform_android_storage_read(ANDROID_VENDOR_PARTITION, vendor_offset,
                                         (lk_u32)vendor_bytes,
                                         (void *)(lk_uptr)(base + init_bytes)))
        return -1;
    *start = base;
    *end = base + init_bytes + vendor_bytes;
    return 0;
}

/* The bootloader places the stock ramdisks and then appends the bootconfig
 * blob it generated for this boot: the kernel looks for "#BOOTCONFIG" in the
 * last 12 bytes of the initrd because "bootconfig" is on the command line, and
 * that blob carries the androidboot.* options first-stage init needs. The
 * append is only ~1.2 KiB and is NOT covered by either ramdisk header, so the
 * loader's extent must be kept intact; rebuilding just the two ramdisks
 * silently drops it. */
static int initrd_signature_ok(lk_u64 address)
{
    const unsigned char *p = (const unsigned char *)(lk_uptr)address;
    /* LZ4 legacy, gzip, zstd or plain cpio newc: what MTK packs into it. */
    if (p[0] == 0x02 && p[1] == 0x21 && p[2] == 0x4c && p[3] == 0x18) return 1;
    if (p[0] == 0x1f && p[1] == 0x8b) return 1;
    if (p[0] == 0x28 && p[1] == 0xb5 && p[2] == 0x2f && p[3] == 0xfd) return 1;
    if (p[0] == '0' && p[1] == '7' && p[2] == '0' && p[3] == '7') return 1;
    return 0;
}

static void report_initrd(const char *how, lk_u64 start, lk_u64 end)
{
    lk_puts("YukinoXNU: Android initrd ");
    lk_puts(how);
    lk_puts(" at ");
    lk_puthex(start);
    lk_puts("-");
    lk_puthex(end);
    lk_puts(" bytes=");
    lk_putdec(end - start);
#ifdef LK_DEBUG
    if (end - start > 12) {
        static const char magic[12] =
            {'#', 'B', 'O', 'O', 'T', 'C', 'O', 'N', 'F', 'I', 'G', '\n'};
        const unsigned char *tail = (const unsigned char *)(lk_uptr)(end - 12);
        int match = 1;
        for (unsigned i = 0; i < 12; ++i)
            if (tail[i] != (unsigned char)magic[i]) { match = 0; break; }
        lk_puts(" bootconfig=");
        lk_puts(match ? "present" : "absent");
    }
#endif
    lk_puts("\n");
}

/* Establish the initrd the kernel will unpack. A loader-placed initrd is used
 * verbatim, because it is the only copy that still owns the bootconfig tail;
 * the stock ramdisks are rebuilt only when that region is not a ramdisk. */
static int android_initrd_bounds(lk_u64 *start, lk_u64 *end)
{
    lk_u64 fdt_start = 0, fdt_end = 0;
    int fdt_bounds =
        !lk_fdt_chosen_u64(&chain_tree, "linux,initrd-start", &fdt_start) &&
        !lk_fdt_chosen_u64(&chain_tree, "linux,initrd-end", &fdt_end) &&
        fdt_end > fdt_start && fdt_end - fdt_start >= 0x100000 &&
        fdt_end - fdt_start <= 0x8000000ULL;
    if (fdt_bounds && initrd_signature_ok(fdt_start)) {
        *start = fdt_start;
        *end = fdt_end;
        report_initrd("kept", *start, *end);
        return 0;
    }
    if (!load_stock_initramfs(start, end)) {
        /* The loader's bootconfig blob and trailer sit exactly behind the
         * vendor ramdisk and LK bulk-reads only the ramdisks, so a blob from
         * the last factory boot can still be intact in DRAM. */
        int tail = bootconfig_tail_end(*end);
        if (tail) {
#ifdef LK_DEBUG
            kernel_log_emit("YukinoXNU: bootcfg| ",
                            (const unsigned char *)(lk_uptr)*end, 240);
#endif
            *end = (lk_u64)tail;
        }
        android_bootconfig_tail = !!tail;
        report_initrd(tail ? "rebuilt+tail" : "rebuilt", *start, *end);
        return !write_chosen_u64(&chain_tree, "linux,initrd-start", *start) &&
               !write_chosen_u64(&chain_tree, "linux,initrd-end", *end) ? 0 : -1;
    }
    lk_u64 address = 0, bytes = 0;
    if (!boot_ramdisk_bounds(&address, &bytes)) {
        lk_u64 base = fdt_bounds ? fdt_start : address;
        *start = base;
        *end = base + bytes;
        if (*end <= *start) return -1;
        report_initrd("boot ramdisk", *start, *end);
        return !write_chosen_u64(&chain_tree, "linux,initrd-start", *start) &&
               !write_chosen_u64(&chain_tree, "linux,initrd-end", *end) ? 0 : -1;
    }
    if (!fdt_bounds) return -1;
    *start = fdt_start;
    *end = fdt_end;
    report_initrd("kept", *start, *end);
    return 0;
}

/* One line that says whether the kernel will see this boot's Android options
 * at all: they arrive either in the command line or in the bootconfig blob. */
static void report_android_bootargs(void)
{
#ifdef LK_DEBUG
    const unsigned char *value = 0;
    lk_u32 size = 0;
    if (lk_fdt_chosen_property(&chain_tree, "bootargs", &value, &size) || !value) {
        lk_puts("YukinoXNU: Android bootargs absent\n");
        return;
    }
    lk_u32 length = 0;
    while (length < size && value[length]) length++;
    int android = 0, bootconfig = 0;
    for (lk_u32 i = 0; i < length; ++i) {
        if (!android && i + 11 <= length &&
            bytes_equal(value + i, "androidboot", 11)) android = 1;
        if (!bootconfig && i + 10 <= length &&
            bytes_equal(value + i, "bootconfig", 10)) bootconfig = 1;
    }
    lk_puts("YukinoXNU: Android bootargs bytes=");
    lk_putdec(length);
    lk_puts(" androidboot=");
    lk_putdec((unsigned)android);
    lk_puts(" bootconfig=");
    lk_putdec((unsigned)bootconfig);
    lk_puts("\n");
#endif
}

static int image_header_fields(const unsigned char *image,
                               lk_u64 *text_offset, lk_u64 *image_size)
{
    lk_u32 code0 = read_le32(image);
    lk_u32 code1 = read_le32(image + 4);
    if (read_le32(image + 56) != 0x644d5241U) return 0;
    /* Plain branch at code0, the MZ-prefixed EFI-stub form with its
     * branch at code1, or the add-prefixed variant some Images carry. */
    int entry_ok = ((code0 & 0xfc000000U) == 0x14000000U) ||
                   (code0 == 0x91005a4dU) ||
                   ((code0 & 0xffffU) == 0x5a4dU &&
                    (code1 & 0xfc000000U) == 0x14000000U);
    if (!entry_ok) return 0;
    lk_u64 offset = read_le64(image + 8);
    lk_u64 size = read_le64(image + 16);
    if (offset > 0x200000 || size < 0x100000 || size > 0x10000000ULL) return 0;
    *text_offset = offset;
    *image_size = size;
    return 1;
}

/* Rebuild the recovery command line in a side buffer first: the source
 * tokens live in the same FDT memory the result is written back to. */
static int append_token(lk_u32 *length, const char *token, lk_u32 size)
{
    if ((lk_u64)*length + size + 1 >= sizeof(rebuilt_bootargs)) return -1;
    if (*length) rebuilt_bootargs[(*length)++] = ' ';
    for (lk_u32 i = 0; i < size; i++)
        rebuilt_bootargs[(*length)++] = token[i];
    return 0;
}

static int append_literal(lk_u32 *length, const char *token)
{
    lk_u32 size = 0;
    while (token[size]) size++;
    return append_token(length, token, size);
}

static int token_equals(const char *token, lk_u32 size, const char *literal)
{
    for (lk_u32 i = 0; i < size; i++) {
        if (!literal[i] || token[i] != literal[i]) return 0;
    }
    return literal[size] == 0;
}

static int token_starts(const char *token, lk_u32 size, const char *prefix)
{
    for (lk_u32 i = 0; i < size; i++) {
        if (!prefix[i]) return 1;
        if (token[i] != prefix[i]) return 0;
    }
    return 0;
}

static int rewrite_recovery_bootargs(struct lk_fdt *tree)
{
    const unsigned char *value;
    lk_u32 size;
    if (lk_fdt_chosen_property(tree, "bootargs", &value, &size) || !size)
        return -1;
    lk_u32 length = 0;
    lk_u32 i = 0;
    while (i < size && value[i]) {
        while (i < size && value[i] == ' ') i++;
        lk_u32 start = i;
        while (i < size && value[i] && value[i] != ' ') i++;
        lk_u32 span = i - start;
        if (!span) break;
        const char *token = (const char *)value + start;
        if (token_starts(token, span, "androidboot.")) continue;
        if (token_equals(token, span, "bootconfig")) continue;
        if (append_token(&length, token, span)) return -1;
    }
    if (append_literal(&length, "androidboot.force_normal_boot=0") ||
        append_literal(&length, "androidboot.mode=recovery") ||
        append_literal(&length, "androidboot.hardware=mt6985") ||
        append_literal(&length, "androidboot.slot_suffix=_b") ||
        append_literal(&length, "androidboot.verifiedbootstate=orange") ||
        append_literal(&length,
                       "androidboot.boot_devices=bootdevice,"
                       "soc/112b0000.ufshci,112b0000.ufshci"))
        return -1;
    if (length + 1 > size) return -1;
    unsigned char *target = (unsigned char *)value;
    for (lk_u32 j = 0; j < size; j++)
        target[j] = j < length ? (unsigned char)rebuilt_bootargs[j] : 0;
    return 0;
}

/* The stock loader appends its generated bootconfig blob directly behind the
 * vendor ramdisk, which is exactly where this rebuild ends and a place LK
 * never writes. A blob from the last factory boot therefore survives in DRAM
 * and carries the loader's own androidboot set. Accept it only when the
 * trailer is self-consistent: [data][checksum][size]["#BOOTCONFIG\n"]. */
static int bootconfig_tail_end(lk_u64 end)
{
    const unsigned char *base = (const unsigned char *)(lk_uptr)end;
    static const char magic[12] =
        {'#', 'B', 'O', 'O', 'T', 'C', 'O', 'N', 'F', 'I', 'G', '\n'};
    for (lk_u32 offset = 8; offset < 0x2000; ++offset) {
        int match = 1;
        for (unsigned i = 0; i < 12; ++i)
            if (base[offset + i] != (unsigned char)magic[i]) { match = 0; break; }
        if (!match) continue;
        lk_u32 bytes = read_le32(base + offset - 4);
        if (bytes && bytes == offset - 8)
            return (int)(end + offset + 12);
    }
    return 0;
}

static int append_decimal(lk_u32 *length, const char *prefix, lk_u64 value)
{
    char text[64];
    lk_u32 used = 0;
    while (prefix[used]) { text[used] = prefix[used]; used++; }
    char digits[20];
    lk_u32 count = 0;
    if (!value) digits[count++] = '0';
    while (value && count < sizeof(digits)) {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    }
    while (count) text[used++] = digits[--count];
    return append_token(length, text, used);
}

static int bootargs_has(lk_u32 length, const char *token)
{
    lk_u32 key = 0;
    while (token[key] && token[key] != '=') key++;
    for (lk_u32 i = 0; i + key + 1 <= length; ++i) {
        if (i && rebuilt_bootargs[i - 1] != ' ') continue;
        lk_u32 j = 0;
        while (j < key && rebuilt_bootargs[i + j] == token[j]) j++;
        if (j == key && rebuilt_bootargs[i + key] == '=') return 1;
    }
    return 0;
}

/* The stock loader also rewrites the kernel command line: it appends this
 * boot's Android options, hwid/aee accounting and debug_ext.initrd_size, and
 * terminates the line with "bootconfig". LK must do the same, otherwise
 * first-stage init never learns the slot, the verity mode or the boot devices
 * and reboots about two seconds in. The property has no spare bytes, so the
 * line is rebuilt: accounting tokens this device's DTB already owns are
 * dropped, everything the loader supplied is kept, and only missing Android
 * options are appended. */
static int write_android_bootargs(lk_u64 initrd_bytes, int bootconfig)
{
    const unsigned char *value;
    lk_u32 size;
    if (lk_fdt_chosen_property(&chain_tree, "bootargs", &value, &size) || !size)
        return -1;
    lk_u32 length = 0, i = 0;
    while (i < size && value[i]) {
        while (i < size && value[i] == ' ') i++;
        lk_u32 start = i;
        while (i < size && value[i] && value[i] != ' ') i++;
        lk_u32 span = i - start;
        if (!span) break;
        const char *token = (const char *)value + start;
        if (token_starts(token, span, "hwid.")) continue;
        if (token_starts(token, span, "aee_aed.")) continue;
        if (token_starts(token, span, "mifs.")) continue;
        if (token_starts(token, span, "panel-")) continue;
        if (token_starts(token, span, "debug_ext.initrd_size=")) continue;
        if (token_equals(token, span, "bootconfig")) continue;
        if (append_token(&length, token, span)) return -1;
    }
    /* Each option is spelled out: a table of pointers would need an absolute
     * relocation, which the position-independent LK image cannot apply. */
    if ((!bootargs_has(length, "androidboot.hardware=mt6985") &&
         append_literal(&length, "androidboot.hardware=mt6985")) ||
        (!bootargs_has(length, "androidboot.slot_suffix=_b") &&
         append_literal(&length, "androidboot.slot_suffix=_b")) ||
        (!bootargs_has(length, "androidboot.verifiedbootstate=orange") &&
         append_literal(&length, "androidboot.verifiedbootstate=orange")) ||
        (!bootargs_has(length, "androidboot.veritymode=enforcing") &&
         append_literal(&length, "androidboot.veritymode=enforcing")) ||
        (!bootargs_has(length, "androidboot.vbmeta.device_state=unlocked") &&
         append_literal(&length, "androidboot.vbmeta.device_state=unlocked")) ||
        (!bootargs_has(length, "androidboot.selinux=permissive") &&
         append_literal(&length, "androidboot.selinux=permissive")) ||
        (!bootargs_has(length, "androidboot.boot_devices=") &&
         append_literal(&length, "androidboot.boot_devices=bootdevice,"
                                 "soc/112b0000.ufshci,112b0000.ufshci")))
        return -1;
    if (append_decimal(&length, "debug_ext.initrd_size=",
                       (initrd_bytes + 1023) / 1024))
        return -1;
    if (bootconfig && append_literal(&length, "bootconfig")) return -1;
    if (length + 1 > size) {
        lk_puts("YukinoXNU: Android bootargs do not fit\n");
        return -1;
    }
    unsigned char *target = (unsigned char *)value;
    for (lk_u32 j = 0; j < size; j++)
        target[j] = j < length ? (unsigned char)rebuilt_bootargs[j] : 0;
    return 0;
}

int lk_platform_android_present(void)
{
    /* Never touch flash while drawing the menu: powering up the inherited
     * controller here can wedge the boot. The payload is validated when the
     * entry is selected, and every failure lands on screen. */
    lk_puts("YukinoXNU: android payload=deferred to boot\n");
    return 1;
}

static void android_put_ms(lk_u64 ticks, lk_u32 frequency)
{
    if (!frequency) {
        lk_puts("?");
        return;
    }
    lk_putdec(lk_cpu_ticks_to_us(ticks, frequency) / 1000U);
}

_Noreturn void lk_platform_android_boot(void *fdt, int recovery)
{
    lk_u32 frequency = lk_cpu_counter_frequency();
    lk_u64 t_begin = lk_cpu_ticks();
    lk_debug_event("android.chain", 1);
    report_previous_kernel_log();
    android_diagnose();
    lk_u64 stream_bytes, text_offset, declared;
    const unsigned char *stream =
        payload_stream(&stream_bytes, &text_offset, &declared);
    if (!stream)
        android_refused("YukinoXNU: Android payload missing from initrd\n");
    lk_u64 t_payload = lk_cpu_ticks();

    const struct lk_fdt *live = fdt;
    if (!live || !live->data ||
        lk_fdt_open(live->data, LK_FDT_MAX_SIZE, &chain_tree))
        android_refused("YukinoXNU: Android boot refused; live FDT unusable\n");
    lk_u64 initrd_start = 0, initrd_end = 0;
    if (android_initrd_bounds(&initrd_start, &initrd_end))
        android_refused("YukinoXNU: Android boot refused; no usable initrd\n");
    lk_u64 t_initrd = lk_cpu_ticks();
    if (!recovery &&
        write_android_bootargs(initrd_end - initrd_start,
                               android_bootconfig_tail))
        lk_puts("YukinoXNU: Android bootargs left unchanged\n");
    report_android_bootargs();

    /* Keep the real ramdisks in front of the payload, drop the payload tail
     * from the initrd the kernel will unpack. A payload at the very start
     * (probe image with no ramdisks) is left untouched. */
    lk_u64 payload_begin = (lk_u64)(lk_uptr)stream - ANDROID_PAYLOAD_HEADER;
    if (payload_begin > initrd_start && payload_begin < initrd_end) {
        if (write_chosen_u64(&chain_tree, "linux,initrd-end", payload_begin))
            android_refused(
                "YukinoXNU: Android boot refused; initrd end unwritable\n");
        initrd_end = payload_begin;
    }

    /* entry is inside the final destination (0x40000000 + text_offset);
     * the decode footprint is the staging window above the FDT. The stub
     * copy to the destination overwrites LK by design, so the overlap
     * check only guards the decode target against LK/FDT/initrd. */
    lk_u64 entry = ANDROID_CHAIN_DST + text_offset;
    lk_u64 footprint = ANDROID_IMAGE_TARGET + declared;
    lk_u64 fdt_begin = (lk_u64)(lk_uptr)chain_tree.data;
    lk_u64 fdt_end = fdt_begin + chain_tree.total_size;
    lk_u64 lk_begin = (lk_u64)(lk_uptr)__image_start;
    lk_u64 lk_end = (lk_u64)(lk_uptr)__image_end;
    if ((ANDROID_IMAGE_TARGET < lk_end && lk_begin < footprint) ||
        (ANDROID_IMAGE_TARGET < fdt_end && fdt_begin < footprint) ||
        (ANDROID_IMAGE_TARGET < initrd_end && initrd_start < footprint))
        android_refused(
            "YukinoXNU: Android boot refused; footprint overlaps FDT or LK\n");

    lk_puts("YukinoXNU: Android initrd=");
    lk_puthex(initrd_start);
    lk_puts("-");
    lk_puthex(initrd_end);
    lk_puts(" FDT=");
    lk_puthex(fdt_begin);
    lk_puts("\n");
    lk_puts("YukinoXNU: Android payload bytes=");
    lk_putdec(stream_bytes);
    lk_puts(" declared=");
    lk_putdec(declared);
    lk_puts(" entry=");
    lk_puthex(entry);
    lk_puts(" recovery=");
    lk_putdec((unsigned)recovery);
    lk_puts("\n");
    lk_puts("YukinoXNU: Android t payload=");
    android_put_ms(t_payload - t_begin, frequency);
    lk_puts("ms initrd=");
    android_put_ms(t_initrd - t_payload, frequency);
    lk_puts("ms\n");

    if (recovery && rewrite_recovery_bootargs(&chain_tree))
        android_refused(
            "YukinoXNU: Android boot refused; recovery bootargs unwritable\n");

    /* Inflate with a private identity map and the D-cache on: with every
     * access Device-nGnRnE the same stream takes minutes. The BSS tail is
     * zeroed inside the same window, then the Image is cleaned to the point
     * of coherency and the MMU is dropped again before anything else runs. */
    lk_puts("YukinoXNU: Android decoding\n");
    lk_u64 produced = 0;
    lk_u64 t_decode = lk_cpu_ticks();
    android_mmu_enable();
    int decode_error = lk_gzip_inflate(
        stream, stream_bytes, (unsigned char *)(lk_uptr)ANDROID_IMAGE_TARGET,
        declared, &produced);
    if (!decode_error && produced >= 0x100000) {
        lk_u64 tail = declared - produced;
        if (tail && tail < 0x1000000ULL)
            memset((void *)(lk_uptr)(ANDROID_IMAGE_TARGET + produced), 0,
                   (unsigned)tail);
    }
    android_mmu_disable();
    lk_u64 t_decoded = lk_cpu_ticks();

    if (decode_error || produced < 0x100000 ||
        !image_header_fields((const unsigned char *)(lk_uptr)ANDROID_IMAGE_TARGET,
                             &text_offset, &declared) ||
        text_offset != entry - ANDROID_CHAIN_DST)
        android_refused("YukinoXNU: Android decode failed or Image invalid\n");

    lk_puts("YukinoXNU: Android t decode=");
    android_put_ms(t_decoded - t_decode, frequency);
    lk_puts("ms\n");

    lk_debug_event("android.chain", 2);
    lk_puts("YukinoXNU: Android decoded bytes=");
    lk_putdec(produced);
    lk_puts("\n");
    lk_puts("YukinoXNU: entering Android\n");
    {
        const unsigned char *code =
            (const unsigned char *)(lk_uptr)ANDROID_IMAGE_TARGET;
        lk_puts("YukinoXNU: Android entry code=");
        lk_puthex(read_le32(code));
        lk_puts(" ");
        lk_puthex(read_le32(code + 4));
        lk_puts(" magic=");
        lk_puthex(read_le32(code + 56));
        lk_puts("\n");
    }
    /* The stock LK re-stops the watchdog and kicks it before handing over
     * (0x29bc -> wdt helpers). Stop it again here (something may have
     * re-armed it) and leave a fresh kick so a stray timer cannot reset the
     * SoC before the kernel's mtk-wdt driver takes over. */
    {
        /* The stock LK addresses this MMIO bank with immediates (0x4704c:
         * 0x1c007024). The FDT lookup above never matched on the live tree,
         * so use the fixed address directly: MT6985 RGU at 0x1c007000. */
        struct lk_memory_range wdt = {0x1c007000ULL, 0x100ULL};
        volatile lk_u32 *mode = (volatile lk_u32 *)(lk_uptr)wdt.base;
        volatile lk_u32 *restart = (volatile lk_u32 *)(lk_uptr)(wdt.base + 8);
        /* WDT_STATUS (+0x24) low bits record the previous reset's origin
         * (the stock LK reads them at 0x4704c). Nobody clears them in this
         * path, so this is the last crash's reason. */
        volatile lk_u32 *reason = (volatile lk_u32 *)(lk_uptr)(wdt.base + 0x24);
        lk_u32 before = 0, after = 0;
        mt6985_watchdog_stop(mode, wdt.size, &before, &after);
        lk_puts("YukinoXNU: Android wdt mode=");
        lk_puthex(before);
        lk_puts(" last_status=");
        lk_puthex(*reason);
        *restart = 0x1971U;
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        lk_puts(" kicked\n");
    }
    lk_puts(" entering=0x");
    lk_puthex(entry);
    lk_puts("\n");
    /* Copy the self-contained stub far above the copy window, then hand
     * over: the stub moves the Image down to 0x40000000 (overwriting LK,
     * which is fine because nothing returns) and enters the kernel. */
    {
        lk_u64 stub_bytes = (lk_u64)(lk_uptr)lk_android_chain_stub_end -
                            (lk_u64)(lk_uptr)lk_android_chain_stub;
        for (lk_u64 i = 0; i < stub_bytes; ++i)
            ((unsigned char *)(lk_uptr)ANDROID_CHAIN_STUB)[i] =
                lk_android_chain_stub[i];
        __asm__ volatile("dsb sy" ::: "memory");
    }
    lk_puts("YukinoXNU: Android chain stub armed, copying image\n");
    lk_android_chain_entry((void *)(lk_uptr)fdt_begin,
                           (void *)(lk_uptr)ANDROID_IMAGE_TARGET,
                           declared, (void *)(lk_uptr)entry,
                           (void *)(lk_uptr)ANDROID_CHAIN_STUB);
    for (;;) ;
}
