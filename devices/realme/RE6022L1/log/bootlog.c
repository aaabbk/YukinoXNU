#include "bootlog.h"

#include <lk/memory.h>

lk_u32 lk_bootlog_hash(const void *data, lk_u32 length)
{
    const unsigned char *bytes = data;
    lk_u32 hash = 2166136261U;
    for (lk_u32 i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= 16777619U;
    }
    return hash;
}

int lk_bootlog_header_ok(const struct lk_bootlog_header *header)
{
    if (!header) return -1;
    const char magic[8] = LK_BOOTLOG_MAGIC;
    for (unsigned i = 0; i < 8; ++i) if (header->magic[i] != magic[i]) return -1;
    if (header->version != 1U || header->header_bytes != LK_BOOTLOG_HEADER ||
        header->slot_bytes != LK_BOOTLOG_SLOT || header->slot_count != LK_BOOTLOG_SLOTS ||
        header->next_slot >= LK_BOOTLOG_SLOTS) return -1;
    if (header->check != lk_bootlog_hash(header, __builtin_offsetof(struct lk_bootlog_header, check)))
        return -1;
    return 0;
}

static void format_header(struct lk_bootlog_header *header)
{
    memset(header, 0, sizeof(*header));
    const char magic[8] = LK_BOOTLOG_MAGIC;
    for (unsigned i = 0; i < 8; ++i) header->magic[i] = magic[i];
    header->version = 1U;
    header->header_bytes = LK_BOOTLOG_HEADER;
    header->slot_bytes = LK_BOOTLOG_SLOT;
    header->slot_count = LK_BOOTLOG_SLOTS;
    /* Build stamp: __DATE__ is "Mmm dd yyyy", 11 characters. */
    const char *stamp = __DATE__ " " __TIME__;
    for (unsigned i = 0; i < sizeof(header->build) - 1 && stamp[i]; ++i)
        header->build[i] = stamp[i];
}

static void seal_header(struct lk_bootlog_header *header)
{
    header->check = lk_bootlog_hash(header, __builtin_offsetof(struct lk_bootlog_header, check));
}

int lk_bootlog_append(const struct lk_block *disk, lk_u64 partition_first,
                      const char *text, lk_u32 length, lk_u32 tag,
                      void *scratch, lk_u32 scratch_bytes,
                      struct lk_bootlog_header *header_out)
{
    if (!disk || !disk->read || !disk->write || !scratch || !text) return LK_BLOCK_INVALID;
    if (scratch_bytes < disk->size || disk->size > LK_BOOTLOG_SLOT) return LK_BLOCK_INVALID;
    if (length > LK_BOOTLOG_TEXT) length = LK_BOOTLOG_TEXT;

    const lk_u64 base = partition_first * disk->size;
    struct lk_bootlog_header header;
    if (lk_block_read_bytes(disk, base, LK_BOOTLOG_HEADER, scratch, scratch, scratch_bytes))
        return LK_BLOCK_IO;
    for (lk_u32 i = 0; i < sizeof(header); ++i) ((unsigned char *)&header)[i] = ((unsigned char *)scratch)[i];

    int fresh = lk_bootlog_header_ok(&header) ? 1 : 0;
    if (fresh) format_header(&header);

    /* Read-modify-write of the target slot, one logical block at a time: the
     * block layer deliberately has no partial writes. */
    const lk_u64 slot_offset = base + LK_BOOTLOG_HEADER + (lk_u64)header.next_slot * LK_BOOTLOG_SLOT;
    struct lk_bootlog_slot_head head = {
        .magic = 0x544C5359U, /* "YSLT" little endian */
        .tag = tag,
        .length = length,
        .sequence = header.sequence + 1U,
        .state = LK_BOOTLOG_STATE_DONE,
    };
    head.check = lk_bootlog_hash(text, length) ^ head.sequence;
    for (lk_u32 i = 0; i < sizeof(head); ++i) ((unsigned char *)scratch)[i] = ((unsigned char *)&head)[i];
    /* The slot is larger than one logical block: write it as head, text, pad. */
    lk_u32 written = 0;
    while (written < LK_BOOTLOG_SLOT) {
        lk_u32 chunk = disk->size;
        if (chunk > LK_BOOTLOG_SLOT - written) chunk = LK_BOOTLOG_SLOT - written;
        for (lk_u32 i = 0; i < chunk; ++i) {
            lk_u32 at = written + i;
            unsigned char byte = 0;
            if (at < sizeof(head)) byte = ((const unsigned char *)&head)[at];
            else if (at - sizeof(head) < length) byte = (unsigned char)text[at - sizeof(head)];
            ((unsigned char *)scratch)[i] = byte;
        }
        if (lk_block_write_bytes(disk, slot_offset + written, chunk, scratch, scratch, scratch_bytes))
            return LK_BLOCK_IO;
        written += chunk;
    }

    header.sequence += 1U;
    header.next_slot = (header.next_slot + 1U) % LK_BOOTLOG_SLOTS;
    header.state = LK_BOOTLOG_STATE_DONE;
    seal_header(&header);
    if (lk_block_write_bytes(disk, base, LK_BOOTLOG_HEADER, &header, scratch, scratch_bytes))
        return LK_BLOCK_IO;
    if (disk->flush && disk->flush(disk->context)) return LK_BLOCK_IO;
    if (header_out) *header_out = header;
    return 0;
}

int lk_bootlog_latest(const struct lk_block *disk, lk_u64 partition_first,
                      char *text, lk_u32 capacity,
                      void *scratch, lk_u32 scratch_bytes)
{
    if (!disk || !disk->read || !text || !capacity || !scratch) return LK_BLOCK_INVALID;
    if (scratch_bytes < disk->size || disk->size > LK_BOOTLOG_SLOT) return LK_BLOCK_INVALID;
    const lk_u64 base = partition_first * disk->size;
    struct lk_bootlog_header header;
    if (lk_block_read_bytes(disk, base, LK_BOOTLOG_HEADER, &header, scratch, scratch_bytes))
        return LK_BLOCK_IO;
    if (lk_bootlog_header_ok(&header)) return -1;
    /* The newest record lives one slot before next_slot. */
    lk_u32 slot = (header.next_slot + LK_BOOTLOG_SLOTS - 1U) % LK_BOOTLOG_SLOTS;
    struct lk_bootlog_slot_head head;
    const lk_u64 slot_offset = base + LK_BOOTLOG_HEADER + (lk_u64)slot * LK_BOOTLOG_SLOT;
    if (lk_block_read_bytes(disk, slot_offset, sizeof(head), &head, scratch, scratch_bytes))
        return LK_BLOCK_IO;
    if (head.magic != 0x544C5359U || head.state != LK_BOOTLOG_STATE_DONE ||
        head.length > LK_BOOTLOG_TEXT) return -1;
    lk_u32 length = head.length;
    if (length >= capacity) length = capacity - 1U;
    if (lk_block_read_bytes(disk, slot_offset + sizeof(head), length, text, scratch, scratch_bytes))
        return LK_BLOCK_IO;
    text[length] = 0;
    if ((lk_bootlog_hash(text, length) ^ head.sequence) != head.check) return -1;
    return (int)length;
}
