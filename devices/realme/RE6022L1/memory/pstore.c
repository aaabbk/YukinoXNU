#include <lk/device.h>
#include <lk/pstore.h>
#include <lk/fdt.h>
#include <lk/endian.h>

void lk_device_framebuffer_mark(const struct lk_fdt *, lk_u32, lk_u32, lk_u32);

/* RMX5060 ramoops: reserved-memory mblock-2-pstore at 0x48090000, 0xe0000.
 * The cmdline zones are console_size=0x40000 and pmsg_size=0x80000; the
 * kernel lays them out page-aligned, so the console zone's DBGC header is
 * found by scanning instead of assuming an offset. */
#define RAMOOPS_CONSOLE_ZONE 0x40000U
#define RAMOOPS_SIGNATURE 0x43474244U

struct pstore_scan {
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
    struct pstore_scan *scan = context;
    /* reg may precede compatible. Keep the first complete match intact. */
    if (scan->found) return 0;
    if (event->type == LK_FDT_NODE_BEGIN) {
        if (event->depth == 1) scan->in_reserved = equal(event->name, "reserved-memory");
        else if (event->depth == 2) scan->target = scan->in_reserved;
        return 0;
    }
    if (event->type == LK_FDT_PROPERTY) {
        if (event->depth != 2 || !scan->target) return 0;
        if (equal(event->name, "compatible")) {
            scan->matched = string_is(event->value, event->size, "mediatek,pstore");
        } else if (equal(event->name, "reg") && event->size == 16) {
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

static int pstore_region(const struct lk_fdt *tree, struct lk_memory_range *range)
{
    if (!tree || !range) return -1;
    struct pstore_scan scan = {0};
    if (lk_fdt_visit(tree, visit, &scan) || !scan.found) return -1;
    *range = scan.range;
    return 0;
}

int lk_device_persistent_console(const struct lk_fdt *tree, struct lk_memory_range *range)
{
    if (!range) return -1;
    struct lk_memory_range region;
    if (pstore_region(tree, &region)) return -2;
    if (region.size > 1024U * 1024U) return -3;
    /* Command line: mem=0x48090000, size=0xe0000, pmsg=0x80000,
     * console=0x40000. With no record/ftrace zone the console ring starts
     * at the region base, so that is the primary answer. */
    const lk_u32 console_zone = RAMOOPS_CONSOLE_ZONE;
    const volatile lk_u32 *base = (const volatile lk_u32 *)(lk_uptr)region.base;
    if (base[0] == RAMOOPS_SIGNATURE) {
        lk_device_framebuffer_mark(tree, 96, 0, 0x000000FFU);
        *range = (struct lk_memory_range){region.base, console_zone};
        return 0;
    }
    /* Any other layout: adopt the page-aligned DBGC zone the kernel left. */
    for (lk_u64 offset = 0; offset + console_zone <= region.size; offset += 0x1000) {
        const volatile lk_u32 *header = (const volatile lk_u32 *)(lk_uptr)(region.base + offset);
        lk_u32 signature = header[0];
        lk_u32 start = header[1];
        lk_u32 length = header[2];
        if (signature != RAMOOPS_SIGNATURE) continue;
        if (length > console_zone - 12 || start > length) continue;
        *range = (struct lk_memory_range){region.base + offset, console_zone};
        return 0;
    }
    /* All-zero or foreign header: let the caller initialise/refuse it. */
    *range = (struct lk_memory_range){region.base, console_zone};
    return 0;
}

/* Second DBGC zone in the same ramoops block (the pmsg zone): the stock LK's
 * kedump path owns the console zone, so a copy here is what survives when the
 * console record is harvested before Android can read it. */
int lk_device_persistent_console_alt(const struct lk_fdt *tree,
                                     const struct lk_memory_range *first,
                                     struct lk_memory_range *range)
{
    if (!range || !first) return -1;
    struct lk_memory_range region;
    if (pstore_region(tree, &region)) return -1;
    for (lk_u64 offset = 0; offset + 0x1000 <= region.size; offset += 0x1000) {
        lk_u64 base = region.base + offset;
        if (base == first->base) continue;
        const volatile lk_u32 *header = (const volatile lk_u32 *)(lk_uptr)base;
        if (header[0] != RAMOOPS_SIGNATURE) continue;
        lk_u32 start = header[1], length = header[2];
        if (start > length) continue;
        lk_u32 zone = region.size - offset > 0x80000 ? 0x80000 : (lk_u32)(region.size - offset);
        if (length > zone - 12) continue;
        *range = (struct lk_memory_range){base, zone};
        return 0;
    }
    return -1;
}
