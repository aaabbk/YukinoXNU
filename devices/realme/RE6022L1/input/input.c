#include <lk/memu.h>
#include <lk/cpu.h>
#include <lk/log.h>
#include <lk/platform.h>
#include <lk/probe.h>
#include <platform/keys.h>
#include <lk/platform.h>

/* MT6989 keypad (mtk-kpd): five 16-bit memory registers, one bit per hardware
 * key number, and the bit reads 0 while that key is held.
 *
 *   KP_STA     0x0000      KP_MEM1 0x0004 (hw  0..15)
 *   KP_MEM2    0x0008      (hw 16..31)          KP_MEM3 0x000c (32..47)
 *   KP_MEM4    0x0010      (48..63)             KP_MEM5 0x0014 (64..71)
 *   KP_DEBOUNCE 0x0018     KP_SEL 0x0020        KP_EN   0x0024
 *
 * RMX5060 kp@1c00e000 (dts/live.dts) declares the three menu keys:
 *   mediatek,hw-pwrkey = 0x08   mediatek,sw-pwrkey = 0x74 (KEY_POWER 116)
 *   mediatek,hw-rstkey = 0x11   mediatek,sw-rstkey = 0x73 (KEY_VOLUMEUP 115)
 *   mediatek,hw-init-map[0] = 0x72                    (KEY_VOLUMEDOWN 114)
 * so hardware key 0 is volume-down, 8 is power and 17 is volume-up. Stock LK
 * reads the same properties (BL2_EXT FUN_40029af4) and reaches the same block
 * through KP_EN at 0x24 and KP_DEBOUNCE at 0x18.
 */
#define KP_BASE 0x1c00e000UL
/* Volume-down is not in the key matrix on this product: the device tree muxes
 * it to GPIO mode ("pinctrl-names = volume_down_as_int", pinmux 0xb00 = pin
 * 11, function 0) and hands it to the keypad driver as an interrupt.
 * keypad,volume-down = <0x73 0x0b 0x00> names the same pin (0x0b).
 *
 * gpio@10005000 is the MT6989 GPIO controller. pinctrl-mt6989.c gives the data
 * -in layout as PIN_FIELD_BASE(0, 31, 0, 0x0200, 0x10, 0, 1): register
 * 0x10005200, one bit per pin, so bit 11 is the pad level of this key. */
#define GPIO_BASE 0x10005000UL
#define GPIO_DIN0 0x0200UL
#define VOLUME_DOWN_PIN 11U
#define KP_MEM1 0x0004UL
#define KP_MEM5 0x0014UL
#define KP_EN   0x0024UL

#define HW_VOLUME_DOWN 0U
#define HW_POWER       8U
#define HW_VOLUME_UP   17U

static struct lk_key_edges edges;
static struct lk_pmif pmif;
static lk_u64 interval, last_poll, tick_hz;
static lk_u16 last_raw[5];
static unsigned char last_status, last_intc, last_ints;
static lk_u32 last_gpio, have_gpio;
static lk_u32 samples;   /* heartbeat ring cursor */
static lk_u64 next_sample, combo_since;
static int available, have_raw, have_pmic;

static lk_u32 put_hex4(lk_u32 n, char *out, lk_u16 value)
{
    static const char digits[] = "0123456789abcdef";
    out[n++] = ' ';
    out[n++] = digits[(value >> 12) & 15];
    out[n++] = digits[(value >> 8) & 15];
    out[n++] = digits[(value >> 4) & 15];
    out[n++] = digits[value & 15];
    return n;
}

static int read_volume_gpio(lk_u32 *pressed)
{
    lk_u32 value = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(GPIO_BASE + GPIO_DIN0), &value))
        return -1;
    /* The pad idles high and the key shorts it to ground. */
    *pressed = ((value >> VOLUME_DOWN_PIN) & 1U) == 0;
    return 0;
}

/* MT6363 status block: 0x1e TOPSTATUS, 0x90f PSC_TOP_INT_CON0 (enable) and
 * 0x91b PSC_TOP_INT_STATUS0 (latched interrupt). Reading all three separates
 * "the key is not wired to this register" from "the interrupt never fired". */
static int read_pmic(unsigned char *status, unsigned char *intc, unsigned char *ints)
{
    unsigned char a = 0, b = 0, c = 0;
    if (!have_pmic) return -1;
    if (mt6989_pmic_topstatus(&pmif, &a)) return -1;
    if (lk_pmif_read8(&pmif, MT6989_PMIC_SLAVE, 0x90f, &b)) return -1;
    if (lk_pmif_read8(&pmif, MT6989_PMIC_SLAVE, 0x91b, &c)) return -1;
    *status = a; *intc = b; *ints = c;
    return 0;
}

