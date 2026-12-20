#pragma once
#include <lk/types.h>
#include <lk/memory_map.h>

#define LK_XNU_PAYLOAD_HEADER 96U
#define LK_XNU_MAX_RAMDISK (128ULL * 1024 * 1024)
#define LK_XNU_MAX_TRUSTCACHE (1ULL * 1024 * 1024)
struct lk_xnu_payload {
    const void *kernel, *ramdisk, *trustcache;
    lk_u64 kernel_size, ramdisk_size, trustcache_size;
    const char *command_line;
};
/* Immutable RAM only. Accept raw Mach-O or YUKXNU01 v1 (kernel, optional
 * ramdisk, NUL-terminated command line, optional trust cache bundle). No
 * physical pointers from payload. */
int lk_xnu_payload_open(const void *data, lk_u64 size, struct lk_xnu_payload *payload);
/* Exact linker-owned section, already covered by the loader Image reservation.
 * Empty when no XNU_BUNDLE was selected; never scan Android ramdisk contents. */
struct lk_memory_range lk_xnu_embedded_payload(void);
/* The collection rides in the tail of the loader's own boot slot: it is
 * inflated from DRAM, never read back through storage. Empties when the
 * trailer is absent, when the inflate refuses, or when the claimed RAM is
 * unavailable; the caller then falls back to the embedded payload and then to
 * the initrd. Never scans for magic bytes. */
struct lk_memory_range lk_xnu_collection_payload(struct lk_memory_map *map);
/* Why the collection ended the way it did (0 = handed over, 1 = no hook,
 * 10..12 = the failing step; see collection.c). Published in the boot
 * arguments so the kernel log names it. */
extern int lk_xnu_collection_status __attribute__((visibility("hidden")));
/* Which source the loader actually used, published the same way. */
/* LK_XNU_SOURCE_* below: which source the loader used, as an id so no string
 * literal address is stored in .data. */
#define LK_XNU_SOURCE_UNKNOWN 0
#define LK_XNU_SOURCE_COLLECTION 1
#define LK_XNU_SOURCE_EMBEDDED 2
#define LK_XNU_SOURCE_INITRD 3
extern int lk_xnu_payload_source __attribute__((visibility("hidden")));
