#pragma once
#include <lk/types.h>

/* Decode an LZMA1 "alone" stream (.lzma: 13-byte header, then the
 * range-coded payload) into `out`.
 *
 * Returns 0 and writes the produced byte count only when the whole stream was
 * consumed and the output fits; every malformed header, truncated stream or
 * output overflow returns -1 and leaves *produced untouched. The dictionary
 * size in the header is validated but not used to allocate: the output buffer
 * is the only dictionary this decoder keeps, which is why callers must pass
 * the full decoded size.
 *
 * Run it with the MMU and D-cache on (the decode window); with caches off a
 * range coder spends dozens of DRAM round trips per output byte.
 */
int lk_lzma_alone_decode(const unsigned char *stream, lk_u64 stream_len,
                         unsigned char *out, lk_u64 out_cap, lk_u64 *produced);