static int read_mem(lk_u16 raw[5])
{
    for (lk_u32 i = 0; i < 5; ++i) {
        lk_u32 value = 0;
        if (lk_probe_read16((const volatile __UINT16_TYPE__ *)(lk_uptr)(KP_BASE + KP_MEM1 + i * 4),
                            &value))
            return -1;
        raw[i] = (lk_u16)value;
    }
    return 0;
}

static int held(const lk_u16 raw[5], lk_u32 hw)
{
    if (hw >= 72) return 0;
    return ((raw[hw >> 4] >> (hw & 15)) & 1U) == 0;
}

/* One line per change, in the sticky slots, so a single boot reports which
 * hardware key numbers this panel actually drives. */
static void note_raw(lk_u32 slot, const char *tag, const lk_u16 raw[5],
                     unsigned char status, unsigned char intc, unsigned char ints,
                     lk_u32 gpio)
{
    static const char digits[] = "0123456789abcdef";
    char line[120];
    lk_u32 n = 0;
    line[n++] = 'k'; line[n++] = ' ';
    while (*tag) line[n++] = *tag++;
    n = put_hex4(n, line, raw[0]);
    n = put_hex4(n, line, raw[4]);
    line[n++] = ' '; line[n++] = 't'; line[n++] = '=';
    line[n++] = digits[(status >> 4) & 15];
    line[n++] = digits[status & 15];
    line[n++] = ' '; line[n++] = 'n'; line[n++] = '=';
    line[n++] = digits[(intc >> 4) & 15];
    line[n++] = digits[intc & 15];
    line[n++] = ' '; line[n++] = 's'; line[n++] = '=';
    line[n++] = digits[(ints >> 4) & 15];
    line[n++] = digits[ints & 15];
    line[n++] = ' '; line[n++] = 'g'; line[n++] = '=';
    for (int shift = 28; shift >= 0; shift -= 4) line[n++] = digits[(gpio >> shift) & 15];
    line[n] = 0;
    lk_platform_note_long(slot, line);
}

/* The menu is drawn after this returns, so a stage that blocks leaves the text
 * log on screen as the only evidence. Each risky block below announces itself
 * first: the last line the panel shows names the step that never came back. */
int lk_device_memu_input_init(void)
{
    lk_u32 enabled = 0;
    available = 0;
    have_raw = 0;
    have_pmic = 0;
    have_gpio = 0;
    /* Slot 2 keeps the last stage across a warm reset, where the panel text is
     * gone but the note is not. */
    lk_platform_note(2, "keys kp");
    lk_puts("YukinoXNU: keys kp@1c00e000\n");
    if (lk_probe_read16((const volatile __UINT16_TYPE__ *)(lk_uptr)(KP_BASE + KP_EN), &enabled) ||
        !(enabled & 1)) {
        lk_puts("YukinoXNU: keypad unavailable en=");
        lk_puthex(enabled); lk_puts("\n");
        return -2;
    }
    lk_platform_note(2, "keys kp ok");
    lk_puts("YukinoXNU: keys kp en=");
    lk_puthex(enabled); lk_puts("\n");
    lk_u32 frequency = lk_cpu_counter_frequency();
    if (frequency < 1000 || frequency > 1000000000) return -2;
    tick_hz = frequency;
    interval = frequency / 200;
    last_poll = lk_cpu_ticks();
    next_sample = last_poll + frequency;
    lk_key_edges_init(&edges, (lk_u64)frequency * 30 / 1000);
    /* Power and the home/volume-up pair live on the MT6363, which the stock
     * key driver reads as MT6363_TOPSTATUS (0x1e): mask 0x1 power, mask 0x3
     * home, and a bit reads 0 while held. The keypad matrix only ever carries
     * volume-down on this product. */
    unsigned char id = 0;
    lk_platform_note(2, "keys pmic");
    lk_puts("YukinoXNU: keys pmic@1cc04000\n");
    int pmif_status = mt6989_pmif_open(&pmif);
    lk_puts("YukinoXNU: keys pmif stage=");
    lk_puthex((lk_u32)pmif.stage);
    lk_puts(" id=");
    lk_puthex(id);
    if (!pmif_status && !lk_pmif_read8(&pmif, MT6989_PMIC_SLAVE, 0xb, &id) &&
        id == 0x63) have_pmic = 1;
    lk_puts(" rd=");
    lk_puthex(id);
    lk_puts(" ok=");
    lk_putdec((lk_u64)have_pmic);
    lk_puts("\n");
    lk_platform_note(2, "keys pmic ok");
    if (have_pmic && read_pmic(&last_status, &last_intc, &last_ints)) have_pmic = 0;
    lk_platform_note(2, "keys gpio");
    lk_puts("YukinoXNU: keys gpio@10005200\n");
    if (!read_mem(last_raw)) { have_raw = 1; }
    have_gpio = !read_volume_gpio(&last_gpio);
    available = 1;
    lk_platform_note(2, "keys ready");
    note_raw(5, "boot", last_raw, last_status, last_intc, last_ints, last_gpio);
    lk_puts("YukinoXNU: menu keys:");
    if (have_gpio) lk_puts(" volume-down(gpio)");
    if (have_pmic) lk_puts(" volume-up power(pmic)");
    if (!have_gpio && !have_pmic) lk_puts(" none detected");
    lk_puts("\n");
    return 0;
}

