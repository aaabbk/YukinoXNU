#pragma once

#include <lk/memory_map.h>
#include <lk/fdt.h>
#include <lk/simplefb.h>

/* Device-defined planning policy. No physical memory is allocated or written.
 * On error usable_count is zero; other map fields must not be consumed.
 */
int lk_device_memory_discover(const struct lk_fdt *tree,
                              const struct lk_memory_range *extra, lk_u32 extra_count,
                              struct lk_memory_map *map);
/* A verified description of existing scanout; does not initialize display HW. */
int lk_device_framebuffer(const struct lk_fdt *tree, struct lk_framebuffer *framebuffer);
#ifdef LK_DIAGNOSTIC_RAMOOPS
/* Firmware-specific, opt-in console zone. No reads/writes to physical RAM. */
int lk_device_persistent_console(const struct lk_fdt *tree, struct lk_memory_range *range);
int lk_device_persistent_console_alt(const struct lk_fdt *tree,
                                     const struct lk_memory_range *first,
                                     struct lk_memory_range *range);
#endif
#ifdef LK_DIAGNOSTIC_DISPLAY
/* Device policy for adopting an initialized vendor scanout, after RAM planning.
 * Discovery reads controller state; present performs a bounded frame submission.
 */
int lk_device_framebuffer_handoff(const struct lk_fdt *tree, struct lk_framebuffer *framebuffer);
int lk_device_framebuffer_present(void);
#endif
