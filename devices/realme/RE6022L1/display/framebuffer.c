#include <lk/device.h>
#include <lk/simplefb.h>
#include <lk/fdt.h>
#include <lk/endian.h>
#include <lk/cpu.h>
#ifdef LK_DIAGNOSTIC_DISPLAY
#include <platform/display.h>
#include <lk/log.h>
#include <lk/platform.h>
#include <lk/probe.h>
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
/* The vendor kernel replaces the bootup MVA of BOTH OVL layers
 * (0xfd72f000 and 0xfe4c7000), so both buffers are live scanout sources and
 * the panel may latch either one. Keep the layer that was not captured and
 * mirror every rendered frame into it before submitting. */
static volatile lk_u32 *console_pixels;
static volatile lk_u32 *mirror_pixels;
static lk_u64 mirror_bytes;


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


#ifdef LK_DISPLAY_SWEEP
/* One boot, whole picture. Four register blocks are copied verbatim into
 * sticky slots, four submission variants are tried, and every verdict is also
 * written as grep-able text. Nothing here invents a hypothesis: each line is a
 * readback of what the hardware actually did. */
#define SWEEP_SLOT_BASE 0x480b0000UL
#define SWEEP_SLOT_STRIDE 0x1000UL

static char *sw_str(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *sw_hex(char *p, lk_u32 v)
{
    const char digits[] = "0123456789abcdef";
    for (int i = 7; i >= 0; --i) *p++ = digits[(v >> (i * 4)) & 15];
    return p;
}
static char *sw_dec(char *p, lk_u32 v)
{
    char tmp[12];
    lk_u32 n = 0;
    do { tmp[n++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (n) *p++ = tmp[--n];
    return p;
}
static void sw_publish(const char *text)
{
    if (!text) return;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void sw_note(lk_u32 slot, const char *text)
{
    lk_platform_note_long(slot, text);
    sw_publish(text);
}

/* {magic, count, base_lo, base_hi} followed by the words. Reads are probed so
 * a gated block records 0xdeadbeef instead of faulting the loader. */
static void sw_blob(lk_u32 slot, lk_u32 magic, lk_u64 base, lk_u32 words)
{
    volatile lk_u32 *out = (volatile lk_u32 *)(lk_uptr)(SWEEP_SLOT_BASE +
                                                    (lk_uptr)(slot & 31) * SWEEP_SLOT_STRIDE);
    if (words > 250) words = 250;
    out[0] = magic;
    out[1] = words;
    out[2] = (lk_u32)base;
    out[3] = (lk_u32)(base >> 32);
    for (lk_u32 i = 0; i < words; ++i) {
        lk_u32 value = 0xdeadbeefU;
        (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(base + (lk_u64)i * 4), &value);
        out[4 + i] = value;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Four mutex banks, 64 words each, in one block after a {magic, 256} header. */
static void sw_mutex_blob(lk_u32 slot, const struct mt6985_display_resources *r)
{
    volatile lk_u32 *out = (volatile lk_u32 *)(lk_uptr)(SWEEP_SLOT_BASE +
                                                    (lk_uptr)(slot & 31) * SWEEP_SLOT_STRIDE);
    const lk_u64 bases[4] = {r->mutex.base, r->side_mutex.base,
                             r->ovl_mutex.base, r->side_ovl_mutex.base};
    out[0] = 0x34474552U; /* REG4 */
    out[1] = 64;
    for (lk_u32 b = 0; b < 4; ++b) {
        out[2 + b * 2] = (lk_u32)bases[b];
        out[3 + b * 2] = (lk_u32)(bases[b] >> 32);
        for (lk_u32 i = 0; i < 64; ++i) {
            lk_u32 value = 0xdeadbeefU;
            (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(bases[b] + (lk_u64)i * 4),
                                  &value);
            out[10 + b * 64 + i] = value;
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* REG5/REG6: the registers the plane and DSI verdicts depend on but that sit
 * past the 250-word linear window (OVL layer address/MSB at 0xf40.., DSI CMDQ
 * RAM at 0xd00..). Reading them as a second block keeps the first four blocks
 * byte-identical in shape, so one decoder handles both. */
static void sw_dump_addresses(const struct mt6985_display_resources *r)
{
    sw_blob(28, 0x35474552U, r->ovl.base + 0xf00UL, 128);  /* REG5: OVL 0xf00 */
    sw_blob(29, 0x36474552U, r->dsi.base + 0xd00UL, 128);  /* REG6: DSI 0xd00 */
}

static void sw_dump_registers(const struct mt6985_display_resources *r)
{
    sw_blob(24, 0x31474552U, r->ovl.base, 250);   /* REG1: OVL */
    sw_blob(25, 0x32474552U, r->dsi.base, 250);   /* REG2: DSI */
    /* RMX5060 composes through DISP_MDP_RDMA0, which the DT places at
     * 0x14014000. Its state decides whether a type-1 frame has a source. */
    sw_blob(26, 0x33474552U, 0x14014000UL, 200);  /* REG3: RDMA */
    sw_mutex_blob(27, r);
    sw_dump_addresses(r);
}
#endif

/* Plain 32-bit MMIO read of an OVL register, used only after the capture has
 * already proved the block is accessible. */
static lk_u32 read_ovl(lk_u64 base, lk_u32 offset)
{
    lk_u32 value = 0xffffffffU;
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(base + offset), &value);
    return value;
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
    int verified_status = mt6985_display_capture(&view, &reservation, &scanout);
    status = verified_status;
    lk_u32 verified_refusal = (lk_u32)scanout.refusal;
    if (status && have_dt && !(dt_region.base == verified.base &&
                               dt_region.size == verified.size)) {
            status = mt6985_display_capture(&view, &dt_region, &scanout);
        if (!status) reservation = dt_region;
    }
#ifdef LK_DISPLAY_SWEEP
    sw_dump_registers(&resources);
    {
        char line[200];
        char *p = line;
        p = sw_str(p, "cap ver=");
        p = sw_dec(p, (lk_u32)(verified_status < 0 ? 9 : verified_status));
        p = sw_str(p, " ref=");
        p = sw_dec(p, verified_refusal);
        p = sw_str(p, " dt=");
        p = sw_dec(p, (lk_u32)(have_dt ? 0 : 1));
        p = sw_str(p, " win=");
        p = sw_hex(p, (lk_u32)reservation.base);
        p = sw_str(p, ",");
        p = sw_hex(p, (lk_u32)reservation.size);
        p = sw_str(p, " sel=");
        p = sw_dec(p, (lk_u32)(status < 0 ? 9 : status));
        p = sw_str(p, " ref=");
        p = sw_dec(p, (lk_u32)scanout.refusal);
        *p = 0;
        sw_note(8, line);
    }
#endif
    if (status) {
        /* Slots 6..15 are past every stage breadcrumb, so the refusal bearings
         * survive the menu rendering that follows. Slot 8 keeps the one-line
         * capture summary, and the two windows get their own slots: the DT
         * fallback runs second and used to overwrite the verified verdict, so
         * the same number appeared for both attempts. */
#ifdef LK_DISPLAY_SWEEP
        {
            /* Slots 22/23, never 30: slot 30 is the kernel's stage ring, and a
             * refused capture here used to overwrite it with this text. The
             * next menu then found no magic and printed nothing at all, which
             * read as "the kernel wrote no stages" when the kernel's record had
             * in fact been destroyed by the loader. */
            char line[96];
            char *p = line;
            p = sw_str(p, "verdict ver=");
            p = sw_dec(p, (lk_u32)(verified_status < 0 ? 9 : verified_status));
            p = sw_str(p, " ref=");
            p = sw_dec(p, verified_refusal);
            *p = 0;
            sw_note(22, line);
            p = line;
            p = sw_str(p, "verdict dt=");
            p = sw_dec(p, (lk_u32)(have_dt ? 0 : 9));
            p = sw_str(p, " ref=");
            p = sw_dec(p, (lk_u32)scanout.refusal);
            *p = 0;
            sw_note(23, line);
        }
#endif
        note_code(6, "refus", (lk_u32)scanout.refusal);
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
    console_pixels = (volatile lk_u32 *)(lk_uptr)framebuffer->base;
    mirror_pixels = 0;
    mirror_bytes = 0;
    {
        /* The layer that was not selected still has a programmed address.
         * Mirror into it when it is a distinct, equally sized buffer inside
         * the same reservation. */
        lk_u32 other = scanout.layer ? 0xf40U : 0xf60U;
        lk_u32 other_msb = other + 0xcU;
        lk_u32 low = read_ovl(resources.ovl.base, other);
        lk_u32 high = read_ovl(resources.ovl.base, other_msb);
        lk_u64 base = ((lk_u64)(high & 0xfU) << 32) | low;
        lk_u64 bytes = (lk_u64)framebuffer->stride * framebuffer->height;
        if (base && base != framebuffer->base &&
            base >= reservation.base &&
            base + bytes <= reservation.base + reservation.size) {
            mirror_pixels = (volatile lk_u32 *)(lk_uptr)base;
            mirror_bytes = bytes;
        }
    }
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

/* Last submission result, so the menu can prove the panel is responding before
 * it takes the watchdog down. -1 means no frame has been submitted yet. */
static int last_present_status = -1;

int lk_platform_display_last_present(void)
{
    return last_present_status;
}

int lk_device_framebuffer_present(void)
{
    static lk_u32 attempts;
    /* Every frame is also a liveness proof for the AP watchdog: a path that
     * blocks before presenting is reset by the SoC instead of hanging until
     * someone cuts the power, which is what loses the persistent notes.
     *
     * That only holds while this code owns the address map. Once the XNU
     * handoff turns translation on, the TOPRGU block is no longer mapped and a
     * blind WDT_RESTART store faults inside the very trace capsule that is
     * meant to report progress. The same applies to the sticky note below,
     * which lives at a physical address outside the bootstrap window. Skip
     * both while translated and keep presenting: the panel commit only touches
     * the display registers, which the trace sidecar does map. The counter then
     * runs out twenty seconds after the last pre-handoff frame, which is the
     * behaviour the watchdog exists for. */
    int translated = lk_cpu_translation_on();
    if (!translated) lk_platform_watchdog_pet();
    if (mirror_pixels && mirror_bytes) {
        /* Both OVL layers stay enabled, so the unselected buffer must carry the
         * same picture as the one the console draws into. */
        const volatile lk_u64 *src = (const volatile lk_u64 *)console_pixels;
        volatile lk_u64 *dst = (volatile lk_u64 *)mirror_pixels;
        if (src) {
            for (lk_u64 i = 0; i < mirror_bytes / 8; ++i) dst[i] = src[i];
            __asm__ volatile("dsb sy" ::: "memory");
        }
    }
    /* The stage sweep did its job: it is what proved the mutex arm and the
     * DSI trigger were the missing pieces. It must not run any more. A variant
     * that starts the DSI with the mutex left unarmed feeds the engine nothing,
     * leaves INTSTA bit31 set (captured as a=800b0004), and every later frame
     * is then refused busy: the panel freezes on the last frame that landed,
     * which is how a drawn menu ended up invisible behind the boot log.
     */
    int status = mt6985_display_present(&scanout);
    /* One retry only, and only with the complete sequence. A refused first
     * frame is usually a panel still finishing its previous transfer. */
    if (status && !attempts) status = mt6985_display_present(&scanout);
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
        /* Sticky slot 9 is a physical address below the bootstrap window; it is
         * only reachable while translation is off. The console already records
         * the same count in RAM, so dropping the note costs nothing here. */
        if (!translated) lk_platform_note(9, note);
    }
    last_present_status = status;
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
