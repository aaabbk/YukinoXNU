/* XNU kernel collection delivered through the carved iOS root partition.
 *
 * A prelinked collection is tens of megabytes, far more than a boot image may
 * claim: the image front has to end before the stock vbmeta. The root image
 * built by work/ios-image/build-userdata.py therefore puts it at the first
 * megabyte of `xnu`, and this module reads it back in bounded chunks.
 *
 * Two containers are accepted, decided by the 16-byte header:
 *   "YKKU" — the YUKXNU01 container stored as-is; nothing to inflate.
 *   "YKKC" — the same container gzip-compressed (the earlier boot-tail image).
 * The uncompressed form is what the root image writes: the window is 134.22 MB
 * and the collection is 80.09 MB, so compression only adds a decode step and a
 * way to fail.
 *
 * Progress goes to the Log window (lk_logdisk_line), not to sticky slots: the
 * panel and the ramoops ring die with the reset, the partition does not.
 */
#include <lk/xnu_payload.h>
#include <lk/xnu_logdisk.h>
#include <lk/bootconfig.h>
#include <lk/xnu_embedded.h>
#include <lk/boot.h>
#include <lk/memory_map.h>
#include <lk/endian.h>
#include <lk/memory.h>
#include <lk/log.h>
#include <lk/platform.h>
#include <lk/cpu.h>
#include <lk/probe.h>

#define COLLECTION_MAGIC_GZIP 0x434b4b59U /* "YKKC", little endian */
#define COLLECTION_MAGIC_RAW 0x554b4b59U  /* "YKKU", little endian */
#define COLLECTION_VERSION 1U
#define COLLECTION_HEADER 16U
#define COLLECTION_MAX (160ULL * 1024 * 1024)
/* One DMA window per hook call: the UFS host's staging buffer is bounded by
 * LK_UFS_DMA_BYTES (about 1 MiB), so a larger request would bounce through it
 * anyway, only without bounds.
 *
 * Back to 1 MiB (2026-12-13, v89). v86 cut this to 256 KiB to put a pet
 * between two reads, but the per-command cost dominates: the v88 record shows
 * 1.66 s per MiB in 256 KiB pieces, i.e. four commands, and the 80 MB read
 * dies around 45 MB. v85 read the whole thing in 1 MiB commands (8 MiB
 * progress lines, `kc: read 8 … 80`, `kc: ok`). Fewer commands is the lever
 * that is actually attached to something. */
#define COLLECTION_CHUNK (1024ULL * 1024)
/* LENGTH is a TOPRGU register the kernel inherits and only ever reloads, so a
 * long window here has to be *exactly* representable. 180 s is not: it set
 * bits above the implemented field, and every image that wrote it died ~75 s
 * into the read while the same read completed on v85, which never touched the
 * register. Do not reintroduce a value wider than ~63 s (4095 units) without
 * reading back what the hardware kept. */
/* Reported sizes are decimal MB, the same unit the docs use. */
#define MB (1000ULL * 1000ULL)

/* 0 = the collection was handed over, 1 = no hook on this platform,
 * 2 = the window header could not be read, 3 = bad magic, 4 = implausible byte
 * count, 5 = no RAM for the stream, 6 = claim refused, 7 = a chunk read failed,
 * 8 = the stream is not a recognisable payload, 9 = no carved root partition.
 * The value travels into the boot arguments so the kernel log names it. */
/* Hidden: a default-visibility global lands in .got through the cross-unit
 * reference, and the loader's linker script forbids GOT entries (it has no
 * dynamic relocator). */
__attribute__((visibility("hidden"))) int lk_xnu_collection_status = 1;
/* An integer, not a char*: a pointer initialised with a string literal is an
 * R_AARCH64_ABS64 relocation, and check-image.py forbids absolute pointers
 * (the loader runs from a fixed physical base with no relocator). */
__attribute__((visibility("hidden"))) int lk_xnu_payload_source;

__attribute__((weak)) int lk_platform_xnu_collection_read(lk_u64 offset, void *out, lk_u32 bytes)
{
    (void)offset; (void)out; (void)bytes;
    return -1;
}

