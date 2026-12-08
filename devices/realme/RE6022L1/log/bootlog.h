#pragma once

#include <lk/block.h>
#include <lk/types.h>

/* Persistent boot log: one small window on raw storage, written by the loader,
 * read back by the next boot or by a host decoder.
 *
 * WHERE THE WINDOW MAY LIVE: only on a partition that exists for this purpose.
 * Never on an existing vendor or system partition - those hold firmware state
 * and one stray write there can leave the device unbootable. The window is
 * 264 KiB: a dedicated "yukinolog" GPT entry, or the tail of userdata once that
 * has been carved on purpose, and nothing else.
 *
 * Layout (all little endian, offsets in bytes):
 *
 *   0     header 4096 B, magic "YUKLOG01"
 *   4096  slot 0
 *   4096 + n * 8192   slot n, 32 slots = 260 KiB total
 *
 * A slot is written whole: 32-byte slot head, then the text. The header is
 * updated last, so a power loss mid-write leaves the previous slot intact and
 * the header still pointing at it.
 */
#define LK_BOOTLOG_MAGIC "YUKLOG01"
#define LK_BOOTLOG_HEADER 4096U  /* one logical block: every offset below stays block aligned */
#define LK_BOOTLOG_SLOT 8192U
#define LK_BOOTLOG_SLOTS 32U
#define LK_BOOTLOG_BYTES (LK_BOOTLOG_HEADER + LK_BOOTLOG_SLOT * LK_BOOTLOG_SLOTS)
#define LK_BOOTLOG_TEXT (LK_BOOTLOG_SLOT - 32U)

#define LK_BOOTLOG_STATE_IDLE 0U
#define LK_BOOTLOG_STATE_BUSY 1U
#define LK_BOOTLOG_STATE_DONE 2U

/* tag values; a reader may filter on them. */
#define LK_BOOTLOG_TAG_LOADER 1U
#define LK_BOOTLOG_TAG_XNU 2U
#define LK_BOOTLOG_TAG_USB 3U

struct lk_bootlog_header {
    char magic[8];
    lk_u32 version;      /* 1 */
    lk_u32 header_bytes; /* 4096 */
    lk_u32 slot_bytes;   /* 8192 */
    lk_u32 slot_count;   /* 32 */
    lk_u32 next_slot;    /* where the next record goes */
    lk_u32 state;
    lk_u32 sequence;     /* increments every write */
    lk_u32 check;        /* over the fields above */
    char build[64];
    unsigned char reserved[LK_BOOTLOG_HEADER - 104];
};

struct lk_bootlog_slot_head {
    lk_u32 magic;   /* 'Y','S','L','T' */
    lk_u32 tag;
    lk_u32 length;
    lk_u32 sequence;
    lk_u32 check;   /* over tag/length/sequence and the text */
    lk_u32 state;
    lk_u32 reserved[2];
};

/* 32-bit FNV-1a; small, dependency-free and good enough to notice a torn slot. */
lk_u32 lk_bootlog_hash(const void *data, lk_u32 length);

/* Validate a header, so a reader never trusts a random block. */
int lk_bootlog_header_ok(const struct lk_bootlog_header *header);

/* Write one record at the next slot and advance the header. On success the
 * caller may boot anything: nothing is left half-written. */
int lk_bootlog_append(const struct lk_block *disk, lk_u64 partition_first,
                      const char *text, lk_u32 length, lk_u32 tag,
                      void *scratch, lk_u32 scratch_bytes,
                      struct lk_bootlog_header *header_out);

/* Read the newest complete record into `text` (NUL terminated, truncated to
 * capacity). Returns its length, or a negative block/format status. */
int lk_bootlog_latest(const struct lk_block *disk, lk_u64 partition_first,
                      char *text, lk_u32 capacity,
                      void *scratch, lk_u32 scratch_bytes);
