#include <lk/memu.h>
#include <lk/bootconfig.h>

/* 菜单上的诊断块（状态行 + 轨迹 + 开机计数）默认打开：v87 起不能再假设
 * `xnu` 分区的持久化日志一定完整——底层写把 SYNCHRONIZE CACHE 的错误也返回，
 * 一次 flush 失败就让 header 冻在上一行，盘上只剩 `kc: begin`，屏幕却照常前进。
 * 轨迹行读的是上一轮内核写进槽页 30 的 TRC1 正文，所以这一块能回答一个
 * 只有它回答得了的问题：这是内核死在 kext 加载阶段，还是 LK 根本没交棒。
 * 想临时关掉用 -DLK_MENU_DIAG=0。
 * panic 那一行始终保留：panic 不进持久化日志，它是唯一还依赖屏幕的证据。 */
#ifndef LK_MENU_DIAG
#define LK_MENU_DIAG 1
#endif
#include <lk/log.h>
#include <lk/platform.h>
#include <lk/simplefb.h>
#include <lk/simplefb_draw.h>

void lk_memu_render(const struct lk_memu *menu)
{
    if (!menu || !menu->entries || !menu->count || menu->count > LK_MEMU_MAX_ENTRIES ||
        menu->selected >= menu->count) return;
    lk_puts("\nYukinoXNU boot menu\n");
    for (lk_u32 i = 0; i < menu->count; ++i) {
        lk_puts(i == menu->selected ? " > " : "   ");
        lk_puts(menu->entries[i].name);
        lk_puts(menu->entries[i].unavailable ? " [unavailable]\n" : " [ready]\n");
    }
    const char *reason = menu->entries[menu->selected].unavailable;
    if (reason) { lk_puts("   "); lk_puts(reason); lk_puts("\n"); }
    lk_puts("Volume +/-: select | Power: boot\n");
}

/* 把内核写下的可读日志画成 rows 行，只画最后几行：卡死那一刻的行在尾巴上。
 * 每行截断到 fb->columns，因为 lk_simplefb_puts 会自己折行，折出来的行会
 * 把后面的行挤出屏幕（也会压到底部那块黑色提示遮罩下面）。 */
#if LK_MENU_DIAG
static void draw_trace(struct lk_fb_console *fb, const char *text, lk_u32 first, lk_u32 rows)
{
    if (!fb || !text || !text[0] || !rows) return;
    const lk_u32 columns = fb->columns;
    if (!columns) return;
    lk_u32 starts[16];
    lk_u32 count = 1;
    starts[0] = 0;
    for (lk_u32 i = 0; text[i]; ++i) {
        if (text[i] != '\n' || !text[i + 1]) continue;
        if (count < 16) {
            starts[count++] = i + 1;
        } else {
            for (lk_u32 k = 1; k < 16; ++k) starts[k - 1] = starts[k];
            starts[15] = i + 1;
        }
    }
    const lk_u32 show = count < rows ? count : rows;
    char line[LK_FB_SCROLL_COLUMNS + 1];
    for (lk_u32 r = 0; r < show; ++r) {
        const lk_u32 start = starts[count - show + r];
        lk_u32 at = 0;
        while (text[start + at] && text[start + at] != '\n' && at < columns &&
               at < LK_FB_SCROLL_COLUMNS) {
            line[at] = text[start + at];
            ++at;
        }
        line[at] = 0;
        fb->column = 0;
        fb->row = first + r;
        lk_simplefb_puts(line, fb);
    }
}

#endif  /* LK_MENU_DIAG */

/* panic 那一行（第一次 panic）单独画在轨迹日志上面：panic 文字往往很长，
 * 这里按控制台列宽折成最多两行，行数固定，不会被黑色遮罩吃掉。 */
static void draw_panic(struct lk_fb_console *fb, const char *text, lk_u32 first, lk_u32 rows)
{
    if (!fb || !text || !text[0] || !rows) return;
    const lk_u32 columns = fb->columns;
    if (!columns) return;
    lk_u32 at = 0;
    char line[LK_FB_SCROLL_COLUMNS + 1];
    for (lk_u32 r = 0; r < rows; ++r) {
        lk_u32 n = 0;
        while (text[at] && n < columns && n < LK_FB_SCROLL_COLUMNS) {
            line[n++] = text[at++];
        }
        line[n] = 0;
        fb->column = 0;
        fb->row = first + r;
        lk_simplefb_puts(line, fb);
        if (!text[at]) break;
    }
}

