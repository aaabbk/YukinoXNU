/* SPDX-License-Identifier: MIT
 * YukinoXNU 内核启动日志 → `xnu` 分区 Log 窗口（manifest flags=2, 32 MiB）。
 *
 * 结构（Log 窗口内）：
 *   0x0000  header 4096 B（"YXNBLOG1" + cursor + capacity，最后提交）
 *   0x1000  文本区，线性追加，每次按 4096 对齐落一个块；满了就置 full 并停
 *
 * 只从内核线程里落盘（可以睡眠），并且写入被 UFS 的 WRITE armed 限制在
 * Log 窗口内，物理上碰不到 OS/SystemOS/App/Data。
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <mach/kern_return.h>
#include <mach/clock_types.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <lk/xnu_bootlog.h>
#include <lk/xnu_storage.h>

#define BOOTLOG_RING_BYTES   (128 * 1024)
#define BOOTLOG_BLOCK        4096
#define BOOTLOG_HEADER_BYTES 4096
#define BOOTLOG_MIN_BYTES    (256 * 1024)
#define BOOTLOG_MAGIC        "YXNBLOG1"

/* bsd/libkern/libkern.h 的声明在本构建顺序里未必先被看到，显式再声明一次 */
extern int vsnprintf(char *buf, size_t length, const char *fmt, va_list ap);
extern void yukino_trace_log(const char *fmt, ...);

static char ring[BOOTLOG_RING_BYTES];
static volatile unsigned ring_head, ring_tail;      /* 单调计数，模 RING 取位置 */
static volatile int ring_busy;
static unsigned char staging[BOOTLOG_BLOCK];

static int log_started, log_full;
static unsigned log_bytes;                          /* Log 窗口总字节 */
static unsigned log_text_capacity;                  /* 文本区容量 */
static unsigned long long log_cursor;               /* 文本区物理位置（块对齐） */
static unsigned long long log_text_written;         /* 真实文本字节（写进 header 的 cursor） */
static thread_t log_thread;
/* 早期探测阶段（还没有内核线程可建）先关掉自动建线程 */
int yukino_bootlog_allow_thread = 1;

static void ring_append(const char *text, unsigned length)
{
    unsigned head, room, i;
    if (!text || !length) return;
    if (__atomic_exchange_n(&ring_busy, 1, __ATOMIC_ACQ_REL)) return;   /* 并发就丢，不阻塞 */
    head = ring_head;
    room = BOOTLOG_RING_BYTES - (head - ring_tail);
    if (length > room) length = room;
    for (i = 0; i < length; ++i) ring[(head + i) % BOOTLOG_RING_BYTES] = text[i];
    __atomic_store_n(&ring_head, head + length, __ATOMIC_RELEASE);
    __atomic_store_n(&ring_busy, 0, __ATOMIC_RELEASE);
}

/* ---- 可读轨迹行（yukino_trace_log）也进分区日志 ----
 *
 * 轨迹行原本只写粘性槽第 30 页：那一页复位后还在、菜单能画，但它只在内存
 * 里，盘上的 Log 窗口看不到。分区日志又要等本模块 start() 把窗口 arm 之后
 * 才存在，所以 arm 之前那几行（U0/U1、S1..S6、B no window）天然写不进去。
 *
 * 这里补两件事：
 *   1. 窗口还没 arm 时先把行攒起来（2 KiB 够几十行），arm 的那一刻补进环；
 *   2. arm 之后每行只进环；落盘交给安全点的显式 yukino_bootlog_flush()
 *      （探针末尾/画屏后/各 bootstrap 检查点）。
 *
 * 重入：flush 路径自己会发轨迹行（B hdr write fail / B verify）。那些行只
 * 进环、不再触发落盘，否则会在正在写的 flush 里再开一次块写。 */
static char trace_early[4096];
static unsigned trace_early_len;
static volatile int flush_busy;

int yukino_bootlog_trace(const char *text, unsigned length)
{
    if (!text || !length) return -1;
    if (!log_started) {
        /* 满了丢最旧的半页，和对面的粘性页同一套规矩：arm 之前最先写的
         * 是 PMAP_STEAL/KMEM/ZALLOC 那几百条 sN 轨迹，真正想留的 U0/U1、
         * S1..S6 反而在最末尾；"满了丢新行"会把它们整段挤掉（v98 就是这样
         * 丢了 U0/U1）。进程退出前的最后几行才是要看的。 */
        if (length > sizeof(trace_early)) length = sizeof(trace_early);
        if (trace_early_len + length > sizeof(trace_early)) {
            const unsigned keep = sizeof(trace_early) / 2;
            const unsigned drop = trace_early_len > keep ? trace_early_len - keep : 0;
            for (unsigned i = 0; i + drop < trace_early_len; ++i)
                trace_early[i] = trace_early[drop + i];
            trace_early_len -= drop;
            if (length > sizeof(trace_early) - trace_early_len)
                length = sizeof(trace_early) - trace_early_len;
        }
        for (unsigned i = 0; i < length; ++i)
            trace_early[trace_early_len + i] = text[i];
        trace_early_len += length;
        return EAGAIN;
    }
    /* 只进环，不落盘。
     *
     * v98 曾经在这里"每行都 flush"，结果内核在早期存储探针里停在 S11 之后：
     * 那一行是 flush 成功写下的，下一行的 flush 就再也没回来。v97（没有这个
     * flush）在同一个位置是活的，所以拿 UFS 的块写去打断探针自己的写序列
     * 就是嫌疑。落盘改由调用方在**安全点**显式做（探针末尾、画屏后、
     * kernel_bootstrap 的检查点），一次 flush 会把环里攒的多行一起写掉。 */
    ring_append(text, length);
    return 0;
}

