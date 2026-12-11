/* In-loader log viewer and QR export.
 *
 * The alternative to this screen is a serial port or a rooted Android reading
 * pstore; both cost more than a photo. Text mode is for a human reading the
 * panel, QR mode is for a host that wants the bytes: the transcript is cut
 * into frames, each frame becomes one QR symbol, and the frames rotate until
 * the receiver has them all. Nothing is allocated and nothing touches storage.
 */
#include <lk/logview.h>
#include <lk/log.h>
#include <lk/memu.h>
#include <lk/cpu.h>
#include <lk/platform.h>
#include <lk/simplefb.h>
#include <lk/simplefb_draw.h>

#include "qrcodegen.h"

#define VIEW_COLS 84           /* 15 px glyphs across a 1264 px panel */
#define VIEW_LINE_H 36
#define VIEW_HEADER_H 120
#define VIEW_FOOTER_H 90
#define QR_CHUNK 180           /* bytes per symbol, ECC LOW, version <= 10 */
#define QR_QUIET 4             /* modules of quiet zone around the symbol */
#define QR_PIXELS 900          /* target symbol size in pixels */

#define C_BG 0x000000u
#define C_FG 0xf0f0f0u
#define C_DIM 0x808080u
#define C_MARK 0x2f6fedu

/* Device input. The menu's poll consumes edges and owns the reset combo; the
 * viewer needs the raw held state so "power held" can mean exit. */
__attribute__((weak)) int lk_device_memu_raw(unsigned *pressed)
{
    (void)pressed;
    return -1;
}

static void present(struct lk_fb_console *fb)
{
    fb->dirty = 1;
    lk_simplefb_flush(fb);
}

static void clear(struct lk_fb_console *fb, int W, int H)
{
    lk_fb_fill_rect(fb, 0, 0, W, H, C_BG);
}

/* Copy the line at `index` of the wrapped transcript into `out`.
 * Returns 1 when the line exists, 0 at end of transcript. */
static int line_at(const char *text, lk_u32 length, lk_u32 index, char *out)
{
    lk_u32 line = 0, column = 0;
    for (lk_u32 i = 0; i < length; ++i) {
        char c = text[i];
        if (c == '\r') continue;
        int break_line = (c == '\n') || column == VIEW_COLS;
        if (break_line) {
            if (line == index) { out[column] = 0; return 1; }
            ++line;
            column = 0;
            if (c == '\n') continue;
        }
        if (line == index && column < VIEW_COLS) out[column] = c;
        ++column;
    }
    if (line == index && column) { out[column] = 0; return 1; }
    return 0;
}

static lk_u32 line_count(const char *text, lk_u32 length)
{
    lk_u32 line = 0, column = 0;
    for (lk_u32 i = 0; i < length; ++i) {
        char c = text[i];
        if (c == '\r') continue;
        if (c == '\n' || column == VIEW_COLS) { ++line; column = 0; if (c == '\n') continue; }
        ++column;
    }
    return column ? line + 1 : line;
}

static void draw_frame(struct lk_fb_console *fb, const uint8_t *modules,
                       int size, int x0, int y0, int scale)
{
    int total = (size + QR_QUIET * 2) * scale;
    lk_fb_fill_rect(fb, x0, y0, total, total, 0xffffffu);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            if (qrcodegen_getModule(modules, x, y))
                lk_fb_fill_rect(fb, x0 + (x + QR_QUIET) * scale,
                                y0 + (y + QR_QUIET) * scale, scale, scale, 0x000000u);
}

