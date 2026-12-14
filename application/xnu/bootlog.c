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
#include <mach/vm_statistics.h> /* VM_KERN_MEMORY_LOG：kmem_alloc 的 VM tag */
#include <vm/vm_kern_xnu.h>   /* 内核版 kmem_alloc(KMA_*) / kernel_map：日志环运行时分配 */
#include <libkern/libkern.h>
#include <lk/xnu_bootlog.h>
#include <lk/xnu_storage.h>

/* v117/v118：环从 128 KiB 提到 1 MiB，而且**从 kernel_map 动态分配**，不占
 * __bss。两个原因：
 *   1) 预链接布局：stock kernelcache 的保留段放在固定虚拟地址，原生内核
 *      __DATA 的尺寸按 Mach-O 段走；静态 BSS 一长 1 MiB，XnuPrelink 立刻
 *      报 "Native __DATA overlaps a retained segment"（v117 第一版实测）。
 *      动态分配不动任何段尺寸，静态只留 32 KiB 兜底。
 *   2) 第一次 arm 在 spllo() 之前（中断还关着），此时不能做可能等页的
 *      kmem_alloc；所以 arm 用 32 KiB 静态环，第二次探针（spllo 之后、
 *      PE_init_iokit 之前）再 yukino_bootlog_grow() 换成 1 MiB 环。 */
#define BOOTLOG_RING_TARGET  (1024 * 1024)   /* 目标环大小（2 的幂） */
#define BOOTLOG_RING_FLOOR   (64 * 1024)     /* 分配失败时逐级减半的下限 */
#define BOOTLOG_RING_STATIC  (32 * 1024)     /* 兜底静态环（进 __bss） */
#define BOOTLOG_BLOCK        4096
#define BOOTLOG_HEADER_BYTES 4096
#define BOOTLOG_MIN_BYTES    (256 * 1024)
#define BOOTLOG_MAGIC        "YXNBLOG1"

/* v2：每个块自带 magic/序号/长度/CRC，写端不再依赖"header 里再提交一次 cursor"。
 * 读端按块扫描就能重建日志：正文自己证明自己，最后一块坏了最多丢一块。
 *   +0  "YXBLK1\0\0"   magic（8 B）
 *   +8  u32 seq        本窗口内单调序号
 *   +12 u16 text_len   本块真实文本长度
 *   +14 u16 crc16      text_len 字节的 CRC-16/CCITT
 *   +16 文本
 * v1 的纯文本块仍然可能出现在窗口里（LK 写的那段、上一次启动的旧格式），
 * 读端在没有 v2 块时回落到旧解析。 */
#define BOOTLOG_FRAME_MAGIC  "YXBLK1"
#define BOOTLOG_FRAME_HEAD   16U
#define BOOTLOG_FRAME_TEXT   (BOOTLOG_BLOCK - BOOTLOG_FRAME_HEAD)
static unsigned log_frame_seq;
/* v120：帧 seq 的高 16 位是本次启动的 boot tag（cntpct 低位混出来）。
 * 读端看到 seq 不再 +1 就停 —— 上一次启动留在窗口里的旧帧 seq 高 16 位
 * 不同，不会再被拼进本次日志（v119 就是这么误读的）。 */
static unsigned log_boot_tag;
static unsigned log_frame_count;
#define BOOTLOG_SEQ(tag, count) ((((tag) & 0xffffu) << 16) | ((count) & 0xffffu))

/* bsd/libkern/libkern.h 的声明在本构建顺序里未必先被看到，显式再声明一次 */
extern int vsnprintf(char *buf, size_t length, const char *fmt, va_list ap);
extern void yukino_trace_log(const char *fmt, ...);

/* 前向：printf 镜像/检查点路径丢行时会补一次落盘再重试（定义在下面）。 */
static int flush_pending(int force);

