#include <lk/entropy.h>

void lk_entropy_clear(unsigned char seed[LK_ENTROPY_SEED_SIZE])
{
    if (seed) for (lk_u32 i = 0; i < LK_ENTROPY_SEED_SIZE; ++i)
        ((volatile unsigned char *)seed)[i] = 0;
}

void lk_entropy_clear_bytes(void *buffer, __SIZE_TYPE__ size)
{
    if (buffer) for (__SIZE_TYPE__ i = 0; i < size; ++i)
        ((volatile unsigned char *)buffer)[i] = 0;
}

int lk_entropy_seed(unsigned char seed[LK_ENTROPY_SEED_SIZE])
{
    if (!seed) return -1;
    lk_entropy_clear(seed);
    unsigned char nonzero = 0;
    for (lk_u32 i = 0; i < LK_ENTROPY_SEED_SIZE / 8; ++i) {
        lk_u64 value = 0;
        int status = -1;
        for (lk_u32 retry = 0; retry < 128 && status == -1; ++retry)
            status = lk_entropy_word(&value);
        if (status) { lk_entropy_clear(seed); return -1; }
        for (lk_u32 j = 0; j < 8; ++j) {
            unsigned char byte = (unsigned char)(value >> (j * 8));
            seed[i * 8 + j] = byte; nonzero |= byte;
        }
    }
    if (!nonzero) { lk_entropy_clear(seed); return -1; }
    return 0;
}
