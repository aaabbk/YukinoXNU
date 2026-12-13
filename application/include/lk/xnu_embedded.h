#pragma once

#include <lk/types.h>

/* Collection carried inside the boot image.
 *
 * The stock bootloader loads the whole kernel slot (our raw Image) to
 * kernel_addr at its own speed, and nothing else in the boot path reads
 * storage. `build/augment-payload.py` appends, right after the linked image:
 *
 *   +0  "YKCOL001" (8)
 *   +8  u32 format (1 = LZMA1 alone)
 *   +12 u32 reserved
 *   +16 u64 compressed bytes
 *   +24 u64 raw bytes
 *   +32 the stream
 *
 * so the loader can inflate the prelink collection from memory instead of
 * reading 80 MB over UFS at 0.6 MB/s. This is the collection's only source: an
 * image without the trailer reports "absent" and there is no storage path
 * behind it (see collection.c). */
struct lk_embedded_collection {
    const unsigned char *stream;
    lk_u64 compressed;
    lk_u64 raw;
};

struct lk_memory_map;
struct lk_memory_range;

/* Validates the trailer at the end of the linked image. Returns 0 when present
 * and sane, -1 otherwise. Never touches storage. */
int lk_embedded_collection_find(struct lk_embedded_collection *out);

/* Inflate the embedded collection into a claimed RAM range inside the window
 * the kernel's physmap covers. Runs the decoder with the decode window on (two
 * disjoint ranges: loader image + trailer, output buffer). Returns 0 and the
 * claimed range on success; negative stage codes otherwise. */
int lk_embedded_collection_inflate(const struct lk_embedded_collection *payload,
                                   struct lk_memory_map *map,
                                   struct lk_memory_range *out);
