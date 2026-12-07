#pragma once

#include <lk/types.h>

struct lk_fb_console;

/* Full-screen log viewer: scrollable text plus an automatic QR carousel that
 * a phone camera reads. Returns when the user holds the power key, leaving the
 * menu to repaint itself. No allocation, no storage access, no reboot. */
void lk_log_view_run(struct lk_fb_console *console);