static lk_u32 kc_put(lk_u32 at, char *line, lk_u32 size, const char *text)
{
    for (lk_u32 i = 0; text && text[i] && at + 1 < size; ++i) line[at++] = text[i];
    return at;
}

static lk_u32 kc_put_dec(lk_u32 at, char *line, lk_u32 size, lk_u64 value)
{
    char digits[20];
    lk_u32 n = 0;
    if (!value) digits[n++] = '0';
    while (value && n < sizeof(digits)) { digits[n++] = (char)('0' + value % 10); value /= 10; }
    while (n && at + 1 < size) line[at++] = digits[--n];
    return at;
}

/* Boot-image presence probe, bounded to the window the live device tree says
 * the loader uses for the ramdisks. v91 swept 0x40000000..0x60000000 and reset
 * the SoC inside BL31-reserved (0x48800000): an access to secure memory is
 * routed to EL3, where the probe fault handler cannot take it. The reserved
 * map in the captured live.dts puts normal loader DRAM at
 * 0x52000000..0x70000000 (wifi-reserved ends at 0x51b00000, tee-reserved
 * starts at 0x70000000), so only that span is probed.
 *
 * The image is accepted only when the tail marker pack_v4 writes 4 KiB before
 * the end of the partition is also there; a stale copy from a previous boot
 * would carry the header but not this build's marker. */
#define BOOT_IMAGE_MARKER_OFF 0x03fff000ULL
#define BOOT_IMAGE_SCAN_STEP  0x10000ULL
#define BOOT_IMAGE_LOW        0x52000000ULL
#define BOOT_IMAGE_HIGH       0x70000000ULL

static int image_magic32(lk_u64 address, lk_u32 lo, lk_u32 hi)
{
    lk_u32 a = 0, b = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)address, &a)) return -1;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(address + 4), &b)) return -1;
    return a == lo && b == hi;
}

/* Returns the image address (0 = not found); *tail is set when the marker
 * matched at +0x3fff000. */
static lk_u64 boot_image_probe(lk_u64 initrd_start, lk_u64 initrd_end, int *tail)
{
    const lk_u32 tag_lo = 'A' | ('N' << 8) | ('D' << 16) | ('R' << 24);
    const lk_u32 tag_hi = 'O' | ('I' << 8) | ('D' << 16) | ('!' << 24);
    const lk_u32 mark_lo = 'Y' | ('K' << 8) | ('B' << 16) | ('O' << 24);
    const lk_u32 mark_hi = 'O' | ('T' << 8) | ('0' << 16) | ('1' << 24);
    lk_u64 windows[2][2];
    lk_u32 count = 0;
    /* Everything below the ramdisks, down to the end of wifi-reserved: the
     * loader's own buffers live in this span and nothing reserved sits in it. */
    if (initrd_start > BOOT_IMAGE_LOW) {
        windows[count][0] = BOOT_IMAGE_LOW;
        windows[count][1] = initrd_start;
        ++count;
    }
    if (initrd_end && initrd_end < BOOT_IMAGE_HIGH) {
        windows[count][0] = initrd_end;
        windows[count][1] = BOOT_IMAGE_HIGH;
        ++count;
    }
    lk_u64 first = 0;
    for (lk_u32 w = 0; w < count; ++w) {
        lk_u64 at = windows[w][0] & ~(BOOT_IMAGE_SCAN_STEP - 1);
        if (at < BOOT_IMAGE_LOW) at = BOOT_IMAGE_LOW;
        for (; at + 8 < windows[w][1] && at < BOOT_IMAGE_HIGH; at += BOOT_IMAGE_SCAN_STEP) {
            if (image_magic32(at, tag_lo, tag_hi) != 1) continue;
            if (!first) first = at;
            /* The tail must lie inside the same non-secure span, or the check
             * itself would read into tee-reserved. */
            if (at + BOOT_IMAGE_MARKER_OFF + 8 > BOOT_IMAGE_HIGH) continue;
            if (image_magic32(at + BOOT_IMAGE_MARKER_OFF, mark_lo, mark_hi) == 1) {
                *tail = 1;
                return at;
            }
        }
    }
    *tail = 0;
    return first;
}

