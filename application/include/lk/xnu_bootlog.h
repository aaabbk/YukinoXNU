/* SPDX-License-Identifier: MIT
 * YukinoXNU 内核启动日志 → `xnu` 分区 Log 窗口。
 *
 * 为什么在 Log 窗口里：那个 32 MiB 是 manifest 里 flags=2 的可写窗口，
 * 刷写时是 DONT_CARE（不会被根镜像覆盖），掉电/复位后内容还在，
 * 所以 XNU 早期日志可以事后从安卓侧 dd 出来看，不依赖 UART。
 *
 * 写入被限制在 Log 窗口内（UFS 的 WRITE 只对这一段 armed），碰不到
 * OS/SystemOS/App/Data 任何一个字节。
 */
#ifndef LK_XNU_BOOTLOG_H
#define LK_XNU_BOOTLOG_H

#include <stdarg.h>

/* 追加一段文本（满了丢新行，绝不阻塞） */
void yukino_bootlog_append(const char *text, unsigned length);

/* printf 钩子入口：格式化一行后追加 */
int yukino_bootlog_vprintf(const char *fmt, va_list ap);

/* Log 窗口可写之后调用：把环里的内容立刻落盘 */
int yukino_bootlog_start(void);

/* 安全点主动落盘（挂载前后 / panic 前） */
int yukino_bootlog_flush(void);

/* 可读轨迹行（内核 yukino_trace_log）进同一个窗口：arm 之前暂存，arm 之后
 * 每行追加并落盘。返回 0 落盘成功，EAGAIN 还没 arm（已暂存），EBUSY 正在
 * 落盘中（已进环，不重入写盘）。 */
int yukino_bootlog_trace(const char *text, unsigned length);

/* 高频输出路径（kext 日志）用：攒够几行或一块就落盘，复位最多丢 3 行 */
int yukino_bootlog_flush_throttled(void);

/* 是否已经落过盘（诊断用） */
int yukino_bootlog_ready(void);

/* v117：这次启动到现在进环失败（抢锁超时/环满）被丢掉了多少行/字节。
 * 正常应当一直是 0；非 0 说明日志缺行，header 里 +36/+40 也有同一份值。 */
unsigned yukino_bootlog_drops(void);
unsigned yukino_bootlog_drop_bytes(void);

/* v117：把 arm 时的 32 KiB 兜底环换成 kernel_map 分配的大环。
 * 必须在 spllo() 之后调用（第一遍探针中断还关着，不能等页）。 */
int yukino_bootlog_grow(unsigned bytes);

/* 线程可延迟启动：早期探测时先关，等 BSD 起来再开 */
int yukino_bootlog_start_flusher(void);
extern int yukino_bootlog_allow_thread;

#endif /* LK_XNU_BOOTLOG_H */