static void trace_early_replay(void)
{
    if (!trace_early_len || !log_started) return;
    ring_append(trace_early, trace_early_len);
    trace_early_len = 0;
}


void yukino_bootlog_append(const char *text, unsigned length)
{
    ring_append(text, length);
}

int yukino_bootlog_vprintf(const char *fmt, va_list ap)
{
    char line[512];
    va_list copy;
    int length;
    if (!fmt) return 0;
    va_copy(copy, ap);
    length = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (length < 0) return length;
    if ((unsigned)length >= sizeof(line)) length = sizeof(line) - 1;
    ring_append(line, (unsigned)length);
    return length;
}

static int write_header(void)
{
    unsigned char header[BOOTLOG_HEADER_BYTES];
    unsigned i;
    memset(header, 0, sizeof(header));
    for (i = 0; i < 8; ++i) header[i] = (unsigned char)BOOTLOG_MAGIC[i];
    header[8] = 1;                                   /* version */
    for (i = 0; i < 8; ++i) {                        /* cursor = 真实文本字节 */
        header[16 + i] = (unsigned char)(log_text_written >> (i * 8));
    }
    for (i = 0; i < 4; ++i) {                        /* capacity */
        header[24 + i] = (unsigned char)(log_text_capacity >> (i * 8));
    }
    for (i = 0; i < 4; ++i) {                        /* 标志 */
        header[28 + i] = (unsigned char)(log_full ? 1 : 0);
    }
    return yukino_storage_log_write(0, header, BOOTLOG_HEADER_BYTES);
}

static int flush_pending_unlocked(int force)
{
    unsigned tail, head, pending;
    for (;;) {
        if (__atomic_exchange_n(&ring_busy, 1, __ATOMIC_ACQ_REL)) return EBUSY;
        tail = ring_tail;
        head = ring_head;
        pending = head - tail;
        if (pending == 0 || (!force && pending < BOOTLOG_BLOCK)) {
            __atomic_store_n(&ring_busy, 0, __ATOMIC_RELEASE);
            return 0;
        }
        if (log_cursor + BOOTLOG_BLOCK > log_text_capacity) {
            log_full = 1;
            __atomic_store_n(&ring_busy, 0, __ATOMIC_RELEASE);
            return ENOSPC;
        }
        memset(staging, 0, sizeof(staging));
        for (unsigned i = 0; i < BOOTLOG_BLOCK; ++i) {
            if (i >= pending) { staging[i] = '\n'; continue; }
            staging[i] = (unsigned char)ring[(tail + i) % BOOTLOG_RING_BYTES];
        }
        __atomic_store_n(&ring_busy, 0, __ATOMIC_RELEASE);
        if (yukino_storage_log_write(BOOTLOG_HEADER_BYTES + log_cursor,
                                     staging, BOOTLOG_BLOCK))
            return EIO;
        /* 物理位置按整块前进，但 header 里的 cursor 只记真实文本：
         * 读端按 cursor 截断，填充的换行永远不会被读到，日志文件就是紧凑的。 */
        log_text_written += (pending < BOOTLOG_BLOCK) ? pending : BOOTLOG_BLOCK;
        log_cursor += BOOTLOG_BLOCK;
        tail = (pending < BOOTLOG_BLOCK) ? head : tail + BOOTLOG_BLOCK;
        __atomic_store_n(&ring_tail, tail, __ATOMIC_RELEASE);
        write_header();                              /* 每块提交一次 cursor */
    }
}

/* 落盘是块设备写 + header 提交，不能有两个执行者同时进。
 *
 * 两个写者确实存在：刷盘线程（bsd_init 里 start_flusher 之后每 500 ms）和
 * bsd_init 每一步的显式 flush。没有这把锁时两边会各自看到同一段 pending、
 * 各写一遍 —— v102 的盘上就出现了重复的 `Bs bufinited`/`Bt vfsinit`/`Bu amfi`，
 * 同时 header 被两边交替写，cursor 落后于正文，读取脚本按 cursor 截断，于是
 * "后面的日志没了"。 */
