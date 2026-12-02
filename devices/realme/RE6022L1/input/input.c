#include <lk/memu.h>
#include <lk/cpu.h>
#include <lk/log.h>
#include <lk/probe.h>

/* MT6989 keypad block: enable at +0x24 bit 0, matrix state at +0x04.
 * The captured DTS wires volume-down only; power/volume-up live on MT6363. */
#define KP_BASE 0x1c00e000UL

static struct lk_key_edges edges;
static lk_u64 interval, last_poll;
static int available;

int lk_device_memu_input_init(void)
{
    lk_u32 enabled = 0;
    available = 0;
    if (lk_probe_read16((const volatile __UINT16_TYPE__ *)(lk_uptr)(KP_BASE + 0x24), &enabled) ||
        !(enabled & 1)) {
        lk_puts("YukinoXNU: keypad unavailable\n");
        return -2;
    }
    lk_u32 frequency = lk_cpu_counter_frequency();
    if (frequency < 1000 || frequency > 1000000000) return -2;
    interval = frequency / 200;
    last_poll = lk_cpu_ticks();
    lk_key_edges_init(&edges, (lk_u64)frequency * 30 / 1000);
    available = 1;
    lk_puts("YukinoXNU: menu key: volume-down\n");
    return 0;
}

enum lk_memu_key lk_device_memu_poll(void)
{
    lk_u64 now = lk_cpu_ticks();
    if (!available || now - last_poll < interval) return LK_MEMU_NONE;
    last_poll = now;
    lk_u32 state = 0;
    if (lk_probe_read16((const volatile __UINT16_TYPE__ *)(lk_uptr)(KP_BASE + 0x04), &state)) {
        available = 0;
        return lk_key_edges_update(&edges, ~0U, now);
    }
    lk_u32 pressed = (state & 1) ? 0 : LK_KEY_DOWN;
    return lk_key_edges_update(&edges, pressed, now);
}
