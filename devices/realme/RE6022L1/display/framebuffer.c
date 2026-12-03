#include <lk/device.h>
#include <lk/simplefb.h>
#include <lk/fdt.h>
#include <lk/endian.h>

/* Panel geometry of panel_ab946_p_3_a0020_dsi_cmd, 1264x2780, 120 Hz.
 * M1 only reuses the scanout the bootloader already programmed. */
#define MT6989_PANEL_WIDTH 1264U
#define MT6989_PANEL_HEIGHT 2780U

struct fb_scan {
    int in_reserved, target, matched, have_reg, found;
    struct lk_memory_range range;
};

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int string_is(const unsigned char *value, lk_u32 size, const char *wanted)
{
    lk_u32 i = 0;
    while (wanted[i] && i < size && value[i] == (unsigned char)wanted[i]) ++i;
    return !wanted[i] && i + 1 == size && value[i] == 0;
}

static int visit(const struct lk_fdt_event *event, void *context)
{
    struct fb_scan *scan = context;
    if (event->type == LK_FDT_NODE_BEGIN) {
        if (event->depth == 1) scan->in_reserved = equal(event->name, "reserved-memory");
        else if (event->depth == 2) scan->target = scan->in_reserved;
        return 0;
    }
    if (event->type == LK_FDT_PROPERTY) {
        if (event->depth != 2 || !scan->target) return 0;
        if (equal(event->name, "compatible")) {
            scan->matched = string_is(event->value, event->size, "mediatek,framebuffer");
        } else if (equal(event->name, "reg") && event->size == 16) {
            /* Root address-cells 2, size-cells 2 on this platform. */
            scan->range.base = ((lk_u64)lk_read_be32(event->value) << 32) |
                               lk_read_be32(event->value + 4);
            scan->range.size = ((lk_u64)lk_read_be32(event->value + 8) << 32) |
                               lk_read_be32(event->value + 12);
            scan->have_reg = scan->range.size != 0;
        }
        return 0;
    }
    if (event->depth == 2) {
        if (scan->target && scan->matched && scan->have_reg) scan->found = 1;
        scan->target = scan->matched = scan->have_reg = 0;
    } else if (event->depth == 1) {
        scan->in_reserved = 0;
    }
    return 0;
}

int lk_device_framebuffer_region(const struct lk_fdt *tree, struct lk_memory_range *range)
{
    if (!tree || !range) return -1;
    struct fb_scan scan = {0};
    if (lk_fdt_visit(tree, visit, &scan) || !scan.found) return -1;
    *range = scan.range;
    return 0;
}

int lk_device_framebuffer(const struct lk_fdt *tree, struct lk_framebuffer *framebuffer)
{
    if (!framebuffer) return -1;
    struct lk_framebuffer candidate;
    if (!lk_simplefb_from_fdt(tree, &candidate) &&
        !lk_simplefb_validate(&candidate)) {
        *framebuffer = candidate;
        return 0;
    }
    struct lk_memory_range region;
    if (lk_device_framebuffer_region(tree, &region)) return -1;
    *framebuffer = (struct lk_framebuffer){
        .base = region.base,
        .size = region.size,
        .width = MT6989_PANEL_WIDTH,
        .height = MT6989_PANEL_HEIGHT,
        .stride = MT6989_PANEL_WIDTH * 4U,
        .format = LK_PIXEL_XRGB8888,
    };
    return lk_simplefb_validate(framebuffer);
}

/* Bring-up beacon: paint a square directly into the inherited scanout. This
 * is the only channel that survives a loader that cannot print; x selects
 * which stage reached it. */
void lk_device_framebuffer_mark(const struct lk_fdt *tree, lk_u32 x0, lk_u32 y0, lk_u32 color)
{
    struct lk_memory_range region;
    if (lk_device_framebuffer_region(tree, &region)) return;
    if (region.size < (lk_u64)MT6989_PANEL_WIDTH * MT6989_PANEL_HEIGHT * 4U) return;
    volatile lk_u32 *pixels = (volatile lk_u32 *)(lk_uptr)region.base;
    for (lk_u32 y = 0; y < 96; ++y)
        for (lk_u32 x = 0; x < 96; ++x)
            pixels[(lk_u64)(y0 + y) * MT6989_PANEL_WIDTH + (x0 + x)] = color;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}