static void draw_menu(struct lk_memu *menu)
{
    if (menu->render) menu->render(menu, menu->render_context);
    else lk_memu_render(menu);
    /* The previous boot's kernel leaves the stages it reached in sticky slot
     * 30. Draw them on one row above the key-hint band: ten hex bytes plus a
     * short label fit one row, so this cannot wrap and cannot scroll away.
     *
     * Always draw the row, even when the slot holds no record. "The menu shows
     * nothing" used to be ambiguous between a kernel that wrote no stage and a
     * slot that was never written at all, and that ambiguity cost several
     * bring-up rounds. */
    const char *previous = lk_platform_previous_stages();
    struct lk_fb_console *fb = menu->render_context;
    if (!previous) previous = "prev kernel: none";
    if (!fb || !fb->pixels || !fb->rows) return;
    const lk_u32 column = fb->column, row = fb->row;
    fb->column = 0;
    /* The key-hint pill is erased with a black rectangle spanning H-114..H-30,
     * which covers the last row's right half when the hint times out. Keep
     * these lines above that band.
     *
     * The boot counter goes on its own row because it answers a different
     * question than the kernel stages do: whether this window survives the
     * reset at all. A row that only ever says "none" cannot tell "the kernel
     * wrote nothing" from "the SoC reloaded this region from scratch". */
    /* Place the block by pixel geometry, not by a guessed row count: the
     * key-hint pill is erased with a black rectangle from H-114 down, and that
     * erase runs after this draw when the hint times out. row_h is the text
     * row height, so the rows covered by the band are a division away, and the
     * five rows used here (boot, tail, three record rows) sit above it. */
    const lk_u32 row_h = fb->rows ? fb->framebuffer.height / fb->rows : 0;
    const lk_u32 band_rows = row_h ? (114 + row_h - 1) / row_h : 4;
    /* 日志块 8 行 + 空 1 行 + 原来的记录块 5 行。整块必须落在
     * H-114..H-30 那块黑色提示遮罩之上，否则超时擦除会把它吃掉。 */
    /* 轨迹 11 行 + panic 2 行 + 固定状态 1 行 + 空 1 行 + 开机计数 1 行 = 16 行。
     * 总高和原来的 (5 记录行 + 8 轨迹 + 2 panic + 1) 一样，所以整块依然落在
     * H-114..H-30 那条黑色提示遮罩之上；只是把 5 行十六进制记录换成了
     * 更有用的轨迹行和一行固定状态。 */
#if LK_MENU_DIAG
    const lk_u32 trace_rows = 11;
#endif
    const lk_u32 panic_rows = 2;
#if LK_MENU_DIAG
    const lk_u32 need = 1 + 1 + trace_rows + panic_rows + 1;
#else
    const lk_u32 need = panic_rows;
#endif
    const lk_u32 first = fb->rows > band_rows + need ? fb->rows - band_rows - need : 0;
    const char *boot = lk_platform_boot_note_text();
    /* Paint the block's own background first. The page underneath carries the
     * menu's own text and the hint band's black rectangle is painted later, so
     * text drawn straight onto the page can be overlapped by either. */
    if (row_h) {
        lk_fb_fill_rect(fb, 0, (int)(first * row_h), (int)fb->framebuffer.width,
                        (int)(need * row_h), 0x000000);
    }
    lk_u32 record_first = first;
    if (row_h) {
        const char *panic = lk_platform_previous_panic();
#if LK_MENU_DIAG
        const char *status = lk_platform_previous_status();
        const char *trace = lk_platform_previous_trace();
#endif
        draw_panic(fb, panic, first, panic_rows);
#if LK_MENU_DIAG
        /* 固定状态行（存储自检结论）单独占一行，永远可见。 */
        if (status && status[0]) {
            char line[LK_FB_SCROLL_COLUMNS + 1];
            lk_u32 n = 0;
            while (status[n] && n < fb->columns && n < LK_FB_SCROLL_COLUMNS) {
                line[n] = status[n];
                ++n;
            }
            line[n] = 0;
            fb->column = 0;
            fb->row = first + panic_rows;
            lk_simplefb_puts(line, fb);
        }
        draw_trace(fb, trace, first + panic_rows + 1, trace_rows);
        record_first = first + panic_rows + 1 + trace_rows + 1;
#endif
    }
#if LK_MENU_DIAG
    fb->column = 0;
    fb->row = record_first;
    lk_simplefb_puts(boot ? boot : "prev boot: no record", fb);
    /* The row above carries the boot counter, which belongs to *this* boot
     * (lk_platform_boot_cycle runs before the menu) - so an empty slot page
     * that lost everything still shows "#1" there. The reset reason is the
     * other half of the same question and comes from the bootloader's
     * bootconfig, not from DRAM, so it survives the reset that empties the
     * slots: "wdt" says the counter ran out, anything else says why the SoC
     * restarted. */
    {
        const char *why = lk_bootconfig_reason();
        if (why && why[0] && record_first) {
            char line[LK_FB_SCROLL_COLUMNS + 1];
            const char *head = "reset: ";
            lk_u32 n = 0;
            while (head[n]) { line[n] = head[n]; ++n; }
            for (lk_u32 i = 0; why[i] && n < fb->columns && n < LK_FB_SCROLL_COLUMNS; ++i)
                line[n++] = why[i];
            line[n] = 0;
            fb->column = 0;
            fb->row = record_first - 1;
            lk_simplefb_puts(line, fb);
        }
    }
#else
    (void)boot;
    (void)record_first;
#endif
    /* 十六进制路标环（k0..k2）不再画：轨迹文字行已经带可读名字，行数要留给
     * 它们。ring 仍然留在槽页里，需要时可以用 read-xnu-log.sh 之外的调试
     * 手段读出来。 */
    (void)previous;
    fb->column = column;
    fb->row = row;
}

