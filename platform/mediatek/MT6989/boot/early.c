/* The log channel and the display are proven, and the boot menu is now the
 * product: leaving the AP watchdog armed resets the SoC roughly ten seconds
 * after entry, which is exactly when a user is still reading the menu. Stop it
 * at the first opportunity instead. A hang now stays hung, which is acceptable
 * because every diagnostic path writes to persistent memory before it runs.
 */
/* 1 = leave the AP watchdog armed at entry. The counter is reloaded by every
 * frame the loader presents (lk_device_framebuffer_present() calls
 * lk_platform_watchdog_pet()), so a path that keeps drawing survives and a
 * path that stops drawing resets the SoC. That coupling is the whole point:
 * "the picture moved" is the liveness proof, so a core that dies mid-handoff
 * cannot accidentally keep the watchdog fed.
 *
 * The window is WDT_ARM_SECONDS = 20 s (watchdog.c, 2026-12-11): 10 s cut the
 * kernel off mid-IOKit; the kernel now pets WDT_RESTART itself once the early
 * storage probe runs, so this window is only the hung-kernel budget. A warm reset
 * keeps DRAM, which is the only way the persistent notes survive: a forced
 * power-key reset can drop them.
 *
 * The menu is the one place allowed to wait indefinitely, so console.c clears
 * the counter once a frame has actually been accepted, and re-arms it on the
 * way into a boot entry. */
#define LK_KEEP_WATCHDOG 1

#include <lk/platform.h>
#include <lk/hardware.h>
#include <lk/xnu.h>
#include <lk/smp.h>
#include <lk/secure_rng.h>
#include <lk/fdt.h>
#include <platform/xnu.h>
#include <platform/watchdog.h>
#include <lk/log.h>
#include <lk/device.h>
#include <lk/probe.h>

/* The inherited scanout is reserved, never reprogrammed in M1. */
int lk_device_framebuffer_region(const struct lk_fdt *tree, struct lk_memory_range *range);
void lk_device_framebuffer_mark(const struct lk_fdt *, lk_u32, lk_u32, lk_u32);

#define MT6989_STRIDE 1264U
#define MT6989_FB_LEGACY 0xfd72f000UL

