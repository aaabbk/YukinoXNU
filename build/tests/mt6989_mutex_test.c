/* Host regression for the MT6989 mutex path. It models the register file the
 * RMX5060 capture actually showed (instance 0 armed, EN 0) and asserts the two
 * properties that were wrong before: detection follows MOD, and the arm write
 * lands on 0x20 + 0x20*id instead of the dead 0xA0 macro. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <platform/display.h>

#define OVL  ((volatile lk_u32 *)0x1000UL)
#define DSI  ((volatile lk_u32 *)0x2000UL)
#define MUX0 ((volatile lk_u32 *)0x3000UL) /* disp0 */
#define MUX1 ((volatile lk_u32 *)0x4000UL) /* disp1 */
#define MUX2 ((volatile lk_u32 *)0x5000UL) /* ovl0  */
#define MUX3 ((volatile lk_u32 *)0x6000UL) /* ovl1  */

static lk_u32 reg_ovl[0x1000 / 4], reg_dsi[0x1000 / 4];
static lk_u32 reg_mux[4][0x1000 / 4];
static int g_frame_done;

static lk_u32 *slot(volatile lk_u32 *base, lk_u32 offset) {
    switch ((lk_uptr)base) {
    case (lk_uptr)OVL: return &reg_ovl[offset / 4];
    case (lk_uptr)DSI: return &reg_dsi[offset / 4];
    case (lk_uptr)MUX0: return &reg_mux[0][offset / 4];
    case (lk_uptr)MUX1: return &reg_mux[1][offset / 4];
    case (lk_uptr)MUX2: return &reg_mux[2][offset / 4];
    default: return &reg_mux[3][offset / 4];
    }
}

lk_u32 mt6985_display_test_read(volatile lk_u32 *base, lk_u32 offset) {
    return *slot(base, offset);
}

void mt6985_display_test_write(volatile lk_u32 *base, lk_u32 offset, lk_u32 value) {
    if (base == DSI && offset == 0x0c) {           /* INTSTA is write-zero-to-clear */
        reg_dsi[offset / 4] &= value;
        return;
    }
    *slot(base, offset) = value;
    if (base == DSI && offset == 0x00 && (value & 1U)) {
        /* START raises FRAME_DONE and leaves the engine idle, like the panel. */
        g_frame_done = 1;
        reg_dsi[0x00c / 4] |= 1U << 4;
    }
}

static void seed(void) {
    memset(reg_ovl, 0, sizeof(reg_ovl));
    memset(reg_dsi, 0, sizeof(reg_dsi));
    memset(reg_mux, 0, sizeof(reg_mux));
    g_frame_done = 0;
    /* OVL0_2L exactly as captured on RMX5060. */
    reg_ovl[0x00c / 4] = 0x00e00001;   /* EN */
    reg_ovl[0x020 / 4] = 0x0adc04f0;   /* ROI 2780x1264 */
    reg_ovl[0x02c / 4] = 0x00000003;   /* L0|L1 enabled */
    reg_ovl[0x050 / 4] = 0x000021ff;   /* L1_CON */
    reg_ovl[0x058 / 4] = 0x0adc04f0;   /* L1_SRC_SIZE */
    reg_ovl[0x064 / 4] = 0x000013c0;   /* L1_PITCH 5056 */
    reg_ovl[0x0e0 / 4] = 0x00000001;   /* L1_EN */
    reg_ovl[0xf60 / 4] = 0xfd72f000;   /* L1_ADDR */
    /* Mutex: instance 0 carries the module mask, EN cleared after EOF. */
    reg_mux[0][0x030 / 4] = 0x5080b735; reg_mux[0][0x034 / 4] = 0x1a7;
    reg_mux[2][0x030 / 4] = 0x00008007; reg_mux[1][0x030 / 4] = 0x00008101;
    /* DSI command path: no COM_CTRL bit1, lanes/queue as captured. */
    reg_dsi[0x018 / 4] = 0x0001023c; reg_dsi[0x104 / 4] = 0x001f1f01;
    reg_dsi[0x060 / 4] = 0x00008001; reg_dsi[0x06c / 4] = 0x00050000;
}

int main(void) {
    seed();
    struct mt6985_display_view view = {OVL, DSI, MUX0, MUX2, MUX1, MUX3, 0};
    struct lk_memory_range range = {0xfd72f000UL, 0x28d0000UL};
    struct mt6985_display_scanout s;
    int status = mt6985_display_capture(&view, &range, &s);
    assert(status == 0 && "capture must accept the captured RMX5060 state");
    assert(s.mutex_id == 0 && "instance 0 is the one holding the module mask");
    assert(s.layer == 1);
    assert(s.framebuffer.base == 0xfd72f000UL);
    assert(s.framebuffer.width == 1264 && s.framebuffer.height == 2780);
    assert(s.framebuffer.stride == 5056);
    assert(!s.side_active && "disp1/ovl1 are not a paired companion here");

    status = mt6985_display_present_flags(&s, MT6985_PRESENT_MUTEX);
    if (status) fprintf(stderr, "present=%d refusal=%d (%s)\n", status, s.refusal,
                        mt6985_display_refusal_name(s.refusal));
    assert(status == 0 && "submission with only the mutex stage must complete");

    for (int bank = 0; bank < 4; ++bank) {
        assert(reg_mux[bank][0x020 / 4] == 1 && "EN=1 at 0x20 + 0x20*0 on every bank");
        assert(reg_mux[bank][0x008 / 4] == 0 && "INTEN cleared");
        assert(reg_mux[bank][0x0a0 / 4] == 0 && "0xA0 must stay untouched");
        assert(reg_mux[bank][0x030 / 4] ==
               (bank == 0 ? 0x5080b735U : bank == 1 ? 0x00008101U :
                bank == 2 ? 0x00008007U : 0) && "module masks are never rewritten");
    }
    assert(reg_ovl[0xf60 / 4] == 0xfd72f000UL && "layer address untouched");
    printf("mt6989 mutex: instance %u, EN at 0x%02x on four banks, masks preserved\n",
           s.mutex_id, 0x20 + s.mutex_id * 0x20);
    return 0;
}