static int flush_pending(int force)
{
    if (!log_started) return EAGAIN;
    if (__atomic_exchange_n(&flush_busy, 1, __ATOMIC_ACQ_REL)) return EBUSY;
    const int error = flush_pending_unlocked(force);
    __atomic_store_n(&flush_busy, 0, __ATOMIC_RELEASE);
    return error;
}

static void log_worker(void *parameter, wait_result_t result)
{
    (void)parameter;
    (void)result;
    for (;;) {
        flush_pending(1);
        /* 日志区写满之后仍然每 10 秒试一次（新 boot 会重置 cursor）。
         * 线程不退出：BSD 侧看不到 thread_terminate 的私有声明。
         *
         * 500 ms 而不是 2 s：落盘是"保留头、丢尾巴"的线性追加，卡死时
         * 最后一段还在内存环里就永远出不来了。周期越短，落盘的末尾离
         * 卡死点越近；代价只是慢速刷屏时多耗几块 4 KiB 的换行补白。 */
        assert_wait_timeout((event_t)&ring, THREAD_UNINT, log_full ? 10000 : 500,
                            1000 * NSEC_PER_USEC);
        thread_block(THREAD_CONTINUE_NULL);
    }
}

int yukino_bootlog_start(void)
{
    unsigned capacity = yukino_storage_log_bytes();
    if (log_started) return 0;
    if (!yukino_storage_log_ready() || capacity <= BOOTLOG_HEADER_BYTES + BOOTLOG_MIN_BYTES) {
        yukino_trace_log("B no window cap=%u ready=%d\n", capacity,
            yukino_storage_log_ready());
        return ENXIO;
    }
    log_bytes = capacity;
    log_text_capacity = capacity - BOOTLOG_HEADER_BYTES;
    log_text_capacity &= ~(unsigned)(BOOTLOG_BLOCK - 1);
    log_cursor = 0;
    log_text_written = 0;
    log_full = 0;
    log_started = 1;
    /* arm 之前攒下的轨迹行最先落进文本区：它们就是这次启动最早的那几行。 */
    trace_early_replay();
    if (write_header()) { log_started = 0; yukino_trace_log("B hdr write fail\n"); return EIO; }
    yukino_trace_log("B armed cap=%u\n", capacity);
    {
        extern int yukino_storage_log_verify(void);
        /* 立刻读回 header 块：0 = magic 对上了，-1 没 arm，-2 读失败，
         * -3 读回来 magiC 不对（写命令成功但没落地）。 */
        yukino_trace_log("B verify=%d\n", yukino_storage_log_verify());
    }
    flush_pending(1);
    if (yukino_bootlog_allow_thread) yukino_bootlog_start_flusher();
    printf("YukinoXNU: bootlog armed log_bytes=%u text=%u thread=%s\n",
           log_bytes, log_text_capacity, log_thread ? "yes" : "no");
    return 0;
}

int yukino_bootlog_start_flusher(void)
{
    if (!log_started || log_thread || !yukino_bootlog_allow_thread) return 0;
    kern_return_t result = kernel_thread_start(log_worker, NULL, &log_thread);
    if (result != KERN_SUCCESS) log_thread = NULL;   /* 没有线程也能靠主动 flush 落盘 */
    return 0;
}

int yukino_bootlog_flush(void)
{
    return flush_pending(1);
}

/* 高频输出路径（kext 日志）用的节流落盘。
 *
 * 为什么需要：Log 窗口 armed 之后，从 arm 到 bsd_init 之间没有刷盘线程
 * （早期探测把 allow_thread 关了，那时还建不了内核线程）。kext 启动正好
 * 全落在这段里，而它一死就是看门狗热复位——环里没落盘的内容全丢，盘上
 * 只剩探针那几行，看起来像"什么都没跑"。
 *
 * 为什么不每行都刷：一次 flush 是一个 4 KiB 块的写 + 刷缓存 + 读回校验，
 * kext 日志几千行会把启动拖成分钟级。每 4 行刷一次（或环里攒满一块），
 * 复位后最多丢 3 行，足够看清死在哪。 */
int yukino_bootlog_flush_throttled(void)
{
    static unsigned calls;
    if (!log_started) return EAGAIN;
    if (++calls < 4 && (unsigned)(ring_head - ring_tail) < BOOTLOG_BLOCK) return 0;
    calls = 0;
    return flush_pending(1);
}

int yukino_bootlog_ready(void)
{
    return log_started;
}

/* 给内核各阶段的检查点用：把一行格式化文本写进日志环。
 * 调用方负责在需要时 flush（我们每步都 flush，所以盘上最后一行就是卡死点）。 */
int yukino_bootlog_printf(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    int n;
    if (!fmt) return 0;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return n;
    if ((unsigned)n >= sizeof(line)) n = (int)sizeof(line) - 1;
    ring_append(line, (unsigned)n);
    return n;
}

unsigned yukino_bootlog_cursor(void)
{
    return log_cursor;
}