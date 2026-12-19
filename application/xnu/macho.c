#include <lk/xnu.h>
#include <lk/endian.h>
#include <lk/memory.h>
#include <lk/xnu_logdisk.h>

/* Wire layout: apple-oss-distributions/xnu xnu-8796.141.3,
 * EXTERNAL_HEADERS/mach-o/loader.h and osfmk/mach/arm/thread_status.h.
 * Read fields explicitly; unaligned input never becomes a C structure cast. */
static int fits(lk_u64 offset, lk_u64 size, lk_u64 limit)
{
    return offset <= limit && size <= limit - offset;
}

static int overlaps(lk_u64 a, lk_u64 as, lk_u64 b, lk_u64 bs)
{
    return as && bs && a < b + bs && b < a + as;
}

/* One MH_FILESET entry names its own mach_header_64 by vmaddr and by a file
 * offset into the same image. The kernel entry is an ordinary MH_EXECUTE header
 * flagged MH_DYLIB_IN_CACHE: without that flag XNU ignores the collection and
 * computes a slide against the wrong link address. Its first load command must
 * be the __TEXT segment that begins at the entry's vmaddr, because XNU derives
 * the slide as (header - first segment vmaddr). The entry PC comes from the
 * entry's own LC_UNIXTHREAD, not from the outer header. */