static void paint(volatile lk_u32 *base, lk_u32 color)
{
    if (!base) return;
    for (lk_u32 y = 0; y < 96; ++y)
        for (lk_u32 x = 0; x < 96; ++x)
            base[(lk_u64)y * MT6989_STRIDE + x] = color;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

static void paint_legacy(lk_u32 color)
{
    /* 0x50000000 is the WiFi DMA reservation on RMX5060, never a scanout. */
    paint((volatile lk_u32 *)(lk_uptr)MT6989_FB_LEGACY, color);
}

/* RMX5060 ramoops: mblock-2-pstore at 0x48090000, console zone 0x40000. The
 * kernel exposes this zone as console-ramoops-0 on the next boot, including
 * whatever this kernel scribbled into it. The stock LK keeps rewriting the
 * zone header and the low half of the ring, so every note goes into the upper
 * half: one 4 KiB slot per note, which outlives the LK's own console write.
 * Runs from the entry stub before BSS exists: no globals, no libc. */
#define PSTORE_SLOT_BASE 0x480b0000UL
#define PSTORE_SLOT_STRIDE 0x1000UL
/* The kernel's ring is 64 entries (YUKINO_STAGE_RING in arm_vm_init.c) but
 * this reader used to refuse anything longer than 32 and report "no record".
 * Adding stage marks therefore turned a perfectly good record into "none",
 * which reads exactly like "the kernel never wrote anything". Keep the two
 * limits equal; the data area is a 4 KiB page, so 64 bytes is nothing. */
#define PSTORE_STAGE_MAX 64U

static void pstore_slot_write(lk_u32 slot, const char *text, lk_u32 limit, int tag)
{
    volatile lk_u32 *header =
        (volatile lk_u32 *)(lk_uptr)(PSTORE_SLOT_BASE + (lk_uptr)(slot & 31) * PSTORE_SLOT_STRIDE);
    volatile unsigned char *data = (volatile unsigned char *)header + 12;
    lk_u32 length = 0;
    if (tag) {
        static const char mark[] = "YXNU:";
        while (length + 1 < sizeof(mark)) { data[length] = (unsigned char)mark[length]; ++length; }
    }
    lk_u32 index = 0;
    while (text[index] && length < limit) { data[length++] = (unsigned char)text[index++]; }
    data[length++] = '\n';
    header[2] = length;
    header[1] = 0;
    header[0] = 0x43474244U;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

/* Sticky breadcrumb for device code outside this file: unlike the rolling
 * console window these slots never rotate, so the final verdict survives the
 * menu rendering that follows it. */
void lk_platform_note(lk_u32 slot, const char *text)
{
    pstore_slot_write(slot, text, 48, 1);
}

void lk_platform_note_long(lk_u32 slot, const char *text)
{
    pstore_slot_write(slot, text, 220, 1);
}

void lk_platform_stage(lk_u32 index, const char *text)
{
    pstore_slot_write(index, text, 48, 1);
}

/* Rolling window of the last sixteen console lines: the text itself says where
 * the kernel stopped, which no single breadcrumb can. */
void lk_platform_trace_line(const char *text)
{
    static lk_u32 sequence;
    pstore_slot_write(16 + (sequence++ & 7), text ? text : "", 200, 0);
}

void lk_platform_boot_marker(lk_u64 exception_level, lk_u64 sctlr)
{
    static const char prefix[] = "ENTRY el=";
    static const char mid[] = " sctlr=0x";
    char text[64];
    lk_u32 length = 0;
    const char digits[] = "0123456789abcdef";
    for (lk_u32 i = 0; i + 1 < sizeof(prefix); ++i) text[length++] = prefix[i];
    text[length++] = digits[exception_level & 15];
    for (lk_u32 i = 0; i + 1 < sizeof(mid); ++i) text[length++] = mid[i];
    for (lk_u32 i = 0; i < 16; ++i) text[length++] = digits[(sctlr >> (60 - 4 * i)) & 15];
    text[length] = 0;
    pstore_slot_write(0, text, 48, 1);
}


void lk_platform_puts(const char *text)
{
    /* First output happens in lk_main before any DT parse: mark the inherited
     * framebuffer. The native OVL path submits it once the pipe is validated. */
    static int marked;
    (void)text;
    if (!marked) {
        marked = 1;
        paint_legacy(0x00FF0000U);
    }
}

/* Proof that the AP watchdog was actually stopped. Without this the loader can
 * be reset mid-probe and the reason is invisible: the persistent note from the
 * previous boot survives, so a stale dump looks like a fresh failure.
 */
static volatile lk_u32 wdt_before_word, wdt_after_word, wdt_stop_status;
/* Kept so the menu can either reload the counter or clear it once it is up. */
static volatile void *wdt_block;
static lk_u64 wdt_block_size;

int lk_platform_watchdog_pet(void)
{
    if (!wdt_block) return -1;
    return mt6989_watchdog_pet(wdt_block, wdt_block_size);
}

int lk_platform_watchdog_arm(void)
{
    if (!wdt_block) return -1;
    int status = mt6989_watchdog_arm(wdt_block, wdt_block_size);
    wdt_stop_status = status ? 0xfffffffeU : 0;
    return status;
}

/* Same, with an explicit window: the collection read arms a long one and the
 * handoff restores the short one, because the kernel inherits LENGTH. */
int lk_platform_watchdog_arm_seconds(unsigned seconds)
{
    if (!wdt_block) return -1;
    int status = mt6989_watchdog_arm_seconds(wdt_block, wdt_block_size, (lk_u32)seconds);
    wdt_stop_status = status ? 0xfffffffeU : 0;
    return status;
}

/* Stage numbers the previous boot's kernel published. The slot is below
 * gPhysBase, so XNU cannot reach it through its own physmap; arm_vm_init maps
 * this one page into the kernel's tables and stamps the magic last, which is
 * what makes a torn write fail closed here. Only the tail is shown: the menu
 * has room for one short line, and the tail is where a boot stops. */
static lk_u32 append_decimal(char *text, lk_u32 at, lk_u32 value)
{
    char digits[10];
    lk_u32 count = 0;
    do { digits[count++] = (char)('0' + value % 10U); value /= 10U; } while (value);
    while (count) text[at++] = digits[--count];
    return at;
}

const char *lk_platform_previous_stages(void)
{
    static char text[128];
    const volatile lk_u32 *header =
        (const volatile lk_u32 *)(lk_uptr)(PSTORE_SLOT_BASE + 30UL * PSTORE_SLOT_STRIDE);
    if (header[0] != 0x47545359U) return 0;
    unsigned n = header[2];
    if (n > PSTORE_STAGE_MAX || n == 0) return 0;
    const volatile unsigned char *data = (const volatile unsigned char *)header + 12;
    /* The tail is where a boot stops: show the last ten, never the first. Ten
     * covers the whole pointer probe and still fits one menu row. */
    const unsigned show = n > 10 ? 10 : n;
    lk_u32 at = 0;
    const char *head = "prev kernel n=";
    while (head[at]) { text[at] = head[at]; ++at; }
    at = append_decimal(text, at, header[1]);
    text[at++] = ':';
    for (unsigned i = n - show; i < n; ++i) {
        text[at++] = ' ';
        text[at++] = "0123456789abcdef"[(data[i] >> 4) & 15];
        text[at++] = "0123456789abcdef"[data[i] & 15];
    }
    text[at] = 0;
    return text;
}

/* The whole record, not the ten-byte tail. The menu needs it to tell one
 * boot's chain from two boots mixed into the same slot, which a tail cannot
 * show: a tail that starts mid-chain looks exactly like a reordering. */
const char *lk_platform_previous_stages_all(void)
{
    static char text[2 * 64 + 1];
    const volatile lk_u32 *header =
        (const volatile lk_u32 *)(lk_uptr)(PSTORE_SLOT_BASE + 30UL * PSTORE_SLOT_STRIDE);
    if (header[0] != 0x47545359U) return 0;
    unsigned n = header[2];
    if (n > PSTORE_STAGE_MAX || n == 0) return 0;
    const volatile unsigned char *data = (const volatile unsigned char *)header + 12;
    for (unsigned i = 0; i < n; ++i) {
        text[2 * i] = "0123456789abcdef"[(data[i] >> 4) & 15];
        text[2 * i + 1] = "0123456789abcdef"[data[i] & 15];
    }
    text[2 * n] = 0;
    return text;
}

/* 内核写进同一页空闲区的「可读文字日志」：+0x200 是头
 * （magic "TRC1" / 已写字节 / 容量），+0x210 起是正文。
 * 菜单把它画在黑色提示遮罩**上方**，卡死那一轮就能直接从屏上读到最后几行。 */
#define PSTORE_TRACE_OFF   0x200U
#define PSTORE_TRACE_TEXT  0x210U
#define PSTORE_TRACE_CAP   0x600U
#define PSTORE_TRACE_MAGIC 0x31524354U

const char *lk_platform_previous_trace(void)
{
    /* 直接返回槽页里的指针，不在 LK 侧拷贝：拷贝循环会让 GCC 把
     * "常量地址 + 偏移"折叠成 .data.rel.ro.local 里的一个绝对指针，
     * 而 check-image.py 拒绝已分配段里的 R_AARCH64_ABS64（镜像不能重定位）。
     * 内核负责在正文末尾写 NUL，菜单按 C 字符串读即可。 */
    const volatile unsigned char *page =
        (const volatile unsigned char *)(lk_uptr)(PSTORE_SLOT_BASE + 30UL * PSTORE_SLOT_STRIDE);
    const volatile lk_u32 *header = (const volatile lk_u32 *)(page + PSTORE_TRACE_OFF);
    if (header[0] != PSTORE_TRACE_MAGIC) return 0;
    lk_u32 len = header[1];
    if (!len || len >= PSTORE_TRACE_CAP) return 0;
    return (const char *)(page + PSTORE_TRACE_TEXT);
}

/* 固定状态行：内核每步覆盖写一次（存储自检结论），不受 8 行窗口影响。 */
#define PSTORE_STATUS_OFF   0x800U
#define PSTORE_STATUS_TEXT  0x810U
#define PSTORE_STATUS_CAP   0x180U
#define PSTORE_STATUS_MAGIC 0x54415453U

const char *lk_platform_previous_status(void)
{
    const volatile unsigned char *page =
        (const volatile unsigned char *)(lk_uptr)(PSTORE_SLOT_BASE + 30UL * PSTORE_SLOT_STRIDE);
    const volatile lk_u32 *header = (const volatile lk_u32 *)(page + PSTORE_STATUS_OFF);
    if (header[0] != PSTORE_STATUS_MAGIC) return 0;
    lk_u32 len = header[1];
    if (!len || len >= PSTORE_STATUS_CAP) return 0;
    return (const char *)(page + PSTORE_STATUS_TEXT);
}

/* panic 专用格子（和轨迹日志分开放，只记第一次 panic）。 */
#define PSTORE_PANIC_OFF   0xA00U
#define PSTORE_PANIC_TEXT  0xA10U
#define PSTORE_PANIC_CAP   0x5F0U
#define PSTORE_PANIC_MAGIC 0x434e4150U

const char *lk_platform_previous_panic(void)
{
    const volatile unsigned char *page =
        (const volatile unsigned char *)(lk_uptr)(PSTORE_SLOT_BASE + 30UL * PSTORE_SLOT_STRIDE);
    const volatile lk_u32 *header = (const volatile lk_u32 *)(page + PSTORE_PANIC_OFF);
    if (header[0] != PSTORE_PANIC_MAGIC) return 0;
    lk_u32 len = header[1];
    if (!len || len >= PSTORE_PANIC_CAP) return 0;
    return (const char *)(page + PSTORE_PANIC_TEXT);
}

/* Boot counter, slot 31. The number lives in header[1], which the text slots
 * never use, so appending a handoff verdict does not disturb it.
 *
 * The reason this exists at all: "the sticky slot is empty" has two completely
 * different causes - nothing was ever written, or the SoC reloaded the region
 * from scratch when the reset happened - and a single byte cannot tell them
 * apart. A number that grows across resets can. The stored text keeps the
 * YXNU: prefix so build/pull-bootlog.sh finds it in the ramoops window too,
 * which gives the adb path and the menu path the same bytes. */
#define PSTORE_BOOT_SLOT 31UL

static volatile lk_u32 *boot_slot(void)
{
    return (volatile lk_u32 *)(lk_uptr)(PSTORE_SLOT_BASE + PSTORE_BOOT_SLOT * PSTORE_SLOT_STRIDE);
}

static void boot_slot_text(volatile lk_u32 *header, const char *text)
{
    volatile unsigned char *data = (volatile unsigned char *)header + 12;
    lk_u32 length = 0;
    while (text && text[length] && length < 200) {
        data[length] = (unsigned char)text[length];
        ++length;
    }
    header[2] = length;
    header[0] = 0x43474244U;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}


lk_u32 lk_platform_boot_cycle(void)
{
    volatile lk_u32 *header = boot_slot();
    lk_u32 count = (header[0] == 0x43474244U) ? header[1] : 0;
    count = (count >= 9999U) ? 1U : count + 1U;
    header[1] = count;
    char text[24];
    lk_u32 at = 0;
    const char *head = "YXNU:boot #";
    while (head[at]) { text[at] = head[at]; ++at; }
    at = append_decimal(text, at, count);
    text[at] = 0;
    boot_slot_text(header, text);
    return count;
}

lk_u32 lk_platform_boot_count(void)
{
    volatile lk_u32 *header = boot_slot();
    return (header[0] == 0x43474244U) ? header[1] : 0;
}

void lk_platform_boot_note(const char *text)
{
    volatile lk_u32 *header = boot_slot();
    if (header[0] != 0x43474244U) return;
    char line[208];
    lk_u32 at = 0;
    const char *head = "YXNU:boot #";
    while (head[at]) { line[at] = head[at]; ++at; }
    at = append_decimal(line, at, header[1]);
    if (at < sizeof(line) - 2) line[at++] = ' ';
    for (lk_u32 i = 0; text && text[i] && at < sizeof(line) - 1; ++i) line[at++] = text[i];
    line[at] = 0;
    boot_slot_text(header, line);
}

const char *lk_platform_boot_note_text(void)
{
    static char text[224];
    const volatile lk_u32 *header = boot_slot();
    if (header[0] != 0x43474244U) return 0;
    unsigned n = header[2];
    if (!n || n > 200) return 0;
    const volatile unsigned char *data = (const volatile unsigned char *)header + 12;
    lk_u32 at = 0;
    const char *head = "prev ";
    while (head[at]) { text[at] = head[at]; ++at; }
    for (unsigned i = 0; i < n && at < sizeof(text) - 1; ++i) {
        /* Drop the storage prefix: the row already says "prev". */
        if (i < 5) continue;
        text[at++] = (char)data[i];
    }
    text[at] = 0;
    return text;
}

int lk_platform_watchdog_disarm(void)
{
    if (!wdt_block) return -1;
    lk_u32 before = 0, after = 0;
    int status = mt6989_watchdog_stop(wdt_block, wdt_block_size, &before, &after);
    wdt_after_word = after;
    wdt_stop_status = (lk_u32)status;
    return status;
}

int lk_platform_watchdog_words(lk_u32 *before, lk_u32 *after, lk_u32 *status)
{
    if (before) *before = wdt_before_word;
    if (after) *after = wdt_after_word;
    if (status) *status = wdt_stop_status;
    return 0;
}

/* The armed window as the register reads back. The collection read logs this
 * next to the progress lines: a window the hardware truncated is the first
 * thing to rule out when a read keeps dying with no readfail line. */
int lk_platform_watchdog_length(lk_u32 *raw)
{
    return mt6989_watchdog_length(raw);
}

/* MODE as inherited: whether the bootloader left DUAL/AUTO_START set decides
 * if clearing EN is enough to stop the counter. */
int lk_platform_watchdog_mode(lk_u32 *raw)
{
    return mt6989_watchdog_mode(raw);
}

int lk_platform_reserved(const struct lk_fdt *tree, struct lk_memory_range *ranges,
                         lk_u32 capacity, lk_u32 *count)
{
    if (!ranges || !capacity || !count) return -1;
    *count = 0;
    pstore_slot_write(7, "reserved", 48, 1);
    /* Each call on the way to the log bind gets its own breadcrumb: the first
     * missing one is the call that faulted. */
    pstore_slot_write(11, "wdt_begin", 48, 1);
    /* The bootloader leaves the AP watchdog armed; clear it before any
     * long-running work, or the loader is reset after roughly ten seconds. */
    struct lk_memory_range watchdog;
    /* The DT match is the preferred source, but a refused match must not leave
     * the watchdog running: the block address is fixed (iomem reports
     * 1c00b000-1c00bfff : 1c00b000.watchdog) and the stop path probes every
     * access, so it fails safely on a board without this watchdog.
     */
    if (mt6989_watchdog_resource(tree, &watchdog)) {
        watchdog = (struct lk_memory_range){0x1c00b000UL, 0x100UL};
    }
    wdt_block = (volatile void *)(lk_uptr)watchdog.base;
    wdt_block_size = watchdog.size;
    {
        lk_u32 before = 0, after = 0;
#if LK_KEEP_WATCHDOG
        /* Diagnostic build: leave the AP watchdog armed so the SoC resets
         * itself (warm reset keeps ramoops) instead of waiting for a forced
         * power-key reset, which can drop DRAM contents. */
        (void)after;
        (void)lk_probe_read32((volatile void *)(lk_uptr)watchdog.base, &before);
        wdt_before_word = before;
        wdt_after_word = before;
        wdt_stop_status = 0xffffffffU;   /* left armed on purpose */
        lk_puts("YukinoXNU: watchdog left armed for a warm reset\n");
        lk_puthex(before); lk_puts("\n");
#else
        wdt_stop_status = (lk_u32)mt6989_watchdog_stop(
            (volatile void *)(lk_uptr)watchdog.base, watchdog.size, &before, &after);
        wdt_before_word = before;
        wdt_after_word = after;
#endif
    }
    lk_device_framebuffer_mark(tree, 0, 0, 0x0000FF00U);
    pstore_slot_write(12, "mark", 48, 1);
    /* Reserved-memory stage beacon in the inherited framebuffer. */
    paint_legacy(0x0000FF00U);
    pstore_slot_write(13, "paint", 48, 1);
    struct lk_memory_range range;
    if (lk_device_framebuffer_region(tree, &range)) { pstore_slot_write(14, "fb_fail", 48, 1); return 0; }
    pstore_slot_write(14, "fb_ok", 48, 1);
    pstore_slot_write(15, "done", 48, 1);
    /* Self-identifying stamp: a stale pstore dump is otherwise
     * indistinguishable from a fresh one. */
    lk_platform_note(24, "build " __DATE__ " " __TIME__);
    ranges[0] = range;
    *count = 1;
    return 0;
}

#ifdef LK_DIAGNOSTIC_WATCHDOG
void lk_platform_watchdog_diagnostic(const struct lk_fdt *tree)
{
    struct lk_memory_range resource;
    if (mt6989_watchdog_resource(tree, &resource)) {
        lk_puts("YukinoXNU: AP watchdog resource refused\n");
        return;
    }
    lk_u32 mode = 0, last = 0;
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)resource.base, &mode);
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(resource.base + 0x24), &last);
    lk_puts("YukinoXNU: AP watchdog last_status="); lk_puthex(last);
    lk_puts(" mode="); lk_puthex(mode); lk_puts("\n");
