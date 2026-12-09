/* Run the exact production Mach-O inspector on a build artifact, on the host. */
#include <lk/xnu.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned rd32(const unsigned char *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
}

static unsigned long long rd64(const unsigned char *p)
{
    return (unsigned long long)rd32(p) | (unsigned long long)rd32(p + 4) << 32;
}

/* The inspector returns a status and nothing else. When it refuses an image,
 * print the header, every load command and every segment so the rejection names
 * a command instead of a number. */
static void dump(const unsigned char *d, unsigned long long size)
{
    if (size < 32) { fprintf(stderr, "short header\n"); return; }
    fprintf(stderr, "header magic=%08x cputype=%08x cpusubtype=%08x filetype=%u "
            "ncmds=%u sizeofcmds=%u flags=%08x reserved=%08x\n",
            rd32(d), rd32(d + 4), rd32(d + 8), rd32(d + 12), rd32(d + 16), rd32(d + 20),
            rd32(d + 24), rd32(d + 28));
    unsigned count = rd32(d + 16), bytes = rd32(d + 20);
    unsigned long long at = 32, end = 32ULL + bytes;
    for (unsigned i = 0; i < count && at + 8 <= end && at + 8 <= size; ++i) {
        unsigned kind = rd32(d + at), length = rd32(d + at + 4);
        fprintf(stderr, "  cmd[%u] kind=%08x len=%u\n", i, kind, length);
        if (kind == 0x19 && length >= 72 && at + 72 <= size) {
            unsigned sections = rd32(d + at + 64);
            fprintf(stderr, "    segment %-16.16s addr=%016llx size=%016llx off=%llu "
                    "filesize=%llu maxprot=%u prot=%u flags=%08x nsects=%u\n",
                    (const char *)(d + at + 8), rd64(d + at + 24), rd64(d + at + 32),
                    rd64(d + at + 40), rd64(d + at + 48), rd32(d + at + 56),
                    rd32(d + at + 60), rd32(d + at + 68), sections);
            for (unsigned j = 0; j < sections && at + 72 + j * 80 + 80 <= size; ++j) {
                const unsigned char *sec = d + at + 72 + j * 80;
                fprintf(stderr, "      sect %-16.16s addr=%016llx size=%016llx "
                        "off=%u reloc=%u nreloc=%u\n", (const char *)(sec), rd64(sec + 32),
                        rd64(sec + 40), rd32(sec + 48), rd32(sec + 56), rd32(sec + 60));
            }
        }
        if (length < 8) break;
        at += length;
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file) { perror(argv[1]); return 2; }
    if (fseek(file, 0, SEEK_END)) { fclose(file); return 2; }
    long size = ftell(file);
    if (size <= 0 || (unsigned long)size > LK_XNU_MAX_IMAGE || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return 2;
    }
    void *data = malloc((size_t)size);
    if (!data) { fclose(file); return 2; }
    size_t count = fread(data, 1, (size_t)size, file);
    int failed = ferror(file);
    if (fclose(file)) failed = 1;
    if (failed || count != (size_t)size) { free(data); return 2; }
    struct lk_xnu_image image;
    int status = lk_xnu_inspect(data, (lk_u64)size, &image);
    /* Simulate the loader's copy so the production fixup walker runs against
     * the exact bytes the kernel will see. ASan/UBSan are on: a chain that
     * reads or writes outside the image fails this build, not the handset. */
    long long fixups = -1;
    if (!status && image.size) {
        unsigned char *copy = calloc(1, (size_t)image.size);
        if (!copy) { free(data); return 2; }
        for (lk_u32 i = 0; i < image.count; ++i) {
            const struct lk_xnu_segment *segment = &image.segments[i];
            if (segment->file_size)
                memcpy(copy + (segment->address - image.virtual_base),
                       (const unsigned char *)data + segment->file_offset,
                       (size_t)segment->file_size);
        }
        fixups = lk_xnu_apply_fixups(data, (lk_u64)size, &image, (lk_u64)(unsigned long)copy);
        free(copy);
    }
    printf("{\"status\":%d,\"segments\":%u,\"virtual_base\":\"0x%016llx\","
           "\"memory_size\":%llu,\"entry\":\"0x%016llx\",\"fixups_offset\":%llu,"
           "\"fixups_size\":%llu,\"fixups\":%lld}\n", status, image.count,
           (unsigned long long)image.virtual_base, (unsigned long long)image.size,
           (unsigned long long)image.entry, (unsigned long long)image.fixups_offset,
           (unsigned long long)image.fixups_size, fixups);
    if (!status && image.fixups_size && fixups <= 0) {
        fprintf(stderr, "chained fixups present (%llu bytes) but %lld pointers were rebased\n",
                (unsigned long long)image.fixups_size, fixups);
        status = -1;
    }
    if (status) dump((const unsigned char *)data, (unsigned long long)size);
    free(data);
    return status ? 1 : 0;
}