static int same_text(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int fileset_kernel(const unsigned char *data, lk_u64 size, lk_u64 fileoff,
                          lk_u64 vmaddr, lk_u64 *pc)
{
    if (!pc || !fits(fileoff, 32, size)) return LK_XNU_INVALID;
    const unsigned char *header = data + fileoff;
    if (lk_read_le32(header) != 0xfeedfacf || lk_read_le32(header + 4) != 0x0100000c ||
        lk_read_le32(header + 12) != 2 || !(lk_read_le32(header + 24) & 0x80000000U) ||
        lk_read_le32(header + 28)) return LK_XNU_INVALID;
    lk_u32 commands = lk_read_le32(header + 16), bytes = lk_read_le32(header + 20);
    if (!commands || commands > 1024 || (bytes & 7) || !fits(32, bytes, size - fileoff))
        return LK_XNU_INVALID;
    const unsigned char *first = header + 32;
    if (lk_read_le32(first) != 0x19 || lk_read_le32(first + 4) < 72 ||
        lk_read_le64(first + 24) != vmaddr || lk_read_le64(first + 40) != fileoff)
        return LK_XNU_INVALID;
    lk_u64 cursor = 32, end = 32ULL + bytes;
    int found = 0;
    for (lk_u32 i = 0; i < commands; ++i) {
        if (!fits(cursor, 8, end)) return LK_XNU_INVALID;
        const unsigned char *cmd = header + cursor;
        lk_u32 kind = lk_read_le32(cmd), length = lk_read_le32(cmd + 4);
        if (length < 8 || (length & 7) || !fits(cursor, length, end)) return LK_XNU_INVALID;
        if (kind == 0x5) { /* LC_UNIXTHREAD, ARM_THREAD_STATE64 = flavor 6/68 */
            if (length != 288 || lk_read_le32(cmd + 8) != 6 || lk_read_le32(cmd + 12) != 68)
                return LK_XNU_INVALID;
            if (found) return LK_XNU_INVALID;
            *pc = lk_read_le64(cmd + 272);
            found = 1;
        }
        cursor += length;
    }
    return (cursor == end && found) ? LK_XNU_OK : LK_XNU_INVALID;
}

static int inspect(const unsigned char *data, lk_u64 size, struct lk_xnu_image *image)
{
    if (!data || size < 32 || size > LK_XNU_MAX_IMAGE) return LK_XNU_INVALID;
    /* CPU_SUBTYPE_ARM64E is 2 and carries capability bits in the high byte, so
     * compare the low 24 bits. An arm64e kernel signs its own pointers; the
     * loader only copies segments and hands over, so both subtypes are loadable
     * here as long as the arch check has already accepted the CPU. */
    lk_u32 subtype = lk_read_le32(data + 8);
    if (lk_read_le32(data) != 0xfeedfacf || lk_read_le32(data + 4) != 0x0100000c ||
        (subtype != 0 && (subtype & 0x00ffffff) != 2)) return LK_XNU_UNSUPPORTED;
    lk_u32 type = lk_read_le32(data + 12);
    /* 2 EXECUTE, 5 PRELOAD (static prelinked kernel), 12 FILESET (a kernel
     * collection: the outer header spans the whole image and the kernel is one
     * entry inside it). */
    if (type != 2 && type != 5 && type != 12) return LK_XNU_UNSUPPORTED;
    lk_u32 commands = lk_read_le32(data + 16), bytes = lk_read_le32(data + 20);
    if (!commands || commands > 1024 || bytes & 7 || !fits(32, bytes, size) ||
        lk_read_le32(data + 28)) return LK_XNU_INVALID;
    lk_u64 cursor = 32, end = 32ULL + bytes, lowest = ~(lk_u64)0, highest = 0;
    int entry_seen = 0;
    for (lk_u32 i = 0; i < commands; ++i) {
        if (!fits(cursor, 8, end)) return LK_XNU_INVALID;
        const unsigned char *cmd = data + cursor;
        lk_u32 kind = lk_read_le32(cmd), length = lk_read_le32(cmd + 4);
        if (length < 8 || (length & 7) || !fits(cursor, length, end)) return LK_XNU_INVALID;
        if (kind == 0x19) {
            if (length < 72) return LK_XNU_INVALID;
            lk_u32 sections = lk_read_le32(cmd + 64);
            if (sections > (length - 72) / 80 || length != 72ULL + sections * 80ULL)
                return LK_XNU_INVALID;
            struct lk_xnu_segment segment = {
                .address = lk_read_le64(cmd + 24), .size = lk_read_le64(cmd + 32),
                .file_offset = lk_read_le64(cmd + 40), .file_size = lk_read_le64(cmd + 48),
                .protection = lk_read_le32(cmd + 60),
            };
            lk_u32 maxprot = lk_read_le32(cmd + 56), flags = lk_read_le32(cmd + 68);
            memcpy(segment.name, cmd + 8, sizeof(segment.name));
            if ((maxprot | segment.protection) & ~7U || (segment.protection & ~maxprot) ||
                segment.file_size > segment.size ||
                !fits(segment.file_offset, segment.file_size, size) ||
                !fits(segment.address, segment.size, ~(lk_u64)0)) return LK_XNU_INVALID;
            /* SG_HIGHVM/encrypted segments cannot be treated as ordinary copies. */
            if (flags & ~0x14U) return LK_XNU_UNSUPPORTED;
            for (lk_u32 j = 0; j < sections; ++j) {
                const unsigned char *section = cmd + 72 + j * 80;
                lk_u64 address = lk_read_le64(section + 32), extent = lk_read_le64(section + 40);
                if (address < segment.address || !fits(address - segment.address, extent, segment.size))
                    return LK_XNU_INVALID;
                if (lk_read_le32(section + 60)) return LK_XNU_UNSUPPORTED; /* nreloc */
            }
            if (segment.size && segment.protection) {
                if (image->count == LK_XNU_MAX_SEGMENTS) return LK_XNU_UNSUPPORTED;
                for (lk_u32 j = 0; j < image->count; ++j) {
                    const struct lk_xnu_segment *old = &image->segments[j];
                    if (overlaps(segment.address, segment.size, old->address, old->size) ||
                        overlaps(segment.file_offset, segment.file_size, old->file_offset, old->file_size))
                        return LK_XNU_INVALID;
                }
                image->segments[image->count++] = segment;
                if (segment.address < lowest) lowest = segment.address;
                if (segment.address + segment.size > highest) highest = segment.address + segment.size;
            } else if (segment.file_size) return LK_XNU_UNSUPPORTED;
        } else if (kind == 5) {
            if (entry_seen++ || length != 288 || lk_read_le32(cmd + 8) != 6 ||
                lk_read_le32(cmd + 12) != 68) return LK_XNU_INVALID;
            image->entry = lk_read_le64(cmd + 272);
        } else if (kind == 2) { /* LC_SYMTAB */
            if (length != 24 || !fits(lk_read_le32(cmd + 8), (lk_u64)lk_read_le32(cmd + 12) * 16, size) ||
                !fits(lk_read_le32(cmd + 16), lk_read_le32(cmd + 20), size)) return LK_XNU_INVALID;
        } else if (kind == 0xb) { /* LC_DYSYMTAB */
            if (length != 80) return LK_XNU_INVALID;
            if (lk_read_le32(cmd + 28) || lk_read_le32(cmd + 68) || lk_read_le32(cmd + 76))
                return LK_XNU_UNSUPPORTED;
        } else if (kind == 0x80000034) {
            /* LC_DYLD_CHAINED_FIXUPS. An arm64e kernel leaves every data
             * pointer encoded as a vm offset plus a chain link; iBoot normally
             * walks the chains while it maps the image. XNU applies them only
             * to an MH_FILESET kernel collection, so an MH_EXECUTE kernel
             * expects the loader to have done it. Record the payload here and
             * let lk_xnu_apply_fixups() rewrite the loaded copy. */
            if (length != 16 || !fits(lk_read_le32(cmd + 8), lk_read_le32(cmd + 12), size) ||
                image->fixups_size) return LK_XNU_INVALID;
            image->fixups_offset = lk_read_le32(cmd + 8);
            image->fixups_size = lk_read_le32(cmd + 12);
        } else if (kind == 0x1d || kind == 0x1e || kind == 0x26 || kind == 0x29 || kind == 0x80000033) {
            /* 0x1e is LC_SEGMENT_SPLIT_INFO: the ".o" addresses a linker used,
             * only read when the image is folded into a kernel collection
             * (XnuPrelink). It is a linkedit_data_command like the four others
             * here, so the payload is range-checked and otherwise ignored. */
            if (length != 16 || !fits(lk_read_le32(cmd + 8), lk_read_le32(cmd + 12), size))
                return LK_XNU_INVALID;
        } else if (kind == 0x1b) {
            if (length != 24) return LK_XNU_INVALID;
        } else if (kind == 0x2a) {
            if (length != 16) return LK_XNU_INVALID;
        } else if (kind == 0x24 || kind == 0x25 || kind == 0x2f || kind == 0x30) {
            if (length != 16) return LK_XNU_INVALID;
        } else if (kind == 0x32) {
            if (length < 24 || length != 24ULL + (lk_u64)lk_read_le32(cmd + 20) * 8)
                return LK_XNU_INVALID;
        } else if (kind == 0x80000035) { /* LC_FILESET_ENTRY */
            /* vmaddr, the file offset of the entry's own mach_header_64, and
             * the entry identifier stored as an offset into this command. The
             * entries are checked against the copied segments once the whole
             * header has been read. */
            if (length < 40) return LK_XNU_INVALID;
            lk_u32 name_at = lk_read_le32(cmd + 24);
            if (name_at < 32 || name_at >= length) return LK_XNU_INVALID;
            lk_u32 end_of_name = name_at;
            while (end_of_name < length && cmd[end_of_name]) ++end_of_name;
            if (end_of_name == length) return LK_XNU_INVALID;
        } else {
            /* Reject dyld bindings, encrypted/compressed containers and unknown
             * execution requirements. Never jump with unapplied chained
             * pointers still in an MH_EXECUTE image. */
            return LK_XNU_UNSUPPORTED;
        }
        cursor += length;
    }
    if (type == 12) {
        /* A collection is copied whole, so every entry only has to land inside
         * the copied segments. Its chained fixups belong to the collection and
         * are applied by XNU itself with its own PAC keys (kernel_collection_slide
         * in osfmk/arm/arm_init.c); rebasing them here would apply the values
         * twice and cannot sign the authenticated pointers. */
        lk_u64 kernel_vmaddr = 0, kernel_fileoff = 0;
        lk_u32 kernels = 0, at = 32;
        for (lk_u32 i = 0; i < commands; ++i) {
            const unsigned char *cmd = data + at;
            lk_u32 kind = lk_read_le32(cmd), length = lk_read_le32(cmd + 4);
            if (kind == 0x80000035) {
                lk_u64 vmaddr = lk_read_le64(cmd + 8), fileoff = lk_read_le64(cmd + 16);
                const char *name = (const char *)(cmd + lk_read_le32(cmd + 24));
                int inside = 0;
                for (lk_u32 j = 0; j < image->count; ++j) {
                    const struct lk_xnu_segment *segment = &image->segments[j];
                    /* Entry headers live in the read-only __PRELINK_TEXT
                     * segment, so coverage is about mapping, not execute
                     * permission; the entry PC is checked separately. */
                    if (vmaddr >= segment->address &&
                        vmaddr - segment->address < segment->size) { inside = 1; break; }
                }
                if (!inside || !fits(fileoff, 32, size)) return LK_XNU_INVALID;
                if (same_text(name, "com.apple.kernel")) {
                    if (kernels++) return LK_XNU_INVALID;
                    kernel_vmaddr = vmaddr;
                    kernel_fileoff = fileoff;
                }
            }
            at += length;
        }
        if (kernels != 1) return LK_XNU_INVALID;
        int kernel_status = fileset_kernel(data, size, kernel_fileoff, kernel_vmaddr, &image->entry);
        if (kernel_status) return kernel_status;
        image->fileset = 1;
        image->fixups_offset = image->fixups_size = 0;
        entry_seen = 1;
    }
    if (cursor != end || !entry_seen || !image->count || (image->entry & 3)) return LK_XNU_INVALID;
    image->header_address = lowest;
    image->virtual_base = lowest & ~(LK_XNU_BASE_ALIGN - 1);
    if (highest - image->virtual_base > LK_XNU_MAX_IMAGE - (LK_XNU_PAGE_SIZE - 1)) return LK_XNU_INVALID;
    image->size = (highest - image->virtual_base + LK_XNU_PAGE_SIZE - 1) & ~(LK_XNU_PAGE_SIZE - 1);
    for (lk_u32 i = 0; i < image->count; ++i) {
        const struct lk_xnu_segment *segment = &image->segments[i];
        if ((segment->protection & 4) && image->entry >= segment->address &&
            fits(image->entry - segment->address, 4, segment->file_size)) return LK_XNU_OK;
    }
    return LK_XNU_INVALID;
}

int lk_xnu_inspect(const void *source, lk_u64 size, struct lk_xnu_image *image)
{
    if (!image) return LK_XNU_INVALID;
    memset(image, 0, sizeof(*image));
    int status = inspect(source, size, image);
    if (status) memset(image, 0, sizeof(*image));
    return status;
}


static lk_u16 fixup_u16(const unsigned char *p)
{
    return (lk_u16)(p[0] | ((lk_u16)p[1] << 8));
}

/* One page of one segment. DYLD_CHAINED_PTR_ARM64E_KERNEL (7) stores a 43-bit
 * vm offset, an optional high8, an 11-bit link and the bind/auth flags. The
 * link is a 4-byte stride from the current slot; zero ends the chain. */
static int fixup_chain(const struct lk_xnu_image *image, lk_u64 physical_base,
                       lk_u64 segment_offset, lk_u64 page_size, lk_u64 page,
                       lk_u64 start, lk_u64 *written)
{
    lk_u64 cur = start;
    /* A chain is not page-local: ld-classic can put the last pointer at
     * page_size - 4, so its eight bytes cross into the next page.  XNU's
     * kernel_collection_slide walk_chain also follows next*4 without a page
     * bound.  Bound each read by the copied image instead. */
    if (cur >= page_size)
        return LK_XNU_INVALID;
    for (;;) {
        lk_u64 va = image->header_address + segment_offset + page * page_size + cur;
        lk_u64 offset;
        if (va < image->virtual_base)
            return LK_XNU_INVALID;
        offset = va - image->virtual_base;
        if (offset > image->size || image->size - offset < 8)
            return LK_XNU_INVALID;
        unsigned char *slot = (unsigned char *)(lk_uptr)(physical_base + offset);
        lk_u64 word;
        memcpy(&word, slot, sizeof(word));
        lk_u32 next = (lk_u32)((word >> 51) & 0x7ff);
        lk_u64 target = word & (((lk_u64)1 << 43) - 1);
        lk_u64 high8 = (word >> 43) & 0xff;
        /* Bind and auth rebases need a symbol table or a PAC signer. This
         * kernel has neither (imports_count is zero), and a half-applied
         * image is worse than a refusal. */
        if (word >> 62) return LK_XNU_UNSUPPORTED;
        if (target >= image->size) return LK_XNU_INVALID;
        lk_u64 value = (image->header_address + target) | (high8 << 56);
        memcpy(slot, &value, sizeof(value));
        ++*written;
        if (!next) return LK_XNU_OK;
        cur += (lk_u64)next * 4;
    }
}

int lk_xnu_apply_fixups(const void *source, lk_u64 source_size,
                        const struct lk_xnu_image *image, lk_u64 physical_base)
{
    if (!image) return LK_XNU_INVALID;
    if (!image->fixups_size) return 0;
    if (!source || !fits(image->fixups_offset, image->fixups_size, source_size))
        return LK_XNU_INVALID;
    const unsigned char *blob = (const unsigned char *)source + image->fixups_offset;
    lk_u64 limit = image->fixups_size;
    if (!fits(0, 28, limit) || lk_read_le32(blob) != 0 ||
        lk_read_le32(blob + 16) != 0) return LK_XNU_UNSUPPORTED;
    lk_u64 starts = lk_read_le32(blob + 4);
    if (!fits(starts, 4, limit)) return LK_XNU_INVALID;
    lk_u32 segments = lk_read_le32(blob + starts);
    if (!segments || !fits(starts + 4, (lk_u64)segments * 4, limit))
        return LK_XNU_INVALID;
    lk_u64 written = 0;
    for (lk_u32 s = 0; s < segments; ++s) {
        lk_u32 info = lk_read_le32(blob + starts + 4 + (lk_u64)s * 4);
        if (!info) continue;
        lk_u64 at = starts + info;
        if (!fits(at, 22, limit)) return LK_XNU_INVALID;
        lk_u32 size = lk_read_le32(blob + at);
        lk_u16 page_size = fixup_u16(blob + at + 4);
        lk_u16 format = fixup_u16(blob + at + 6);
        lk_u64 segment_offset = lk_read_le64(blob + at + 8);
        lk_u16 pages = fixup_u16(blob + at + 20);
        /* The chain granularity is the layout page (4 KiB here), not the
         * kernel's 16 KiB granule: LC_DYLD_CHAINED_FIXUPS indexes its starts
         * by this page size. */
        if (format != 7 || (page_size != 4096 && page_size != 16384) || size < 22)
            return LK_XNU_UNSUPPORTED;
        lk_u64 table = at + 22;
        if (!fits(table, (lk_u64)pages * 2, limit)) return LK_XNU_INVALID;
        for (lk_u16 page = 0; page < pages; ++page) {
            lk_u16 start = fixup_u16(blob + table + (lk_u64)page * 2);
            if (start == 0xffff) continue;
            if (!(start & 0x8000)) {
                int status = fixup_chain(image, physical_base, segment_offset,
                                         page_size, page, start, &written);
                if (status) return status;
                continue;
            }
            /* DYLD_CHAINED_PTR_START_MULTI: the page lists its starts after the
             * page_start array; the last entry sets 0x8000. */
            lk_u32 index = start & 0x7fff;
            for (;;) {
                lk_u64 entry = table + (lk_u64)pages * 2 + (lk_u64)index * 2;
                if (!fits(entry, 2, limit)) return LK_XNU_INVALID;
                lk_u16 one = fixup_u16(blob + entry);
                int status = fixup_chain(image, physical_base, segment_offset,
                                         page_size, page, one & 0x7fff, &written);
                if (status) return status;
                if (one & 0x8000) break;
                ++index;
            }
        }
    }
    /* The loader runs with translation and the D-cache off, so the stores are
     * already in DRAM; order them before the image can be branched into. The
     * host build (check-xnu, xnu_abi_test) only simulates the walk, and x86 has
     * no DSB, so the barrier is target-only. */
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    return (int)written;
}

int lk_xnu_load_with_tail(const void *source, lk_u64 source_size, struct lk_memory_map *map,
                           lk_u64 physical_base, lk_u64 tail_size, struct lk_xnu_boot *boot)
{
    if (!boot) return LK_XNU_INVALID;
    *boot = (struct lk_xnu_boot){.status = LK_XNU_INVALID};
    struct lk_memory_range input = {(lk_uptr)source, source_size};
    if (!map || !source || !source_size || source_size > ~(lk_u64)0 - input.base ||
        map->reserved_count > LK_MEMORY_MAX_RESERVED || map->bank_count > LK_MEMORY_MAX_BANKS)
        return LK_XNU_INVALID;
    int in_ram = 0, reserved = 0;
    for (lk_u32 i = 0; i < map->bank_count; ++i)
        if (lk_memory_range_contains(&map->banks[i], &input)) in_ram = 1;
    for (lk_u32 i = 0; i < map->reserved_count; ++i)
        if (lk_memory_range_contains(&map->reserved[i], &input)) reserved = 1;
    if (!in_ram || !reserved) return LK_XNU_INVALID;
    struct lk_xnu_image image;
    int status = lk_xnu_inspect(source, source_size, &image);
    if (status) return boot->status = status;
    if ((tail_size & (LK_XNU_PAGE_SIZE - 1)) || tail_size > 129ULL * 1024 * 1024 ||
        tail_size > ~(lk_u64)0 - image.size) return LK_XNU_INVALID;
    struct lk_memory_range output = {physical_base, image.size + tail_size};
    if (!physical_base || (physical_base & (LK_XNU_BASE_ALIGN - 1)) ||
        !lk_memory_range_contains(&(struct lk_memory_range){0, ~(lk_u64)0}, &output) ||
        overlaps(input.base, input.size, output.base, output.size)) return LK_XNU_INVALID;
    if (lk_memory_claim(map, output)) return boot->status = LK_XNU_NO_MEMORY;
    unsigned char *destination = (void *)(lk_uptr)physical_base;
    memset(destination, 0, output.size);
    for (lk_u32 i = 0; i < image.count; ++i) {
        const struct lk_xnu_segment *segment = &image.segments[i];
        memcpy(destination + (segment->address - image.virtual_base),
               (const unsigned char *)source + segment->file_offset, segment->file_size);
    }
    int fixups = lk_xnu_apply_fixups(source, source_size, &image, physical_base);
    if (fixups < 0) return boot->status = fixups;
    boot->fixups = (lk_u64)fixups;
    boot->fileset = image.fileset;
    boot->physical_base = physical_base;
    boot->size = image.size;
    boot->entry = physical_base + (image.entry - image.virtual_base);
    boot->virtual_base = image.virtual_base;
    /* Which image the loader is actually about to start, in the same record
     * the kernel writes to: a boot that reports fileset=0 after this line
     * either jumped somewhere else or found the entry header displaced. */
    lk_logdisk_hex("kc: vbase", image.virtual_base);
    lk_logdisk_hex("kc: mentry", image.entry);
    lk_logdisk_hex("kc: pbase", physical_base);
    lk_logdisk_num("kc: fileset", image.fileset ? 1 : 0);
    lk_logdisk_num("kc: segs", image.count);
    boot->allocation_size = output.size;
    boot->status = LK_XNU_OK;
    return LK_XNU_OK;
}

int lk_xnu_load(const void *source, lk_u64 source_size, struct lk_memory_map *map,
                 lk_u64 physical_base, struct lk_xnu_boot *boot)
{
    return lk_xnu_load_with_tail(source, source_size, map, physical_base, 0, boot);
}