#if !LK_KEEP_WATCHDOG
    lk_u32 after = 0;
    (void)mt6989_watchdog_stop((volatile void *)(lk_uptr)resource.base,
                               resource.size, &mode, &after);
    lk_puts("YukinoXNU: AP watchdog stopped mode="); lk_puthex(after); lk_puts("\n");
#endif
}
#endif

void lk_platform_hardware_layout(struct lk_hardware_layout *layout)
{
    if (!layout) return;
    /* MT6989 publishes the same EMI v2 topology as MT6985, and the live device
     * tree is the evidence:
     *
     *   emicen@10219000  reg = <0 0x10219000 0 0x1000  0 0x1021d000 0 0x1000>
     *                    ch_cnt = <0x04>  rk_cnt = <0x02>
     *   emichn@10235000  reg = <0 0x10235000 ... 0 0x10245000 ...
     *                             0 0x10255000 ... 0 0x10265000 ...>
     *
     * Two controllers, two channels each, CONA at offset zero of every channel
     * window; that is exactly what application/cpu/hardware.c expects and what
     * the shared lk_emi_v2_capacity() decodes. The CPU kind stays unknown: DSU
     * identification is not needed for the RAM inventory. SMP uses the
     * eight DT CPU reg values in lk_platform_smp_config(), not a guessed
     * DSU version.
     */
    *layout = (struct lk_hardware_layout){
        .dram_kind = LK_HW_DRAM_MTK_EMI_V2,
        .emi_count = 2,
        .emi = {
            {.central = 0x10219000, .channels = {0x10235000, 0x10245000}},
            {.central = 0x1021d000, .channels = {0x10255000, 0x10265000}},
        },
    };
}

