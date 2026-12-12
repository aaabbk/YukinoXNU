/* XNU kernel collection delivered through the boot partition's spare tail.
 *
 * A prelinked collection is tens of megabytes, far more than a boot image may
 * claim: the image front has to end before the stock vbmeta blob, and on a
 * 64 MiB partition the loader itself already occupies most of that. The
 * collection therefore travels past the front (build/pack-collection.py writes
 * a "YKKC" header followed by the gzip stream) where the bootloader never
 * hashes it, and this module reads it back in bounded chunks and hands the
 * stream to the ordinary inflate path.
 *
 * Nothing here is device specific beyond the read hook: a platform that has no
 * trailer keeps the weak default and the loader falls back to the initrd.
 */
#include <lk/xnu_payload.h>
#include <lk/memory_map.h>
#include <lk/endian.h>
#include <lk/memory.h>
#include <lk/log.h>

#define COLLECTION_MAGIC 0x434b4b59U /* "YKKC", little endian */
#define COLLECTION_VERSION 1U
#define COLLECTION_HEADER 16U
#define COLLECTION_MAX (64ULL * 1024 * 1024)
/* One DMA window per hook call: the UFS host's staging buffer is bounded by
 * LK_UFS_DMA_BYTES (about 1 MiB), so a larger request would bounce through it
 * anyway, only without bounds. */
#define COLLECTION_CHUNK (1024ULL * 1024)

/* 0 = the collection was handed over, 1 = no hook on this platform,
 * 2 = the trailer header could not be read, 3 = not a YKKC header,
 * 4 = implausible byte count, 5 = no RAM for the stream, 6 = claim refused,
 * 7 = a chunk read failed, 8 = the stream is not gzip. The value travels into
 * the boot arguments so the kernel log names the failing step. */
/* Hidden: a default-visibility global lands in .got through the cross-unit
 * reference, and the loader's linker script forbids GOT entries (it has no
 * dynamic relocator). */
__attribute__((visibility("hidden"))) int lk_xnu_collection_status = 1;
/* An integer, not a char*: a pointer initialised with a string literal is an
 * R_AARCH64_ABS64 relocation, and check-image.py forbids absolute pointers
 * (the loader runs from a fixed physical base with no relocator). */
__attribute__((visibility("hidden"))) int lk_xnu_payload_source;

__attribute__((weak)) int lk_platform_xnu_collection_read(lk_u64 offset, void *out, lk_u32 bytes)
{
    (void)offset; (void)out; (void)bytes;
    return -1;
}

struct lk_memory_range lk_xnu_collection_payload(struct lk_memory_map *map)
{
    if (!map) return (struct lk_memory_range){0};
    unsigned char head[COLLECTION_HEADER];
    lk_xnu_collection_status = 2;
    if (lk_platform_xnu_collection_read(0, head, sizeof head))
        return (struct lk_memory_range){0};
    lk_xnu_collection_status = 3;
    if (lk_read_le32(head) != COLLECTION_MAGIC ||
        lk_read_le32(head + 4) != COLLECTION_VERSION)
        return (struct lk_memory_range){0};
    lk_u64 bytes = lk_read_le64(head + 8);
    lk_xnu_collection_status = 4;
    if (bytes < 32 || bytes > COLLECTION_MAX)
        return (struct lk_memory_range){0};
    lk_u64 claim = (bytes + 0xffff) & ~0xffffULL;
    lk_u64 base = 0;
    /* Keep the stream out of the decode window (0x40000000..0x4c000000, which
     * the inflate pass maps with caches on) and clear of the live initrd that
     * sits just above it. A cached view of a DMA-written buffer is exactly the
     * aliasing this loader avoids everywhere else. */
    lk_xnu_collection_status = 5;
    if (lk_memory_find(map, claim, 0x10000, 0x60000000ULL, 0xc0000000ULL, &base))
        return (struct lk_memory_range){0};
    lk_xnu_collection_status = 6;
    if (lk_memory_claim(map, (struct lk_memory_range){base, claim})) {
        lk_puts("YukinoXNU: kernel collection memory refused\n");
        return (struct lk_memory_range){0};
    }
    unsigned char *stage = (unsigned char *)(lk_uptr)base;
    for (lk_u64 at = 0; at < bytes; ) {
        lk_u32 chunk = (lk_u32)((bytes - at) > COLLECTION_CHUNK
                                ? COLLECTION_CHUNK : (bytes - at));
        if (lk_platform_xnu_collection_read(COLLECTION_HEADER + at, stage + at, chunk)) {
            lk_xnu_collection_status = 7;
            lk_puts("YukinoXNU: kernel collection read failed at ");
            lk_putdec(at);
            lk_puts("\n");
            return (struct lk_memory_range){0};
        }
        at += chunk;
    }
    lk_xnu_collection_status = 8;
    if (stage[0] != 0x1f || stage[1] != 0x8b || stage[2] != 8) {
        lk_puts("YukinoXNU: kernel collection is not a gzip stream\n");
        return (struct lk_memory_range){0};
    }
    lk_xnu_collection_status = 0;
    lk_puts("YukinoXNU: kernel collection bytes=");
    lk_putdec(bytes);
    lk_puts("\n");
    return (struct lk_memory_range){base, bytes};
}