static char ring_static[BOOTLOG_RING_STATIC];
static char *ring = ring_static;                    /* 正常指向 kmem_alloc 的 1 MiB */
static unsigned ring_bytes = BOOTLOG_RING_STATIC;
static unsigned ring_mask = BOOTLOG_RING_STATIC - 1;
static volatile unsigned ring_head, ring_tail;      /* 单调计数，模 RING 取位置 */
static volatile int ring_busy;
static unsigned char staging[BOOTLOG_BLOCK];
/* v117：环容量从 128 KiB 提到 1 MiB，并且**不再默默丢行**。
 *
 * v115 的日志里 `YV image` 在、同一函数里的报错在，偏偏 `YV enter start` /
 * `YV enter validate` / `YV validate` 三行一个字都没有 —— 那三行是
 * `yukino_bootlog_printf()` 在 kext 启动路径里打的，和报错行只隔几十微秒。
 * 旧 ring_append() 用一次 exchange 抢锁，抢不到**整行丢掉**；kext 阶段
 * printf 镜像（vprintf 钩子）和显式检查点打印会并发进环，抢不到锁的行就
 * 这样消失了，而且环满时还会截半行。现在：
 *   1) 环 1 MiB（kext 阶段两三次落盘之间的量远小于此）；
 *   2) 抢锁先自旋（临界区只是一次 ≤512 B 拷贝），拿不到才记账丢行；
 *   3) 放不下就整行丢（绝不写半行），丢了多少记进 ring_drop_*，写进 header；
 *   4) 显式打印路径丢行时会先 flush 再重试一次（见 yukino_bootlog_printf）。 */
static volatile unsigned ring_drop_lines, ring_drop_bytes;

static int ring_lock(void)
{
    /* 20000 次 yield 大致是几百微秒到 1 ms：真正的持锁者只在做一次小块
     * 拷贝（或落盘前把环拷进 staging），正常一两次就能拿到。这里必须有
     * 上界：中断上下文也会进环，若抢锁者恰好在同一个 CPU 上被打断，无限
     * 自旋会把整机挂死。 */
    for (unsigned i = 0; i < 20000; ++i) {
        if (!__atomic_exchange_n(&ring_busy, 1, __ATOMIC_ACQ_REL)) return 0;
        __asm__ volatile("yield");
    }
    return -1;
}

static void ring_unlock(void)
{
    __atomic_store_n(&ring_busy, 0, __ATOMIC_RELEASE);
}

static void ring_count_drop(unsigned length)
{
    __atomic_fetch_add(&ring_drop_lines, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&ring_drop_bytes, length, __ATOMIC_RELAXED);
}

/* 返回 0 = 整行进环；-1 = 这一行丢了（已记账，调用方可以 flush 后重试）。 */
static int ring_append(const char *text, unsigned length)
{
    unsigned head, room, i;
    if (!text || !length) return 0;
    if (ring_lock()) { ring_count_drop(length); return -1; }
    head = ring_head;
    room = ring_bytes - (head - ring_tail);
    if (length > room) {
        /* 整行丢。只写 room 个字节会把这一行和下一行粘在一起，读日志时
         * 看起来像内核打错了字，比缺一行更难判。 */
        ring_unlock();
        ring_count_drop(length);
        return -1;
    }
    for (i = 0; i < length; ++i) ring[(head + i) & ring_mask] = text[i];
    __atomic_store_n(&ring_head, head + length, __ATOMIC_RELEASE);
    ring_unlock();
    return 0;
}
static int log_started, log_full;
static unsigned log_bytes;                          /* Log 窗口总字节 */
static unsigned log_text_capacity;                  /* 文本区容量 */
static unsigned long long log_cursor;               /* 文本区物理位置（块对齐） */
static unsigned long long log_text_written;         /* 真实文本字节（写进 header 的 cursor） */
static thread_t log_thread;
/* 早期探测阶段（还没有内核线程可建）先关掉自动建线程 */
int yukino_bootlog_allow_thread = 1;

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
    if (ring_append(line, (unsigned)length) && log_started) {
        /* 丢行时补一次落盘再重试：这条是 printf 镜像路径（所有内核打印都
         * 从这里进环），kext 阶段的报错行不能因为抢锁失败就消失。 */
        (void)flush_pending(1);
        (void)ring_append(line, (unsigned)length);
    }
    return length;
}

static unsigned bootlog_crc16(const unsigned char *data, unsigned length)
{
    unsigned crc = 0xffff;
    for (unsigned i = 0; i < length; ++i) {
        crc ^= (unsigned)data[i] << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1);
        crc &= 0xffff;
    }
    return crc;
}

static int write_header(void)
{
    unsigned char header[BOOTLOG_HEADER_BYTES];
    unsigned i;
    memset(header, 0, sizeof(header));
    for (i = 0; i < 8; ++i) header[i] = (unsigned char)BOOTLOG_MAGIC[i];
    header[8] = 2;                                   /* version: 块自带帧头 */
    for (i = 0; i < 8; ++i) {                        /* cursor = 真实文本字节 */
        header[16 + i] = (unsigned char)(log_text_written >> (i * 8));
    }
    for (i = 0; i < 4; ++i) {                        /* capacity */
        header[24 + i] = (unsigned char)(log_text_capacity >> (i * 8));
    }
    for (i = 0; i < 4; ++i) {                        /* 标志 */
        header[28 + i] = (unsigned char)(log_full ? 1 : 0);
    }
    for (i = 0; i < 4; ++i) {                        /* 丢行计数（v117） */
        header[36 + i] = (unsigned char)(ring_drop_lines >> (i * 8));
    }
    for (i = 0; i < 4; ++i) {                        /* 丢掉的字节数（v117） */
        header[40 + i] = (unsigned char)(ring_drop_bytes >> (i * 8));
    }
    return yukino_storage_log_write(0, header, BOOTLOG_HEADER_BYTES);
}

