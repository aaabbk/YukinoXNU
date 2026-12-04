#include <lk/device.h>
#include <lk/simplefb.h>
#include <lk/fdt.h>
#include <lk/endian.h>
#ifdef LK_DIAGNOSTIC_DISPLAY
#include <platform/display.h>
#include <lk/log.h>
#include <lk/platform.h>
#endif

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
#ifdef LK_DIAGNOSTIC_DISPLAY
    /* Force the native OVL capture below. The stale simple-framebuffer node
     * points into the WiFi reservation on this firmware and is not scanout. */
    (void)tree;
    return -2;
#else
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
#endif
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

#ifdef LK_DIAGNOSTIC_DISPLAY
static struct mt6985_display_scanout scanout;


/* Two 32-bit values in one sticky slot, for diagnosing a refused capture
 * without another invent-a-hypothesis round trip. */
static void note_pair(lk_u32 slot, const char *name, lk_u32 first, lk_u32 second)
{
    char text[48];
    const char digits[] = "0123456789abcdef";
    lk_u32 n = 0;
    while (name[n] && n < 12) { text[n] = name[n]; ++n; }
    text[n++] = '=';
    for (lk_u32 i = 0; i < 8; ++i) text[n++] = digits[(first >> (28 - 4 * i)) & 15];
    text[n++] = ',';
    for (lk_u32 i = 0; i < 8; ++i) text[n++] = digits[(second >> (28 - 4 * i)) & 15];
    text[n] = 0;
    lk_platform_note(slot, text);
}

static void note_code(lk_u32 slot, const char *name, lk_u32 value)
{
    char text[48];
    const char digits[] = "0123456789abcdef";
    lk_u32 n = 0;
    while (name[n] && n < 12) { text[n] = name[n]; ++n; }
    text[n++] = '=';
    text[n++] = digits[(value >> 4) & 15];
    text[n++] = digits[value & 15];
    text[n] = 0;
    lk_platform_note(slot, text);
}

int lk_device_framebuffer_handoff(const struct lk_fdt *tree,
                                  struct lk_framebuffer *framebuffer)
{
    scanout.valid = 0;
    if (!tree || !framebuffer) return -3;
    /* Two competing descriptions of the boot scanout exist on this firmware:
     * the DT node (which on RMX5060 points at the WiFi DMA window, not the
     * panel) and the 40 MiB mblock-15-framebuffer the running kernel maps at
     * 0xfd72f000. Neither is trusted blindly: try the verified window first,
     * then the DT node, and keep whichever one the captured layer fits. */
    static const struct lk_memory_range verified = {0xfd72f000UL, 0x28d0000UL};
    struct lk_memory_range reservation = verified;
    struct lk_memory_range dt_region = {0, 0};
    int have_dt = !lk_device_framebuffer_region(tree, &dt_region);
    struct mt6985_display_resources resources;
    int status = mt6985_display_resources(tree, &resources);
    if (status) {
        lk_puts("YukinoXNU: display FDT resources refused\n");
        return status;
    }
    struct mt6985_display_view view = {
        .ovl = (volatile lk_u32 *)(lk_uptr)resources.ovl.base,
        .dsi = (volatile lk_u32 *)(lk_uptr)resources.dsi.base,
        .mutex = (volatile lk_u32 *)(lk_uptr)resources.mutex.base,
        .ovl_mutex = (volatile lk_u32 *)(lk_uptr)resources.ovl_mutex.base,
        .side_mutex = (volatile lk_u32 *)(lk_uptr)resources.side_mutex.base,
        .side_ovl_mutex = (volatile lk_u32 *)(lk_uptr)resources.side_ovl_mutex.base,
        .side_ovl = resources.side_ovl.base ?
                    (volatile lk_u32 *)(lk_uptr)resources.side_ovl.base : 0,
    };
    status = mt6985_display_capture(&view, &reservation, &scanout);
    if (status && have_dt && !(dt_region.base == verified.base &&
                               dt_region.size == verified.size)) {
        status = mt6985_display_capture(&view, &dt_region, &scanout);
        if (!status) reservation = dt_region;
    }
    if (status) {
        /* Slots 8..15 are past every stage breadcrumb, so the refusal现场
         * survives the menu rendering that follows. */
        note_code(8, "refus", (lk_u32)scanout.refusal);
        note_pair(9, "ovl0c2c", scanout.raw[0], scanout.raw[1]);
        note_pair(10, "resv", (lk_u32)reservation.base, (lk_u32)reservation.size);
        note_pair(11, "dtresv", (lk_u32)dt_region.base, (lk_u32)dt_region.size);
        note_pair(12, "ovlcon", scanout.raw[5], scanout.raw[6]);
        note_pair(13, "ovlpitch", scanout.raw[9], scanout.raw[10]);
        note_pair(14, "ovladdr", scanout.raw[11], scanout.raw[12]);
        note_pair(15, "dsi18_104", scanout.raw[25], scanout.raw[26]);
        lk_puts("YukinoXNU: display refused: ");
        lk_puts(mt6985_display_refusal_name(scanout.refusal));
        lk_puts("\n");
#ifdef LK_DEBUG
        mt6985_display_debug_dump(&view);
#endif
        scanout.valid = 0;
        return status;
    }
    if (scanout.framebuffer.width != MT6989_PANEL_WIDTH ||
        scanout.framebuffer.height != MT6989_PANEL_HEIGHT) {
        lk_puts("YukinoXNU: display geometry differs from RMX5060 panel\n");
        scanout.valid = 0;
        return -3;
    }
    *framebuffer = scanout.framebuffer;
    {
        char note[48];
        const char digits[] = "0123456789abcdef";
        static const char head[] = "hook ok base=0x";
        lk_u32 n = 0;
        while (head[n]) { note[n] = head[n]; ++n; }
        for (lk_u32 i = 0; i < 8; ++i) note[n++] = digits[(framebuffer->base >> (28 - 4 * i)) & 15];
        note[n] = 0;
        lk_platform_note(8, note);
    }
    lk_puts("YukinoXNU: inherited OVL framebuffer base=");
    lk_puthex(framebuffer->base);
    lk_puts(" stride="); lk_puthex(framebuffer->stride);
    lk_puts(" layer="); lk_puthex(scanout.layer);
    lk_puts(" mutex="); lk_puthex(scanout.mutex_id); lk_puts("\n");
    return 0;
}

int lk_device_framebuffer_present(void)
{
    static lk_u32 attempts;
    int status = mt6985_display_present(&scanout);
    {
        char note[48];
        static const char ok[] = "present ok";
        static const char bad[] = "present bad refus=";
        const char digits[] = "0123456789abcdef";
        lk_u32 n = 0;
        if (!status) {
            while (ok[n]) { note[n] = ok[n]; ++n; }
        } else {
            while (bad[n]) { note[n] = bad[n]; ++n; }
            note[n++] = digits[(scanout.refusal >> 4) & 15];
            note[n++] = digits[scanout.refusal & 15];
        }
        note[n++] = ' ';
        note[n++] = '#';
        note[n++] = digits[(++attempts >> 4) & 15];
        note[n++] = digits[attempts & 15];
        note[n] = 0;
        lk_platform_note(9, note);
    }
    if (status) {
        lk_log_write("YukinoXNU: display submission refused: ");
        lk_log_write(mt6985_display_refusal_name(scanout.refusal));
        lk_log_write(" irq="); lk_log_hex(scanout.irq_after); lk_log_write("\n");
#ifdef LK_DEBUG
        mt6985_display_debug_submission(&scanout);
#endif
    }
    return status;
}
#endif