_Noreturn void lk_memu_run(struct lk_memu *menu)
{
    int input = lk_device_memu_input_init();
    lk_puts("YukinoXNU: keys done input=");
    lk_putdec((lk_u64)(lk_u32)(-input));
    lk_puts("\n");
    if (menu->prepare) menu->prepare(menu->prepare_context);
    lk_platform_note(2, "menu draw");
    lk_puts("YukinoXNU: menu draw\n");
    draw_menu(menu);
    /* The loader keeps the AP watchdog armed while it works, reloading it on
     * every presented frame, so a stage that blocks resets the SoC instead of
     * hanging until someone cuts the power (a warm reset keeps the persistent
     * notes, a power cycle does not). The menu is the one place that is
     * expected to wait indefinitely, so the counter goes down here -- but only
     * after a frame was actually accepted, otherwise the reset is still the
     * only way to learn that the panel never came up. */
    if (lk_platform_display_last_present() == 0) {
        /* No console output here: the menu owns the panel now, and a print
         * would repaint the whole text grid over it. The outcome goes to the
         * persistent note instead. */
        int disarmed = lk_platform_watchdog_disarm();
        lk_platform_note(2, disarmed ? "menu wdt armed" : "menu wdt off");
    }
    if (input) {
        lk_puts("YukinoXNU: menu input unavailable on this device\n");
        for (;;) __asm__ volatile("wfe");
    }
    for (;;) {
        enum lk_memu_key key = lk_device_memu_poll();
        enum lk_memu_action action = lk_memu_step(menu, key);
        if (action == LK_MEMU_REDRAW) {
            menu->notice = 0;
            draw_menu(menu);
        }
        if (action == LK_MEMU_BLOCKED) {
            const char *reason = menu->entries[menu->selected].unavailable;
            menu->notice = reason ? reason : "handoff missing";
            if (menu->render) {
                draw_menu(menu);
            } else {
                lk_puts("YukinoXNU: cannot boot: ");
                lk_puts(menu->notice); lk_puts("\n");
            }
        }
        if (action == LK_MEMU_ACTION) {
            const struct lk_memu_entry *entry = &menu->entries[menu->selected];
            entry->action(entry->context);
            menu->notice = 0;
            draw_menu(menu);
        }
        if (action == LK_MEMU_BOOT) {
            const struct lk_memu_entry *entry = &menu->entries[menu->selected];
            /* Hand the panel from the menu to the boot log. Clear the menu
             * once and reset the text cursor, so boot output starts at the
             * top instead of over the selection page. */
            if (menu->render && menu->render_context) {
                struct lk_fb_console *fb = menu->render_context;
                if (fb && fb->pixels) {
                    lk_fb_fill_rect(fb, 0, 0, (int)fb->framebuffer.width,
                                    (int)fb->framebuffer.height, 0x000000U);
                    lk_simplefb_discard_pending(fb);
                    fb->column = fb->row = 0;
                }
            }
            /* The menu was the only place allowed to wait, so the counter was
             * down. From here the loader is doing work again: put it back, so a
             * handoff that never returns still resets into a readable log
             * instead of freezing until someone cuts the power. */
            lk_platform_watchdog_arm();
            entry->boot(entry->context);
            /* A returning kernel/handoff is a failure, never an automatic retry. */
            lk_puts("YukinoXNU: kernel handoff unexpectedly returned\n");
            for (;;) __asm__ volatile("wfe");
        }
        /* Optional: publish a coalesced console scroll that is still pending.
         * It only submits when the console's batch window has expired. */
        if (menu->idle) menu->idle(menu->idle_context);
        /* DAIF is masked: WFE could sleep forever with polled keys/UART.
         * No output or allocation while idle. */
        __asm__ volatile("yield" ::: "memory");
    }
}
