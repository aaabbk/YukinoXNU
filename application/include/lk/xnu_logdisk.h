#pragma once
#include <lk/types.h>

/* Persistent boot log inside the carved root partition's Log window.
 *
 * The loader writes this before any kernel exists, so a boot that dies during
 * the collection read still leaves a record on the disk — the ramoops window
 * and the panel both disappear with the reset, the partition does not.
 *
 * Format is the kernel's own (application/xnu/bootlog.c), so one reader
 * (输出/read-xnu-log.sh) serves both writers:
 *   0x0000  header 4096 B: "YXNBLOG1", version 1, cursor u64 at 16,
 *           capacity u32 at 24, full u32 at 28
 *   0x1000  text area: one 4 KiB block per line, padded with '\n'
 *
 * The kernel resets the header when it arms its own log, so these lines are
 * the record of a boot that never reached XNU; once XNU runs, its log replaces
 * them. That is the case this loader needs.
 */

/* 0 when the log window could not be armed (no partition, no write permission,
 * or the platform has no hook); the size in bytes otherwise. */
int lk_logdisk_arm(void);
/* Append one line: one 4 KiB block plus a header commit. Returns 0 on success,
 * -1 when not armed or the window is full, negative when the write failed. */
int lk_logdisk_line(const char *text);

/* 把一段文本写到 Log 窗口最后一个 4 KiB 块：给"上次死前快照"留一条不会被
 * 下一次启动覆盖的通道（窗口写满前，那块没人碰）。 */
int lk_logdisk_tail_text(const char *text, lk_u32 bytes);
/* Same one-line append with "<tag>=<decimal>" / "<tag>=0x<16 hex digits>".
 *
 * Only the loader build links the writer. Host-side consumers of the same
 * sources (build/check-xnu.c inspects the emitted kernel) and the kernel's
 * own copy of macho.c must still compile, so they get no-ops instead of a
 * symbol that does not exist there. */
#if defined(LK_XNU_LOGDISK)
int lk_logdisk_num(const char *tag, lk_u64 value);
int lk_logdisk_hex(const char *tag, lk_u64 value);
#else
static inline int lk_logdisk_num(const char *tag, lk_u64 value)
{
    (void)tag; (void)value;
    return -1;
}
static inline int lk_logdisk_hex(const char *tag, lk_u64 value)
{
    (void)tag; (void)value;
    return -1;
}
#endif

/* Platform hooks. arm() returns the window size once writes are enabled for
 * exactly that LBA range; write() takes a 4096-aligned offset inside it. */
int lk_platform_log_arm(void);
int lk_platform_log_write(lk_u64 offset, const void *data, lk_u32 bytes);
/* Optional: 1 = each block is followed by SYNCHRONIZE CACHE, 0 = the device's
 * write cache is off so the write alone is durable, -1 = no log. The record
 * has to say whether the flush was part of a slow read. */
int lk_platform_log_flush_mode(void);
/* Optional one-line platform note appended to the record right after the
 * header (link gear, partition geometry). 0 when the platform has none. */
const char *lk_platform_log_note(void);