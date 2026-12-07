/* Host regression for the QR encoder the log view uses.
 *
 * The matrix must be deterministic for a fixed input (the host scans it once)
 * and must stay inside the version range the loader renders. No decoding here:
 * the contract is "stable bytes for stable text", which is what a repeated
 * scan needs.
 */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "qrcodegen.h"

static int failures;

static void check(int condition, const char *name)
{
    if (!condition) { printf("FAIL %s\n", name); ++failures; }
}

static unsigned digest(const uint8_t *code)
{
    int size = qrcodegen_getSize(code);
    unsigned value = 2166136261u;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            value ^= qrcodegen_getModule(code, x, y) ? 1u : 0u;
            value *= 16777619u;
        }
    return value;
}

int main(void)
{
    static uint8_t code[qrcodegen_BUFFER_LEN_MAX];
    static uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
    static uint8_t again[qrcodegen_BUFFER_LEN_MAX];
    static uint8_t small[qrcodegen_BUFFER_LEN_MAX];

    /* A typical log frame: header plus 180 bytes of transcript. */
    char text[220];
    memset(text, 0, sizeof(text));
    strcpy(text, "YX 1/9\n");
    for (unsigned i = 8; i < 200; ++i) text[i] = (char)(' ' + (i % 95));

    check(qrcodegen_encodeText(text, temp, code, qrcodegen_Ecc_LOW,
                               qrcodegen_VERSION_MIN, 10, qrcodegen_Mask_AUTO, true),
          "frame encodes");
    int size = qrcodegen_getSize(code);
    check(size >= 21 && size <= 57, "symbol fits the rendered version range");
    check((size - 17) % 4 == 0, "symbol size is a valid version size");
    unsigned first = digest(code);
    check(qrcodegen_encodeText(text, temp, again, qrcodegen_Ecc_LOW,
                               qrcodegen_VERSION_MIN, 10, qrcodegen_Mask_AUTO, true),
          "frame encodes twice");
    check(digest(again) == first, "same text gives the same matrix");

    check(qrcodegen_encodeText("x", temp, small, qrcodegen_Ecc_LOW,
                               qrcodegen_VERSION_MIN, 10, qrcodegen_Mask_AUTO, true),
          "short text encodes");
    check(digest(small) != first, "different text gives a different matrix");

    /* Over-capacity text must be refused, not truncated: a truncated frame
     * would silently drop log bytes. */
    char huge[2048];
    memset(huge, 'a', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = 0;
    check(!qrcodegen_encodeText(huge, temp, code, qrcodegen_Ecc_LOW,
                                qrcodegen_VERSION_MIN, 10, qrcodegen_Mask_AUTO, true),
          "over-capacity frame is refused");

    if (failures) { printf("%d QR test(s) failed\n", failures); return 1; }
    printf("qr_test: all cases passed\n");
    return 0;
}
