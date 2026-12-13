/* Persistent loader log inside the root partition's Log window.
 *
 * The window is 33.55 MB of writable region declared by the root image
 * manifest (flags=2); the platform hook arms writes for exactly that range and
 * the loader appends one 4 KiB block per line, then commits the header. Same
 * layout as the kernel writer (application/xnu/bootlog.c), so the existing
 * reader serves both.
 *
 * Ordering matters: text block first, header last. A reset in between leaves a
 * block that the header does not count yet, which reads as "one line short",
 * never as a torn or half-valid log.
 */
/* The implementation always sees the real prototypes: the header degrades them
 * to no-ops for the builds that do not link this file (kernel copy, host
 * inspector), and defining the flag here keeps both views apart. */
#define LK_XNU_LOGDISK 1
#include <lk/xnu_logdisk.h>
#include <lk/memory.h>
#include <lk/log.h>

#define BOOTLOG_MAGIC_LEN 8U
#define BOOTLOG_BLOCK 4096U
#define BOOTLOG_MIN_BYTES (BOOTLOG_BLOCK * 4U)

static int log_armed, log_full;
static lk_u32 log_capacity;
static lk_u64 log_blocks_written;
static lk_u64 log_text_written;
static unsigned char log_block[BOOTLOG_BLOCK];
static unsigned char log_header[BOOTLOG_BLOCK];

static const char log_magic[BOOTLOG_MAGIC_LEN] = {'Y', 'X', 'N', 'B', 'L', 'O', 'G', '1'};

__attribute__((weak)) const char *lk_platform_log_note(void)
{
    return 0;
}

/* Platforms that do not say keep the historical behaviour: every block is
 * followed by SYNCHRONIZE CACHE. */
__attribute__((weak)) int lk_platform_log_flush_mode(void)
{
    return 1;
}

static void fill_header(void)
{
    memset(log_header, 0, sizeof(log_header));
    for (lk_u32 i = 0; i < BOOTLOG_MAGIC_LEN; ++i) log_header[i] = (unsigned char)log_magic[i];
    log_header[8] = 1; /* version */
    for (lk_u32 i = 0; i < 8; ++i) log_header[16 + i] = (unsigned char)(log_text_written >> (8 * i));
    for (lk_u32 i = 0; i < 4; ++i) log_header[24 + i] = (unsigned char)(log_capacity >> (8 * i));
    for (lk_u32 i = 0; i < 4; ++i) log_header[28 + i] = (unsigned char)(log_full ? 1 : 0);
    /* 32..39: how many whole 4 KiB blocks this boot has written. The loader
     * writes one line per block, so cursor/4096 is not the block count and the
     * reader used to show only the first line of a five-line log. The kernel
     * writer zeroes this field (its own header is memset), which is exactly
     * right: from the moment the kernel owns the log its blocks are the full
     * 4 KiB units cursor/4096 describes. */
    for (lk_u32 i = 0; i < 8; ++i) log_header[32 + i] = (unsigned char)(log_blocks_written >> (8 * i));
}

int lk_logdisk_arm(void)
{
    if (log_armed) return (int)log_capacity;
    int size = lk_platform_log_arm();
    if (size <= (int)(BOOTLOG_BLOCK + BOOTLOG_MIN_BYTES)) return 0;
    log_capacity = (lk_u32)size;
    log_blocks_written = 0;
    log_text_written = 0;
    log_full = 0;
    fill_header();
    if (lk_platform_log_write(0, log_header, BOOTLOG_BLOCK)) {
        log_capacity = 0;
        return 0;
    }
    log_armed = 1;
    return (int)log_capacity;
}

/* "<tag>=<decimal>" and "<tag>=0x<hex>" without printf: the record is the
 * only place a boot that dies before the kernel can explain itself. */
int lk_logdisk_num(const char *tag, lk_u64 value)
{
    char line[64];
    lk_u32 at = 0;
    for (lk_u32 i = 0; tag && tag[i] && at + 1 < sizeof(line); ++i) line[at++] = tag[i];
    if (at + 1 < sizeof(line)) line[at++] = '=';
    char digits[20];
    lk_u32 n = 0;
    if (!value) digits[n++] = '0';
    while (value && n < sizeof(digits)) { digits[n++] = (char)('0' + value % 10); value /= 10; }
    while (n && at + 1 < sizeof(line)) line[at++] = digits[--n];
    line[at] = 0;
    return lk_logdisk_line(line);
}

int lk_logdisk_hex(const char *tag, lk_u64 value)
{
    static const char hex[] = "0123456789abcdef";
    char line[64];
    lk_u32 at = 0;
    for (lk_u32 i = 0; tag && tag[i] && at + 1 < sizeof(line); ++i) line[at++] = tag[i];
    if (at + 2 < sizeof(line)) { line[at++] = '='; line[at++] = '0'; line[at++] = 'x'; }
    for (int shift = 60; shift >= 0; shift -= 4) {
        if (at + 1 >= sizeof(line)) break;
        line[at++] = hex[(value >> shift) & 15];
    }
    line[at] = 0;
    return lk_logdisk_line(line);
}

/* 把"上一版内核死前留在粘性槽第 30 页里的整页记录"写到 Log 窗口的**最后
 * 一个 4 KiB 块**。
 *
 * 为什么要单独找一块地方：内核从窗口开头往下写，下一次启动会把 LK 写的行
 * 全部盖掉；而这一块只有日志写满 32 MiB 才会被碰到，正常启动永远到不了。
 * 读取端按固定块号（header 块 + 窗口块数 - 1）dd 出来就能看到上一次死在哪
 * 一步——即使那次连一行都没来得及落盘。
 */
int lk_logdisk_tail_text(const char *text, lk_u32 bytes)
{
    if (!log_armed || !text || !bytes) return -1;
    if (log_capacity < 2 * BOOTLOG_BLOCK) return -1;
    if (bytes > BOOTLOG_BLOCK) bytes = BOOTLOG_BLOCK;
    memset(log_block, 0, sizeof(log_block));
    for (lk_u32 i = 0; i < bytes; ++i) log_block[i] = (unsigned char)text[i];
    const lk_u64 last = (lk_u64)(log_capacity - BOOTLOG_BLOCK);
    int error = lk_platform_log_write(last, log_block, BOOTLOG_BLOCK);
    /* 再写到倒数第三块：读取端两处都试，某一块被踩也还有一份。 */
    if (log_capacity >= 4 * BOOTLOG_BLOCK)
        (void)lk_platform_log_write(last - 2 * BOOTLOG_BLOCK, log_block, BOOTLOG_BLOCK);
    return error;
}

int lk_logdisk_line(const char *text)
{
    if (!log_armed || log_full) return -1;
    lk_u32 length = 0;
    while (text && text[length] && length + 2 < BOOTLOG_BLOCK) ++length;
    lk_u64 offset = (lk_u64)BOOTLOG_BLOCK + log_blocks_written * BOOTLOG_BLOCK;
    if (offset + BOOTLOG_BLOCK > log_capacity) {
        log_full = 1;
        return -1;
    }
    memset(log_block, 0, sizeof(log_block));
    for (lk_u32 i = 0; i < length; ++i) log_block[i] = (unsigned char)text[i];
    log_block[length] = '\n';
    if (lk_platform_log_write(offset, log_block, BOOTLOG_BLOCK)) return -2;
    ++log_blocks_written;
    log_text_written += length + 1;
    fill_header();
    if (lk_platform_log_write(0, log_header, BOOTLOG_BLOCK)) return -3;
    return 0;
}