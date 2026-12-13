#include <lk/bootconfig.h>
#include <lk/memory.h>

/* The trailer the kernel looks for: 12 bytes, "#BOOTCONFIG\n". The loader
 * appends ~1.2 KiB behind the ramdisks, so scanning the last 16 KiB is far
 * more than enough and still bounds the read to memory the FDT already named
 * as the initrd. */
#define BOOTCONFIG_SCAN_BYTES 0x4000U
/* A bootconfig bigger than this is not one: refuse instead of reading the
 * wrong megabyte of RAM. */
#define BOOTCONFIG_MAX_BYTES  0x40000U

static char reason[24];
static int have_reason;

static lk_u32 read_le32(const unsigned char *p)
{
    return (lk_u32)p[0] | (lk_u32)p[1] << 8 | (lk_u32)p[2] << 16 | (lk_u32)p[3] << 24;
}

/* Find "key = value" in the blob. The blob is not NUL terminated (its length
 * is the trailer's size), so every walk is bounded by `size`.
 *
 * The value is either quoted ("PowerKey") or bare; either way the returned
 * bytes stop at the closing quote / whitespace. */
static int find_value(const unsigned char *blob, lk_u32 size, const char *key,
                      char *out, lk_u32 capacity)
{
    lk_u32 key_length = 0;
    while (key && key[key_length]) ++key_length;
    if (!key_length || size <= key_length) return -1;
    for (lk_u32 at = 0; at + key_length < size; ++at) {
        if (at && blob[at - 1] != '\n' && blob[at - 1] != ' ' && blob[at - 1] != '\t' &&
            blob[at - 1] != ';')
            continue;
        lk_u32 i = 0;
        while (i < key_length && blob[at + i] == (unsigned char)key[i]) ++i;
        if (i != key_length) continue;
        lk_u32 p = at + key_length;
        while (p < size && (blob[p] == ' ' || blob[p] == '\t')) ++p;
        if (p >= size || blob[p] != '=') continue;
        ++p;
        while (p < size && (blob[p] == ' ' || blob[p] == '\t')) ++p;
        int quoted = p < size && blob[p] == '"';
        if (quoted) ++p;
        lk_u32 n = 0;
        while (p < size && n + 1 < capacity) {
            unsigned char c = blob[p];
            if (quoted ? (c == '"') : (c == '\n' || c == '\r' || c == ' ' || c == '\t'))
                break;
            out[n++] = (char)c;
            ++p;
        }
        out[n] = 0;
        return n ? 0 : -1;
    }
    return -1;
}

int lk_bootconfig_get(lk_u64 initrd_end, const char *key, char *out, lk_u32 capacity)
{
    static const unsigned char magic[12] = {'#', 'B', 'O', 'O', 'T', 'C', 'O', 'N', 'F',
                                            'I', 'G', '\n'};
    if (!initrd_end || initrd_end < BOOTCONFIG_SCAN_BYTES + 32) return -1;
    if (!key || !key[0] || !out || capacity < 2) return -1;
    /* The bounds come from the same FDT properties the memory plan already
     * consumed (start < end, inside the initrd the bootloader named), so the
     * scan reads memory the loader has been using all along. */
    const unsigned char *end = (const unsigned char *)(lk_uptr)initrd_end;
    for (lk_u32 back = 12; back <= BOOTCONFIG_SCAN_BYTES; ++back) {
        const unsigned char *at = end - back;
        lk_u32 i = 0;
        while (i < 12 && at[i] == magic[i]) ++i;
        if (i != 12) continue;
        /* Two layouts are in the wild for the eight bytes before the magic:
         * [size][checksum] (the kernel's writer) and [checksum][size] (what
         * the vendor loader leaves behind). Try both; the one whose size
         * points at a blob that actually holds the key wins. */
        const unsigned char *sizes = at - 8;
        for (int which = 0; which < 2; ++which) {
            lk_u32 size = read_le32(sizes + (which ? 4 : 0));
            if (!size || size > BOOTCONFIG_MAX_BYTES) continue;
            /* The blob sits `size` bytes before the eight trailer bytes and
             * the magic is 12 more, so the whole thing must fit inside the
             * scanned window or "size" is not a size. */
            if ((lk_u64)back + 12 + 8 + size > BOOTCONFIG_SCAN_BYTES) continue;
            const unsigned char *blob = at - 8 - size;
            if (!find_value(blob, size, key, out, capacity)) return 0;
        }
    }
    return -1;
}

void lk_bootconfig_note_reason(const char *text)
{
    lk_u32 n = 0;
    if (!text) { have_reason = 0; reason[0] = 0; return; }
    while (text[n] && n + 1 < sizeof(reason)) { reason[n] = text[n]; ++n; }
    reason[n] = 0;
    have_reason = n ? 1 : 0;
}

const char *lk_bootconfig_reason(void)
{
    return have_reason ? reason : 0;
}