/* "kc <tag> <number>" into the persistent loader log. */
static void kc_log(lk_u32 slot, const char *tag, lk_u64 value)
{
    char line[80];
    lk_u32 at = kc_put(0, line, sizeof(line), "kc: ");
    at = kc_put(at, line, sizeof(line), tag);
    at = kc_put(at, line, sizeof(line), " ");
    at = kc_put_dec(at, line, sizeof(line), value);
    line[at] = 0;
    lk_logdisk_line(line);
    (void)slot;
}

static void kc_log_word(const char *tag)
{
    char line[80];
    lk_u32 at = kc_put(0, line, sizeof(line), "kc: ");
    at = kc_put(at, line, sizeof(line), tag);
    line[at] = 0;
    lk_logdisk_line(line);
}

struct lk_memory_range lk_xnu_collection_payload(struct lk_memory_map *map)
{
    if (!map) return (struct lk_memory_range){0};
    /* Arm the persistent loader log first: if the read below kills the
     * loader, "begin" is the one line that proves it got this far. */
    (void)lk_logdisk_arm();
    kc_log_word("begin");
    /* Embedded collection first. The boot image carries the prelink container
     * (LZMA, ~16 MB) behind the loader's own image, so it is inflated from RAM
     * instead of read from the xnu partition at 0.6 MB/s. The storage path
     * below stays as the fallback for images built without the trailer. */
    {
        struct lk_embedded_collection embedded;
        if (!lk_embedded_collection_find(&embedded)) {
            struct lk_memory_range range;
            const int status = lk_embedded_collection_inflate(&embedded, map, &range);
            kc_log(0, "emb_raw", embedded.raw);
            kc_log(0, "emb_gz", embedded.compressed);
            kc_log(0, "emb_st", (lk_u64)(status < 0 ? -status : 0));
            if (!status) {
                const unsigned char *head = (const unsigned char *)(lk_uptr)range.base;
                const lk_u32 magic = lk_read_le32(head);
                const lk_u64 bytes = lk_read_le64(head + 8);
                if ((magic == COLLECTION_MAGIC_RAW || magic == COLLECTION_MAGIC_GZIP) &&
                    lk_read_le32(head + 4) == COLLECTION_VERSION && bytes == range.size) {
                    lk_xnu_collection_status = 0;
                    kc_log(0, "emb", range.base);
                    kc_log(0, "ok", bytes);
                    lk_puts("YukinoXNU: embedded collection ");
                    lk_putdec(bytes / MB);
                    lk_puts(" MB at ");
                    lk_puthex(range.base);
                    lk_puts("\n");
                    return range;
                }
                kc_log(0, "emb_bad", magic);
            }
            lk_puts("YukinoXNU: embedded collection unusable; falling back to storage\n");
        }
    }
    {
        /* Link gear and partition geometry belong to the same record: an
         * 80 MB read that ends in seconds has to name the gear it ran at. */
        const char *note = lk_platform_log_note();
        if (note) lk_logdisk_line(note);
    }
    unsigned char head[COLLECTION_HEADER];
    lk_xnu_collection_status = 2;
    int read = lk_platform_xnu_collection_read(0, head, sizeof(head));
    if (read) {
        lk_xnu_collection_status = read == -3 ? 9 : 2;
        kc_log(0, "nohdr", (lk_u64)(read < 0 ? -read : read));
        lk_puts("YukinoXNU: kernel collection header unreadable\n");
        return (struct lk_memory_range){0};
    }
    lk_u32 magic = lk_read_le32(head);
    lk_xnu_collection_status = 3;
    if ((magic != COLLECTION_MAGIC_GZIP && magic != COLLECTION_MAGIC_RAW) ||
        lk_read_le32(head + 4) != COLLECTION_VERSION) {
        kc_log(0, "badmagic", magic);
        lk_puts("YukinoXNU: kernel collection header is unknown\n");
        return (struct lk_memory_range){0};
    }
    lk_u64 bytes = lk_read_le64(head + 8);
    lk_xnu_collection_status = 4;
    if (bytes < 32 || bytes > COLLECTION_MAX) {
        kc_log(0, "badlen", bytes);
        lk_puts("YukinoXNU: kernel collection length is implausible\n");
        return (struct lk_memory_range){0};
    }
    kc_log(0, "len", bytes);
    lk_u64 claim = (bytes + 0xffff) & ~0xffffULL;
    lk_u64 base = 0;
    /* Keep the stream out of the decode window (0x40000000..0x4c000000, which
     * the inflate pass maps with caches on) and clear of the live initrd that
     * sits just above it. A cached view of a DMA-written buffer is exactly the
     * aliasing this loader avoids everywhere else. */
    lk_xnu_collection_status = 5;
    if (lk_memory_find(map, claim, 0x10000, 0x60000000ULL, 0xc0000000ULL, &base)) {
        kc_log(0, "noram", claim / MB);
        lk_puts("YukinoXNU: kernel collection memory unavailable\n");
        return (struct lk_memory_range){0};
    }
    lk_xnu_collection_status = 6;
    if (lk_memory_claim(map, (struct lk_memory_range){base, claim})) {
        kc_log(0, "noclaim", claim / MB);
        lk_puts("YukinoXNU: kernel collection memory refused\n");
        return (struct lk_memory_range){0};
    }
    unsigned char *stage = (unsigned char *)(lk_uptr)base;
    /* Split the boot's timeline: everything before this point is the UFS probe
     * and the menu, and it is not free (the probe runs at the same 0.6 MB/s). */
    kc_log(0, "up_begin", lk_boot_uptime_ms());
    /* The absolute window, not just its size: if the read keeps dying at a
     * moving offset (0, 32, 45 MB), the question is whether the *address* is
     * the same one every time. A base that moves with it points at the
     * allocator; a fixed absolute address points at a region the SoC refuses
     * to have written and resets the chip for. */
    (void)lk_logdisk_hex("kc: base", base);
    (void)lk_logdisk_hex("kc: claim", claim);
    (void)lk_logdisk_hex("kc: fdt", lk_boot_status.args[0]);
    (void)lk_logdisk_hex("kc: initrd", lk_boot_status.initrd_start);
    (void)lk_logdisk_hex("kc: initrd_end", lk_boot_status.initrd_end);
    {
        int tail = 0;
        lk_u64 image = boot_image_probe(lk_boot_status.initrd_start,
                                        lk_boot_status.initrd_end, &tail);
        (void)lk_logdisk_hex("kc: img", image);
        kc_log(0, "img_tail", (lk_u64)tail);
    }
    /* Where the read sits on the boot's timeline: a reset at a fixed point in
     * the read and a reset at a fixed point in the boot look the same from the
     * read's own timestamps alone. */
    kc_log(0, "up", lk_boot_uptime_ms());
    lk_platform_ufs_log_link();
    const lk_u64 read_start = lk_cpu_ticks();
    lk_u64 reported = 0;
    const lk_u64 total_mb = (bytes + MB - 1) / MB;
    /* v85 read the whole collection with the menu's 20 s window and a pet per
     * chunk; every version since v86 also wrote LENGTH = 180 s first, and every
     * one of those died ~75 s into the read. LENGTH is a small field: 180 s
     * sets bits above it, and clearing the enable bit (v90/v93) did not stop
     * the reset, which is what a dirty configuration word would look like.
     * Put the window back to a value the field really holds and let the pets
     * keep it alive; a chunk that stalls for 20 s now hands the log back to the
     * next boot instead of hanging. */
    {
        lk_u32 mode = 0;
        if (!lk_platform_watchdog_mode(&mode)) kc_log(0, "wdt_mode", (lk_u64)mode);
    }
    (void)lk_platform_watchdog_arm();
    {
        lk_u32 raw = 0;
        if (!lk_platform_watchdog_length(&raw)) {
            kc_log(0, "wdt", (lk_u64)raw);
            kc_log(0, "wdt_s", (lk_u64)((raw >> 5) / 64U));
        }
        /* Why this boot started, from the bootloader's bootconfig: it is the
         * only account of the previous reset that outlives the DRAM slots. */
        const char *why = lk_bootconfig_reason();
        if (why && why[0]) {
            char line[64];
            lk_u32 at = kc_put(0, line, sizeof(line), "kc: rst ");
            at = kc_put(at, line, sizeof(line), why);
            line[at] = 0;
            lk_logdisk_line(line);
        }
        /* 1 = the writer flushes after every block, 0 = the device cache is
         * off and the write alone is durable. It decides whether a slow MiB is
         * the read or the log, so it belongs in the record. */
        {
            int flush_mode = lk_platform_log_flush_mode();
            if (flush_mode >= 0) kc_log(0, "flush", (lk_u64)flush_mode);
        }
    }
    lk_u64 logged_mb = 0;
    /* Split the per-MiB cost in two: the read calls and the log line. Without
     * the split, "1.66 s per MiB" is consistent with both a slow link and a
     * SYNCHRONIZE CACHE per line, and the two have opposite fixes. */
    lk_u64 bucket_read_us = 0, bucket_log_us = 0;
    const lk_u32 ticks_hz = lk_cpu_counter_frequency();
    for (lk_u64 at = 0; at < bytes; ) {
        lk_u32 chunk = (lk_u32)((bytes - at) > COLLECTION_CHUNK
                                ? COLLECTION_CHUNK : (bytes - at));
        /* Log the offset *and* the elapsed time *before* reading it. The last
         * line on disk is then the chunk that stalled rather than the last one
         * that finished: with the old 16 MiB cadence a reset at 33 MB left
         * "read 32" as the only clue, and a window that wide hides the whole
         * stall. Offset plus time separates the two remaining causes - the
         * watchdog expiring at a fixed time, or one read never completing at a
         * fixed address. */
        if (at / MB >= logged_mb) {
            char line[96];
            lk_u64 log_start = lk_cpu_ticks();
            logged_mb = at / MB + 1;
            lk_u32 n = kc_put(0, line, sizeof(line), "kc: read ");
            n = kc_put_dec(n, line, sizeof(line), at / MB);
            n = kc_put(n, line, sizeof(line), " t ");
            n = kc_put_dec(n, line, sizeof(line),
                lk_cpu_ticks_to_us(lk_cpu_ticks() - read_start, ticks_hz) / 1000U);
            /* r/l describe the MiB that just finished, not this one. */
            n = kc_put(n, line, sizeof(line), " r ");
            n = kc_put_dec(n, line, sizeof(line), bucket_read_us / 1000U);
            n = kc_put(n, line, sizeof(line), " l ");
            n = kc_put_dec(n, line, sizeof(line), bucket_log_us / 1000U);
            /* Last command's retry count and overall status: a slow link and a
             * link that keeps retrying produce the same milliseconds. */
            lk_u32 ocs = 0, status = 0, retries = 0;
            if (!lk_platform_ufs_command_stats(&ocs, &status, &retries, 0)) {
                n = kc_put(n, line, sizeof(line), " x ");
                n = kc_put_dec(n, line, sizeof(line), retries);
                n = kc_put(n, line, sizeof(line), " e ");
                n = kc_put_dec(n, line, sizeof(line), ocs);
            }
            line[n] = 0;
            lk_logdisk_line(line);
            bucket_read_us = 0;
            bucket_log_us = lk_cpu_ticks_to_us(lk_cpu_ticks() - log_start, ticks_hz);
        }
        /* Reload before the read as well as after it: the panel is not pushed
         * while this loop runs, so a chunk that starts late must not spend the
         * remainder of the previous chunk's budget. */
        lk_u64 read_begin = lk_cpu_ticks();
        lk_platform_watchdog_pet();
        int error = lk_platform_xnu_collection_read(COLLECTION_HEADER + at,
            stage + at, chunk);
        bucket_read_us += lk_cpu_ticks_to_us(lk_cpu_ticks() - read_begin, ticks_hz);
        if (error) {
            lk_xnu_collection_status = 7;
            kc_log(0, "readfail", at / MB);
            /* The status separates "the device answered with an error" from
             * "the command never completed"; after a reset wiped the screen the
             * number is the only thing that still tells them apart. */
            kc_log(0, "readerr", (lk_u64)(lk_u32)(error < 0 ? -error : error));
            lk_puts("YukinoXNU: kernel collection read failed at ");
            lk_putdec(at / MB);
            lk_puts(" MB\n");
            return (struct lk_memory_range){0};
        }
        at += chunk;
        lk_platform_watchdog_pet();
        /* The panel stays on a 16 MiB cadence: pushing a frame per MiB costs
         * more than the write, and the screen is not the durable record. */
        if (at - reported >= 16ULL * MB || at == bytes) {
            reported = at;
            lk_puts("YukinoXNU: kernel collection ");
            lk_putdec(at / MB);
            lk_puts("/");
            lk_putdec(total_mb);
            lk_puts(" MB\n");
        }
    }
    /* The read is over: put the counter back so a hang in the preparation that
     * follows still resets into a readable log. */
    (void)lk_platform_watchdog_arm();
    lk_xnu_collection_status = 8;
    if (magic == COLLECTION_MAGIC_GZIP) {
        if (stage[0] != 0x1f || stage[1] != 0x8b || stage[2] != 8) {
            kc_log(0, "notgzip", stage[0]);
            lk_puts("YukinoXNU: kernel collection is not a gzip stream\n");
            return (struct lk_memory_range){0};
        }
    } else {
        /* The raw form is the YUKXNU01 container itself; prepare.c parses it
         * directly and no decode window is involved. */
        if (stage[0] != 'Y' || stage[1] != 'U' || stage[2] != 'K' || stage[3] != 'X') {
            kc_log(0, "notcont", stage[0]);
            lk_puts("YukinoXNU: kernel collection is not a YUKXNU01 container\n");
            return (struct lk_memory_range){0};
        }
    }
    lk_xnu_collection_status = 0;
    kc_log(0, "ok", bytes);
    /* What the window really holds: the container's kernel header, read back
     * from the same bytes the loader is about to hand over. If the kernel
     * later reports a different header address, this line says which image
     * the loader actually delivered. */
    {
        lk_u64 koff = lk_read_le64(stage + 24);
        lk_u64 klen = lk_read_le64(stage + 32);
        kc_log(0, "kern off", koff);
        kc_log(0, "kern len", klen);
        if (klen >= 32 && koff <= bytes && bytes - koff >= 32) {
            const unsigned char *mh = stage + koff;
            lk_logdisk_hex("kc: mh magic", lk_read_le32(mh));
            lk_logdisk_num("kc: mh type", lk_read_le32(mh + 12));
            lk_logdisk_hex("kc: mh flags", lk_read_le32(mh + 24));
            lk_logdisk_hex("kc: mh text", lk_read_le64(mh + 32 + 24));
        }
    }
    {
        /* CNTFRQ is the FDT's counter frequency, never a guessed CPU clock:
         * bytes per microsecond is decimal MB/s. */
        lk_u64 us = lk_cpu_ticks_to_us(lk_cpu_ticks() - read_start, lk_cpu_counter_frequency());
        kc_log(0, "us", us);
        kc_log(0, "mbps", us ? bytes / us : 0);
        lk_puts("YukinoXNU: kernel collection ");
        lk_putdec(us ? bytes / us : 0);
        lk_puts(" MB/s in ");
        lk_putdec(us / 1000);
        lk_puts(" ms\n");
    }
    lk_puts("YukinoXNU: kernel collection bytes=");
    lk_putdec(bytes);
    lk_puts("\n");
    return (struct lk_memory_range){base, bytes};
}