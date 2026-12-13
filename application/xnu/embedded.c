#include <lk/xnu_embedded.h>
#include <lk/memory_map.h>
#include <lk/decode_window.h>
#include <lk/lzma.h>
#include <lk/platform.h>
#include <lk/log.h>

/* The trailer starts at the end of the linked image; the bootloader
 * decompresses the whole kernel slot contiguously, so those bytes are right
 * behind __image_end at runtime. Reaching a few bytes past the image is safe:
 * it is plain DRAM the memory plan has not claimed yet. */
extern char __image_end[] __attribute__((visibility("hidden")));

#define COLLECTION_MAGIC "YKCOL001"
#define COLLECTION_HEADER 32U
/* The inflate destination has to sit inside the physmap the kernel receives,
 * and the loader's own low image is below gPhysBase. 0x60000000 is where the
 * removed storage reader used to claim its window, so the same RAM range is
 * known good (v85 read all 80 MB into it and reached BSD). */
#define COLLECTION_WINDOW_MIN 0x60000000ULL
#define COLLECTION_WINDOW_MAX 0xc0000000ULL

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | (lk_u32)p[1] << 8 | (lk_u32)p[2] << 16 | (lk_u32)p[3] << 24;
}

static lk_u64 read_le64(const unsigned char *p)
{
    return (lk_u64)read_le32(p) | (lk_u64)read_le32(p + 4) << 32;
}

int lk_embedded_collection_find(struct lk_embedded_collection *out)
{
    static const char magic[8] = {'Y', 'K', 'C', 'O', 'L', '0', '0', '1'};
    if (!out) return -1;
    const unsigned char *at = (const unsigned char *)(lk_uptr)__image_end;
    for (unsigned i = 0; i < 8; ++i) {
        if (at[i] != (unsigned char)magic[i]) return -1;
    }
    const lk_u32 format = read_le32(at + 8);
    const lk_u64 compressed = read_le64(at + 16);
    const lk_u64 raw = read_le64(at + 24);
    if (format != 1 || !compressed || !raw || raw > 512ULL * 1024 * 1024 ||
        compressed > 256ULL * 1024 * 1024)
        return -1;
    out->stream = at + COLLECTION_HEADER;
    out->compressed = compressed;
    out->raw = raw;
    return 0;
}

/* Inflate the embedded collection into usable RAM above the loader's own
 * image. The LZMA decoder must run inside the decode window (MMU + caches on):
 * with caches off a range coder costs dozens of DRAM round trips per byte. */
int lk_embedded_collection_inflate(const struct lk_embedded_collection *payload,
                                   struct lk_memory_map *map,
                                   struct lk_memory_range *out)
{
    if (!payload || !map || !out) return -1;
    lk_u64 base = 0;
    const lk_u64 claim = (payload->raw + 0xffff) & ~0xffffULL;
    if (lk_memory_find(map, claim, 0x10000, COLLECTION_WINDOW_MIN,
                       COLLECTION_WINDOW_MAX, &base))
        return -2;
    if (lk_memory_claim(map, (struct lk_memory_range){base, claim})) return -3;
    /* Map two disjoint ranges: the loader image plus the compressed trailer
     * (the decoder reads the stream through the same window) and the output
     * buffer. The reserved/secure blocks between them stay unmapped. */
    const lk_u64 trailer_end = (lk_u64)(lk_uptr)__image_end + COLLECTION_HEADER +
                               payload->compressed;
    const unsigned low_blocks = (unsigned)((trailer_end - LK_DECODE_WINDOW_BASE + 0x1fffff) >> 21);
    unsigned high_blocks = (unsigned)((payload->raw + 0x1fffff) >> 21);
    /* The decode tables cover a whole 1 GiB region (512 x 2 MiB); the output
     * buffer at 0x60000000 is index 256, well past the single-range limit. */
    if (!low_blocks || low_blocks > LK_DECODE_WINDOW_MAX_BLOCKS ||
        !high_blocks || high_blocks > 512U ||
        base < LK_DECODE_WINDOW_BASE ||
        ((base - LK_DECODE_WINDOW_BASE) >> 21) + high_blocks > 512U)
        return -4;
    lk_platform_watchdog_pet();
    lk_decode_window_on_two(low_blocks, base, high_blocks);
    lk_u64 produced = 0;
    const int error = lk_lzma_alone_decode(payload->stream, payload->compressed,
                                           (unsigned char *)(lk_uptr)base,
                                           payload->raw, &produced);
    lk_decode_window_off();
    lk_platform_watchdog_pet();
    if (error || produced != payload->raw) return -5;
    out->base = base;
    out->size = payload->raw;
    return 0;
}
