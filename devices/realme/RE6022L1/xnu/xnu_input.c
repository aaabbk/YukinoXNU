/* MT6989 input adapters, first stage.
 *
 * The HID service always links against these hooks, so a board without a
 * ported touch/button transport must still answer. Returning -1 means "backend
 * not ready": YukinoHIDTouch and YukinoHIDButtons retry on their next timer
 * instead of claiming a device whose registers nobody has verified. This is
 * deliberately not a fake success - a wrong success would advertise a
 * /dev/input node that never produces events.
 */
#include <lk/xnu_touch.h>
#include <lk/xnu_buttons.h>
#include <string.h>

int yukino_touch_open(void (*delay_ms)(unsigned))
{
    (void)delay_ms;
    return -1;
}

int yukino_touch_poll(struct lk_touch_frame *frame)
{
    (void)frame;
    return -1;
}

void yukino_touch_bounds(lk_u32 *width, lk_u32 *height)
{
    if (width) *width = 0;
    if (height) *height = 0;
}

void yukino_touch_diagnostics(struct lk_touch_diagnostics *diagnostics)
{
    if (diagnostics) memset(diagnostics, 0, sizeof(*diagnostics));
}

int yukino_buttons_open(void)
{
    return -1;
}

int yukino_buttons_sample(unsigned *pressed)
{
    if (pressed) *pressed = 0;
    return -1;
}
