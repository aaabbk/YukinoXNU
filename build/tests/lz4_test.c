/* Host regression for the LZ4 legacy frame decoder.
 *
 * The device side accepts bytes from a boot partition, so the cases that
 * matter are the hostile ones: a truncated stream, a back-reference before
 * the start of the block, a literal run longer than the destination, a match
 * that would overrun the destination, and a block header that claims more
 * bytes than the frame holds. Each must be refused rather than clamped. */
#include <lk/lz4.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int condition, const char *name)
{
    if (!condition) {
        printf("FAIL %s\n", name);
        ++failures;
    }
}

static void put32(unsigned char *p, lk_u32 value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

/* One frame: magic, [LE32 block size][block]. */
static lk_u64 frame(unsigned char *out, const unsigned char *block, lk_u32 size)
{
    put32(out, 0x184C2102U);
    put32(out + 4, size);
    memcpy(out + 8, block, size);
    return 8 + size;
}

int main(void)
{
    unsigned char block[64], out[256];
    lk_u64 produced = 0;

    /* Literal-only block: token 0x50 = 5 literals, 0 more. */
    block[0] = 0x50;
    memcpy(block + 1, "hello", 5);
    lk_u64 used = frame(out, block, 6);
    check(lk_lz4_legacy_decode(out, used, out + 128, 32, &produced) == 0, "literal frame decodes");
    check(produced == 5 && !memcmp(out + 128, "hello", 5), "literal bytes match");

    /* Match after literals: token nibble 0 means match length 4 (the LZ4
     * minimum), so 4 literals plus a 4-byte match reproduces "abcdabcd". */
    block[0] = 0x40;
    memcpy(block + 1, "abcd", 4);
    block[5] = 0x04;
    block[6] = 0x00;
    used = frame(out, block, 7);
    check(lk_lz4_legacy_decode(out, used, out + 128, 32, &produced) == 0, "match frame decodes");
    check(produced == 8 && !memcmp(out + 128, "abcdabcd", 8), "overlapping match repeats");

    /* Overlapping match shorter than a word: nibble 0 again, so one literal
     * plus four matched bytes repeats the single byte. */
    block[0] = 0x10;
    block[1] = 'x';
    block[2] = 0x01;
    block[3] = 0x00;
    used = frame(out, block, 4);
    check(lk_lz4_legacy_decode(out, used, out + 128, 32, &produced) == 0, "offset-1 match decodes");
    check(produced == 5 && !memcmp(out + 128, "xxxxx", 5), "offset-1 match fills");

    /* A back-reference before the block start is corrupt, not a wrap. */
    block[0] = 0x10;
    block[1] = 'a';
    block[2] = 0x02;
    block[3] = 0x00;
    used = frame(out, block, 4);
    check(lk_lz4_legacy_decode(out, used, out + 128, 32, &produced) == -1, "forward offset refused");

    /* Offset zero would loop on itself. */
    block[2] = 0x00;
    used = frame(out, block, 4);
    check(lk_lz4_legacy_decode(out, used, out + 128, 32, &produced) == -1, "zero offset refused");

    /* A match that would overrun the caller's capacity. */
    block[0] = 0x4f;
    memcpy(block + 1, "abcd", 4);
    block[5] = 0x04;
    block[6] = 0x00;
    block[7] = 0xff;
    block[8] = 0x00;
    used = frame(out, block, 9);
    check(lk_lz4_legacy_decode(out, used, out + 128, 8, &produced) == -1, "match overrun refused");

    /* Literal run longer than the destination. */
    block[0] = 0x50;
    memcpy(block + 1, "hello", 5);
    used = frame(out, block, 6);
    check(lk_lz4_legacy_decode(out, used, out + 128, 4, &produced) == -1, "literal overrun refused");

    /* Block size larger than the bytes that follow it. */
    put32(out, 0x184C2102U);
    put32(out + 4, 64);
    out[8] = 0x50;
    memcpy(out + 9, "hello", 5);
    check(lk_lz4_legacy_decode(out, 14, out + 128, 32, &produced) == -1, "truncated block refused");

    /* Truncated literal run inside an otherwise plausible block. */
    block[0] = 0xf0; /* 15 literals + extension byte, none present */
    used = frame(out, block, 1);
    check(lk_lz4_legacy_decode(out, used, out + 128, 64, &produced) == -1, "truncated literals refused");

    /* Wrong magic is reported separately so the caller can name the format. */
    memset(out, 0, 16);
    check(lk_lz4_legacy_decode(out, 16, out + 128, 32, &produced) == -2, "magic mismatch reported");

    /* A frame that ends right after the magic decodes to nothing. */
    put32(out, 0x184C2102U);
    check(lk_lz4_legacy_decode(out, 4, out + 128, 32, &produced) == 0 && produced == 0,
          "empty frame accepted");

    printf(failures ? "lz4_test: %d failure(s)\n" : "lz4_test: ok\n", failures);
    return failures ? 1 : 0;
}
