/* LZ4 legacy frame decoder for the Android boot image kernel slot.
 *
 * The stock MT6989 bootloader hands its kernel through an LZ4 legacy frame:
 * 0x184C2102, then repeated [LE32 compressed_size][block bytes]. Each block is
 * an independent LZ4 block, so a match may only reference bytes this block has
 * already written. Nothing in the frame states the output size, which is why
 * every write is bounded by the caller's capacity and every back-reference by
 * the bytes produced so far.
 *
 * Byte stores are deliberate: this decoder also runs with the MMU off, where
 * an unaligned wide store would fault. */

#include <lk/lz4.h>

#define LZ4_LEGACY_MAGIC 0x184C2102U
#define LZ4_BLOCK_MAX (8U * 1024U * 1024U)

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | (lk_u32)p[1] << 8 |
           (lk_u32)p[2] << 16 | (lk_u32)p[3] << 24;
}

/* One LZ4 block (the bare algorithm, no frame). `cap` is this block's output
 * budget, already clamped by the caller. */
static int decode_block(const unsigned char *in, lk_u64 in_len,
                        unsigned char *out, lk_u64 cap, lk_u64 *written)
{
    lk_u64 ip = 0, op = 0;
    while (ip < in_len) {
        unsigned token = in[ip++];
        lk_u64 literals = token >> 4;
        if (literals == 15) {
            unsigned byte;
            do {
                if (ip >= in_len) return -1;
                byte = in[ip++];
                if (literals > ~(lk_u64)0 - byte) return -1;
                literals += byte;
            } while (byte == 255);
        }
        if (literals > in_len - ip || literals > cap - op) return -1;
        for (lk_u64 i = 0; i < literals; ++i) out[op + i] = in[ip + i];
        ip += literals;
        op += literals;
        /* The last sequence of a block carries literals only. */
        if (ip == in_len) break;
        if (in_len - ip < 2) return -1;
        lk_u64 offset = (lk_u64)in[ip] | (lk_u64)in[ip + 1] << 8;
        ip += 2;
        if (!offset || offset > op) return -1;
        lk_u64 match = token & 15;
        if (match == 15) {
            unsigned byte;
            do {
                if (ip >= in_len) return -1;
                byte = in[ip++];
                if (match > ~(lk_u64)0 - byte) return -1;
                match += byte;
            } while (byte == 255);
        }
        match += 4;
        if (match > cap - op) return -1;
        /* Byte loop on purpose: offset may be smaller than 8, so the match
         * overlaps its own output and must be copied front to back. */
        for (lk_u64 i = 0; i < match; ++i) out[op + i] = out[op - offset + i];
        op += match;
    }
    *written = op;
    return 0;
}

int lk_lz4_legacy_decode(const void *src, lk_u64 src_len,
                         void *dst, lk_u64 dst_cap, lk_u64 *out_len)
{
    if (!src || !dst || !out_len || src_len < 4) return -1;
    const unsigned char *in = src;
    unsigned char *out = dst;
    if (read_le32(in) != LZ4_LEGACY_MAGIC) return -2;
    lk_u64 ip = 4, produced = 0;
    while (ip < src_len) {
        if (src_len - ip < 4) return -1;
        lk_u32 block = read_le32(in + ip);
        ip += 4;
        if (!block) break;
        if ((lk_u64)block > src_len - ip) return -1;
        lk_u64 cap = dst_cap - produced;
        if (cap > LZ4_BLOCK_MAX) cap = LZ4_BLOCK_MAX;
        lk_u64 written = 0;
        if (decode_block(in + ip, block, out + produced, cap, &written)) return -1;
        produced += written;
        ip += block;
    }
    *out_len = produced;
    return 0;
}