void lk_log_view_run(struct lk_fb_console *fb)
{
    if (!fb || !fb->pixels) return;
    const int W = (int)fb->framebuffer.width, H = (int)fb->framebuffer.height;
    const lk_u32 length = lk_log_record.length;
    const char *text = (const char *)lk_log_record.text;
    const int visible = (H - VIEW_HEADER_H - VIEW_FOOTER_H) / VIEW_LINE_H;
    lk_u32 top = 0;          /* first visible wrapped line */
    lk_u32 total = line_count(text, length);
    int qr = 0, frame = 0;
    lk_u32 frames = 0;
    lk_u64 next_frame = 0, power_since = 0;
    unsigned previous = 0;

    static uint8_t qr_code[qrcodegen_BUFFER_LEN_MAX];
    static uint8_t qr_temp[qrcodegen_BUFFER_LEN_MAX];

    if (length < 8) {
        clear(fb, W, H);
        lk_fb_draw_text(fb, 24, H / 2, "no log recorded", C_FG, C_BG, 2);
        present(fb);
        return;
    }
    frames = (length + QR_CHUNK - 1) / QR_CHUNK;

    int first_draw = 1;
    lk_u64 repeat = 0;
    for (;;) {
        const lk_u64 now = lk_cpu_ticks();
        const lk_u64 hz = lk_cpu_counter_frequency();
        unsigned pressed = 0;
        int redraw = 0;
        if (lk_device_memu_raw(&pressed)) break;
        if ((pressed & LK_KEY_POWER) && !(previous & LK_KEY_POWER)) power_since = now;
        if (!(pressed & LK_KEY_POWER)) power_since = 0;
        if (power_since && now - power_since > hz) break;

        /* Act on the edges before drawing, so the frame painted below already
         * shows the result. The loop only paints when something changed: a
         * full-page redraw plus a DSI submit takes long enough that painting
         * every pass dropped the raw-input sampling rate to 1-2 Hz, and a
         * normal-length press fell between two samples. */
        const unsigned rising = (pressed ^ previous) & pressed;
        previous = pressed;
        if (rising & LK_KEY_DOWN) {
            if (qr) { frame = (frame + 1) % (int)frames; next_frame = now + hz; }
            else if (top + 1 < total) ++top;
            redraw = 1;
        }
        if (rising & LK_KEY_UP) {
            if (qr) { frame = (frame + (int)frames - 1) % (int)frames; next_frame = now + hz; }
            else if (top) --top;
            redraw = 1;
        }
        if (rising & LK_KEY_POWER) {
            qr = !qr;
            next_frame = 0;
            redraw = 1;
        }
        if (!qr && (pressed & (LK_KEY_UP | LK_KEY_DOWN))) {
            /* Holding a volume key scrolls continuously. */
            if (!repeat) repeat = now + hz / 2;
            else if (now > repeat) {
                repeat = now + hz / 12;
                if ((pressed & LK_KEY_DOWN) && top + 1 < total) { ++top; redraw = 1; }
                if ((pressed & LK_KEY_UP) && top) { --top; redraw = 1; }
            }
        } else {
            repeat = 0;
        }
        if (qr) {
            if (!next_frame) { next_frame = now + hz; redraw = 1; }
            else if (now >= next_frame) {
                next_frame = now + hz;
                frame = (frame + 1) % (int)frames;
                redraw = 1;
            }
        }
        if (first_draw) { redraw = 1; first_draw = 0; }
        if (!redraw) {
            lk_platform_watchdog_pet();
            continue;
        }

            clear(fb, W, H);
            char line[VIEW_COLS + 2];
            if (!qr) {
                lk_fb_draw_text(fb, 24, 24, "Logs  up/down=scroll  power=QR", C_DIM, C_BG, 1);
                for (int i = 0; i < visible && top + i < total; ++i) {
                    if (!line_at(text, length, top + (lk_u32)i, line)) break;
                    lk_fb_draw_text(fb, 24, VIEW_HEADER_H + i * VIEW_LINE_H, line,
                                    C_FG, C_BG, 1);
                }
                char footer[48];
                lk_u32 at = 0;
                const char *word = "line ";
                while (*word) footer[at++] = *word++;
                lk_u32 value = top + 1;
                char digits[12]; int n = 0;
                do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
                while (n) footer[at++] = digits[--n];
                footer[at++] = '/';
                value = total; n = 0;
                do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
                while (n) footer[at++] = digits[--n];
                footer[at] = 0;
                lk_fb_draw_text(fb, 24, H - VIEW_FOOTER_H + 24, footer, C_DIM, C_BG, 1);
            } else {
                lk_fb_fill_rect(fb, 0, 0, W, 4, C_MARK);
                /* Frame header keeps the receiver able to order the carousel:
                 * "YX <seq>/<total>" then the raw transcript bytes. */
                char payload[QR_CHUNK + 32];
                lk_u32 at = 0;
                payload[at++] = 'Y'; payload[at++] = 'X'; payload[at++] = ' ';
                lk_u32 v = (lk_u32)frame + 1, n = 0; char digits[12];
                do { digits[n++] = (char)('0' + v % 10); v /= 10; } while (v);
                while (n) payload[at++] = digits[--n];
                payload[at++] = '/';
                v = frames; n = 0;
                do { digits[n++] = (char)('0' + v % 10); v /= 10; } while (v);
                while (n) payload[at++] = digits[--n];
                payload[at++] = '\n';
                lk_u32 start = (lk_u32)frame * QR_CHUNK;
                lk_u32 take = length - start < QR_CHUNK ? length - start : QR_CHUNK;
                for (lk_u32 i = 0; i < take && at + 1 < sizeof(payload); ++i) {
                    char c = text[start + i];
                    payload[at++] = (c == '\r' || c == '\t') ? ' ' : c;
                }
                payload[at] = 0;
                int ok = qrcodegen_encodeText(payload, qr_temp, qr_code,
                                              qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN,
                                              10, qrcodegen_Mask_AUTO, true);
                if (ok) {
                    int size = qrcodegen_getSize(qr_code);
                    int scale = QR_PIXELS / (size + QR_QUIET * 2);
                    if (scale < 1) scale = 1;
                    int total_px = (size + QR_QUIET * 2) * scale;
                    draw_frame(fb, qr_code, size,
                               (W - total_px) / 2, (H - total_px) / 2, scale);
                    lk_fb_draw_text(fb, 24, H - VIEW_FOOTER_H + 24,
                                    "scan, power=back", C_DIM, C_BG, 1);
                }
            }
            present(fb);

        lk_platform_watchdog_pet();
    }
    clear(fb, W, H);
    present(fb);
}