int lk_platform_smp_config(lk_u32 hardware_pes, struct lk_smp_config *config)
{
    /* MT6989 DT (live.dts / vendor mt6989.dts) has eight PSCI CPU nodes:
     * cpu0..cpu3 at 0x000..0x300, cpu4..cpu6 at 0x400..0x600 and cpu7 at
     * 0x700. They are the MPIDR affinity values passed to PSCI CPU_ON.
     */
    static const lk_u64 affinity[8] = {
        0x000, 0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700,
    };
    if (!config) return -1;
    /* Hardware inventory is not available yet on this SoC (cpu_kind is
     * unknown); accept zero and reject a conflicting known count. */
    if (hardware_pes && hardware_pes != 8) return -1;
    *config = (struct lk_smp_config){
        .conduit = LK_PSCI_SMC,
        .count = 8,
        .main_parts = {0, 0},
    };
    for (lk_u32 i = 0; i < 8; ++i)
        config->affinity[i] = affinity[i];
    return 0;
}

void lk_platform_xnu_profile(struct lk_xnu_profile *profile)
{
    if (!profile) return;
    *profile = (struct lk_xnu_profile){0};
    profile->model = "YukinoXNU MT6989";
    profile->compatible = "mediatek,mt6989";
    profile->resources = mt6989_xnu_resources;
#ifdef LK_XNU_BOOTSTRAP
    /* The loader now brings up all eight PEs through the PSCI affinity map
     * above and retires the secondaries before the kernel. Keep the XNU
     * handoff single-CPU for now: the ADT emits only the boot CPU and the
     * payload still carries cpus=1.
     */
    profile->single_cpu = 1;
    profile->psci_method = LK_PSCI_SMC;
    profile->sparse_memory = 1;
    profile->describe = mt6989_xnu_describe;
    profile->trace_io = mt6989_xnu_trace_io;
    profile->unavailable = 0;
#else
    profile->unavailable = "MT6989 XNU: select the native bring-up build";
#endif
}

/* The secure-RNG config comes from platform/mediatek/MT6985/entropy/entropy.c
 * (included by platform.mk): MT6989's live DT carries the same "arm,sec-rng"
 * node, so the parser and the 0x026a SiP call are shared, not duplicated. */