/* Raw held state for the log viewer. The menu's poll owns the reset combo and
 * edge detection; a viewer that needs "is this key still down" must not arm
 * either. Returns 0 and the pressed bits, or -1 when no backend answers. */
int lk_device_memu_raw(unsigned *pressed)
{
    if (!pressed || !available) return -1;
    lk_u16 raw[5];
    if (read_mem(raw)) {
        available = 0;
        return -1;
    }
    lk_u32 gpio = last_gpio;
    int gpio_ok = 0;
    if (have_gpio && !read_volume_gpio(&gpio)) gpio_ok = 1;
    unsigned char status = last_status, intc = last_intc, ints = last_ints;
    int pmic_ok = !read_pmic(&status, &intc, &ints);
    lk_u32 bits = 0;
    if (have_gpio ? (gpio != 0) : (held(raw, HW_VOLUME_DOWN) != 0)) bits |= LK_KEY_DOWN;
    if (pmic_ok && !(status & 0x8)) bits |= LK_KEY_UP;
    if (pmic_ok && !(status & 0x2)) bits |= LK_KEY_POWER;
    *pressed = bits;
    return 0;
}

enum lk_memu_key lk_device_memu_poll(void)
{
    lk_u64 now = lk_cpu_ticks();
    if (!available || now - last_poll < interval) return LK_MEMU_NONE;
    last_poll = now;
    lk_u16 raw[5];
    if (read_mem(raw)) {
        available = 0;
        return lk_key_edges_update(&edges, ~0U, now);
    }
    lk_u32 gpio = last_gpio;
    int gpio_ok = 0;
    if (have_gpio && !read_volume_gpio(&gpio)) gpio_ok = 1;
    else if (have_gpio) have_gpio = 0;
    unsigned char status = last_status, intc = last_intc, ints = last_ints;
    int pmic_ok = !read_pmic(&status, &intc, &ints);
    if (!pmic_ok) have_pmic = 0;
    if (have_raw) {
        int changed = pmic_ok && (status != last_status || intc != last_intc || ints != last_ints);
        if (gpio_ok && gpio != last_gpio) changed = 1;
        for (lk_u32 i = 0; i < 5; ++i)
            if (raw[i] != last_raw[i]) changed = 1;
        if (changed) note_raw(5, "chg", raw, status, intc, ints, gpio);
    }
    /* Heartbeat into a six-slot ring so a key pressed at any moment leaves a
     * trail: slots 10..15 are free once the capture succeeds. */
    if (now >= next_sample) {
        next_sample = now + tick_hz;
        note_raw(10 + (samples % 6), "s", raw, status, intc, ints, gpio);
        ++samples;
    }
    for (lk_u32 i = 0; i < 5; ++i) last_raw[i] = raw[i];
    if (pmic_ok) { last_status = status; last_intc = intc; last_ints = ints; }
    if (gpio_ok) last_gpio = gpio;
    have_raw = 1;
    lk_u32 pressed = 0;
    if (have_gpio ? (last_gpio != 0) : (held(raw, HW_VOLUME_DOWN) != 0)) pressed |= LK_KEY_DOWN;
    /* Observed on RMX5060: TOPSTATUS sits at 0x1a and drops to 0x12 while a
     * side key is held, i.e. bit3 clears (active low) and returns. bit1 stays
     * high in both samples, so it is the other key and reads released. bit0 is
     * clear even with no key touched, so it is not a key line at all; treating
     * it as the power key would hold power down forever.
     */
    if (pmic_ok && !(status & 0x8)) pressed |= LK_KEY_UP;
    if (pmic_ok && !(status & 0x2)) pressed |= LK_KEY_POWER;
    /* Escape hatch: both volume keys held together for two seconds performs a
     * warm reset. That is the only way out of the menu when the AP watchdog is
     * stopped, and a warm reset is what keeps ramoops readable afterwards. */
    if ((pressed & (LK_KEY_UP | LK_KEY_DOWN)) == (LK_KEY_UP | LK_KEY_DOWN)) {
        if (!combo_since) combo_since = now;
        else if (now - combo_since >= tick_hz * 2) {
            lk_platform_note_long(5, "k combo reset");
            lk_puts("YukinoXNU: volume-up + volume-down held: resetting\n");
            lk_platform_reboot();
        }
    } else combo_since = 0;
    return lk_key_edges_update(&edges, pressed, now);
}
