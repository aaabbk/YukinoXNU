#pragma once

#include <lk/types.h>

/* LZ4 legacy frame (magic 0x184C2102): the container MTK's bootloader uses
 * for boot.img kernel payloads. A frame is the 4-byte magic followed by
 * independent blocks, each `LE32 compressed_size` plus that many compressed
 * bytes. There is no checksum and no declared output size, so every literal
 * run, match and offset is validated against the caller's capacity.
 *
 * Returns 0 and the produced byte count, -1 for a truncated or inconsistent
 * stream, -2 when the frame magic is absent. No allocation, no DMA, and no
 * access outside [src, src + src_len) or [dst, dst + dst_cap). */
int lk_lz4_legacy_decode(const void *src, lk_u64 src_len,
                         void *dst, lk_u64 dst_cap, lk_u64 *out_len);
