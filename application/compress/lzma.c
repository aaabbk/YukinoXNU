#include <lk/lzma.h>

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | (lk_u32)p[1] << 8 | (lk_u32)p[2] << 16 |
           (lk_u32)p[3] << 24;
}

/* LZMA1 "alone" (.lzma) decoder: 13-byte header, then a range-coded stream
 * with literal/match/rep symbols. Adapted from the reference implementation
 * that shipped inside the corot chainloader (devices/mediatek/xiaomi-corot/
 * android/android.c), where it was kept unused because the range coder is far
 * too slow with the MMU and D-cache off. Every caller here runs it inside the
 * cached decode window (application/compress/window.c), which is the
 * environment this codec was designed for.
 *
 * Bounds are part of the contract: the stream is never read past in_len, the
 * output is never written past out_cap, and both conditions are reported as
 * errors instead of being clamped silently. */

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
int lk_lzma_alone_decode(const unsigned char *stream, lk_u64 stream_len,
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
    /* A stream that asks for more bytes than the destination holds is a
     * malformed or mis-sized payload, not a short read: reporting success
     * here would hand the caller a silently truncated Image. */
    if (s->in_overrun || s->out_full) return -1;
    *produced = s->out_len;
    return 0;
}