static int flush_pending_unlocked(int force)
{
    unsigned tail, head, pending;
    int result = 0;
    int header_dirty = 0;
    for (;;) {
        if (ring_lock()) return EBUSY;
        tail = ring_tail;
        head = ring_head;
        pending = head - tail;
        if (pending == 0 || (!force && pending < BOOTLOG_FRAME_TEXT)) {
            ring_unlock();
            break;
        }
        if (log_cursor + BOOTLOG_BLOCK > log_text_capacity) {
            log_full = 1;
            ring_unlock();
            header_dirty = 1;
            result = ENOSPC;
            break;
        }
        const unsigned text = pending < BOOTLOG_FRAME_TEXT ? pending : BOOTLOG_FRAME_TEXT;
        memset(staging, 0, sizeof(staging));
        for (unsigned i = 0; i < sizeof(BOOTLOG_FRAME_MAGIC) - 1 && i < BOOTLOG_FRAME_HEAD; ++i)
            staging[i] = (unsigned char)BOOTLOG_FRAME_MAGIC[i];
        const unsigned frame_seq = BOOTLOG_SEQ(log_boot_tag, log_frame_count);
        staging[8]  = (unsigned char)(frame_seq);
        staging[9]  = (unsigned char)(frame_seq >> 8);
        staging[10] = (unsigned char)(frame_seq >> 16);
        staging[11] = (unsigned char)(frame_seq >> 24);
        staging[12] = (unsigned char)(text & 0xff);
        staging[13] = (unsigned char)(text >> 8);
        for (unsigned i = 0; i < text; ++i)
            staging[BOOTLOG_FRAME_HEAD + i] = (unsigned char)ring[(tail + i) & ring_mask];
        const unsigned crc = bootlog_crc16(staging + BOOTLOG_FRAME_HEAD, text);
        staging[14] = (unsigned char)(crc & 0xff);
        staging[15] = (unsigned char)(crc >> 8);
        ring_unlock();
        if (yukino_storage_log_write(BOOTLOG_HEADER_BYTES + log_cursor,
                                     staging, BOOTLOG_BLOCK)) {
            result = EIO;
            break;
        }
        /* header 里的 cursor 仍按"真实文本字节"更新，但它只是提示：
         * 读端按块扫描，正文 + seq + crc 已经足以重建。 */
        log_text_written += text;
        log_cursor += BOOTLOG_BLOCK;
        tail += text;
        __atomic_store_n(&ring_tail, tail, __ATOMIC_RELEASE);
        ++log_frame_count;
        header_dirty = 1;
    }
    /* v117：header 一次 flush 只提交一次，不再每写一块就多写一个 4 KiB 块
     * （每块写要 preflush + 写 + 回读校验，成本是正文块的两倍）。读端本来
     * 就按帧扫描，header 只是提示，最后提交一次就够。 */
    if (header_dirty) write_header();
    return result;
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

/* 把 32 KiB 兜底静态环换成 kernel_map 里分配的大环（v117/v118）。
 *
 * 第一次 arm 在 spllo() 之前（中断关着），那里不能 kmem_alloc：万一分页
 * 要等，内核会在日志窗口 arm 之前停住，连证据都没了。第二次探针
 * （spllo() 之后、PE_init_iokit() 之前）才走到这里，此时中断和线程都正常，
 * 而 kext 启动（InitIOKit）还在后面，正好赶上真正需要大环的阶段。
 *
 * 切换前必须把旧环排空（否则切指针就丢哪一段)；排空后 head==tail，把
 * 计数器归零即可。分配尺寸按 2 的幂向下取整，逐级减半到 64 KiB 再放弃。 */
int yukino_bootlog_grow(unsigned bytes)
{
    unsigned want = 0;
    if (!log_started || !bytes) return EINVAL;
    if (bytes <= ring_bytes) return 0;              /* 已经够大 */
    if (bytes > BOOTLOG_RING_TARGET) bytes = BOOTLOG_RING_TARGET;
    for (unsigned v = 1; v <= bytes / 2; v <<= 1) want = v << 1;   /* 向下取 2 的幂 */
    if (!want) return EINVAL;
    if (flush_pending(1) || ring_head != ring_tail) {
        yukino_trace_log("B grow fail pending\n");
        return EBUSY;
    }
    {
        vm_offset_t addr = 0;
        while (want >= BOOTLOG_RING_FLOOR) {
            if (kmem_alloc(kernel_map, &addr, (vm_size_t)want,
                           KMA_ZERO, VM_KERN_MEMORY_LOG) == KERN_SUCCESS && addr) break;
            addr = 0;
            want >>= 1;
        }
        if (!addr) {
            yukino_trace_log("B grow fail alloc\n");
            return ENOMEM;
        }
        ring = (char *)addr;
        ring_bytes = want;
        ring_mask = ring_bytes - 1;
        ring_head = 0;
        ring_tail = 0;
        ring_busy = 0;
    }
    yukino_trace_log("B ring=%u alloc=1\n", ring_bytes);
    return 0;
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
         * 200 ms 而不是 2 s：落盘是"保留头、丢尾巴"的线性追加，卡死时
         * 最后一段还在内存环里就永远出不来了。周期越短，落盘的末尾离
         * 卡死点越近；v117 把 header 提交从每块一次改成每次 flush 一次，
         * 单次 flush 的成本降了一半，周期缩短不再明显拖慢启动。 */
        assert_wait_timeout((event_t)&ring, THREAD_UNINT, log_full ? 10000 : 200,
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
    log_frame_seq = 1;
    log_frame_count = 1;
    {
        uint64_t boot_ticks = 0;
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(boot_ticks));
        log_boot_tag = (unsigned)((boot_ticks ^ (boot_ticks >> 16) ^ (boot_ticks >> 32)) & 0xffffu);
    }
    log_full = 0;
    ring_drop_lines = 0;
    ring_drop_bytes = 0;
    log_started = 1;
    /* 先证明环两端真的可读写：kmem_alloc 的页是刚拿到的，静态兜底则只有
     * 32 KiB。写读首尾一次，日志打 rw=1 就说明环可用，rw=0 要查分配/映射。 */
    {
        /* 只碰环中间和末尾：v119 的日志第一行被这里的 0x5a 覆盖成 "Zb:"，
         * 说明自检写 ring[0] 会和第一行正文打架；中间这一页 arm 时还是空的。 */
        volatile char *edge = ring;
        const unsigned probe_at = ring_bytes / 2;
        unsigned char rw_ok;
        edge[probe_at] = 0x5a;
        edge[ring_bytes - 1] = 0x5a;
        rw_ok = (unsigned char)(edge[probe_at] == 0x5a && edge[ring_bytes - 1] == 0x5a);
        edge[probe_at] = 0;
        edge[ring_bytes - 1] = 0;
        yukino_trace_log("B ringrw=%u tag=%#x\n", (unsigned)rw_ok, log_boot_tag);
    }
    /* arm 之前攒下的轨迹行最先落进文本区：它们就是这次启动最早的那几行。 */
    trace_early_replay();
    if (write_header()) { log_started = 0; yukino_trace_log("B hdr write fail\n"); return EIO; }
    yukino_trace_log("B armed cap=%u ring=%u\n", capacity, ring_bytes);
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
 * 调用方负责在需要时 flush（我们每步都 flush，所以盘上最后一行就是卡死点）。
 *
 * v117：进环失败（抢锁超时/环满）时先落盘再重试一次。kext 启动路径里的
 * 诊断（YB/YK/YV 系列）和 vprintf 镜像会并发进环，以前抢不到锁就整行丢，
 * v115 的三行 YV 就是这样消失的；重试一次后，只要存储还能写，行就一定
 * 落在盘上，丢行数仍然记账（header + BLOG d=）。 */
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
    if (ring_append(line, (unsigned)n) && log_started) {
        (void)flush_pending(1);
        (void)ring_append(line, (unsigned)n);
    }
    return n;
}

unsigned yukino_bootlog_cursor(void)
{
    return log_cursor;
}

/* 读侧用 / 诊断用：这次启动到现在因为抢锁超时或环满丢了多少行。 */
unsigned yukino_bootlog_drops(void)
{
    return __atomic_load_n(&ring_drop_lines, __ATOMIC_ACQUIRE);
}

unsigned yukino_bootlog_drop_bytes(void)
{
    return __atomic_load_n(&ring_drop_bytes, __ATOMIC_ACQUIRE);
}