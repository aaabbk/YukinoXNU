#include <platform/usb_probe.h>

#include <lk/log.h>
#include <lk/platform.h>
#include <lk/probe.h>

/* MT6989 SSUSB. Both bases are the first two reg tuples of usb0@11201000 in
 * the live device tree:
 *
 *   reg = <0 0x11201000 0 0x2e00  0 0x11203e00 0 0x100>;
 *   reg-names = "mac", "ippc";
 *
 * Offsets are the "SSUSB_DEV_BASE / SSUSB_EPCTL_CSR_BASE / SSUSB_USB2_CSR_BASE
 * / SSUSB_USB3_MAC_CSR_BASE" blocks plus the IPPC block from the vendor
 * register map (drivers/usb/mtu3/mtu3_hw_regs.h).
 */
#define USB_MAC       0x11201000UL
#define USB_IPPC      0x11203e00UL

#define DEV(x)        (USB_MAC + (x))
#define EPCTL(x)      (USB_MAC + 0x0800UL + (x))
#define USB2(x)       (USB_MAC + 0x2400UL + (x))
#define USB3MAC(x)    (USB_MAC + 0x1400UL + (x))
#define IPPC(x)       (USB_IPPC + (x))

#define IPPC_PW_CTRL2       IPPC(0x08)
#define IPPC_PW_STS1        IPPC(0x10)
#define IPPC_PW_STS2        IPPC(0x14)
#define IPPC_U2_CTRL        IPPC(0x50)
#define IPPC_HW_ID          IPPC(0xa0)
#define USB2_POWER_MGMT     USB2(0x04)

/* mtu3_hw_regs.h bit positions. */
#define SSUSB_IP_DEV_PDN            (1U << 0)   /* PW_CTRL2 */
#define SSUSB_U2_PORT_DIS           (1U << 0)   /* U2_CTRL */
#define SSUSB_U2_PORT_PDN           (1U << 1)
#define SSUSB_U2_PORT_HOST          (1U << 2)
#define SSUSB_U2_PORT_VBUSVALID     (1U << 9)
#define SSUSB_SYSPLL_STABLE         (1U << 0)   /* PW_STS1 */
#define SSUSB_REF_RST_B_STS         (1U << 8)
#define SSUSB_SYS125_RST_B_STS      (1U << 10)
#define SSUSB_U2_MAC_SYS_RST_B_STS  (1U << 0)   /* PW_STS2 */
#define SOFT_CONN                   (1U << 6)   /* USB2 POWER_MANAGEMENT */
#define SUSPENDM_ENABLE             (1U << 0)

#define PW_STS1_READY (SSUSB_SYSPLL_STABLE | SSUSB_REF_RST_B_STS | SSUSB_SYS125_RST_B_STS)

static lk_u32 put_text(char *out, lk_u32 at, const char *text)
{
    while (*text) out[at++] = *text++;
    return at;
}

static lk_u32 put_hex8(char *out, lk_u32 at, lk_u32 value)
{
    for (lk_u32 i = 0; i < 8; ++i) {
        lk_u32 digit = (value >> (28 - 4 * i)) & 15;
        out[at++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
    }
    return at;
}

/* Sticky slot: the ramoops console is rewritten by the next boot, and booting
 * Android replaces it outright, so a verdict that only lives in the console is
 * gone exactly when it is wanted. Three values per line is the useful shape
 * here; the note is never longer than a slot. */
static void note_three(lk_u32 slot, const char *label,
                       const char *name0, lk_u32 value0,
                       const char *name1, lk_u32 value1,
                       const char *name2, lk_u32 value2)
{
    char text[128];
    lk_u32 at = put_text(text, 0, label);
    at = put_text(text, at, name0); at = put_text(text, at, "=0x"); at = put_hex8(text, at, value0);
    at = put_text(text, at, name1); at = put_text(text, at, "=0x"); at = put_hex8(text, at, value1);
    at = put_text(text, at, name2); at = put_text(text, at, "=0x"); at = put_hex8(text, at, value2);
    text[at] = 0;
    lk_platform_note_long(slot, text);
}

/* Names are passed at the call site and never stored in a table: an array of
 * string pointers would need R_AARCH64_ABS64 relocations, and this image is
 * position independent by construction (build/check-image.py refuses them). */
static void show2(const char *first, lk_u32 first_address,
                  const char *second, lk_u32 second_address)
{
    lk_u32 value = 0;
    lk_puts(first);
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)first_address, &value)) {
        lk_puts("=FAULT");
    } else {
        lk_puts("="); lk_puthex(value);
    }
    lk_puts(" ");
    lk_puts(second);
    value = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)second_address, &value)) {
        lk_puts("=FAULT");
    } else {
        lk_puts("="); lk_puthex(value);
    }
    lk_puts("\n");
}

static void probe_clocks(void);

void lk_platform_usb_probe(void)
{
    /* Clock and power state first: if these do not read back as real silicon,
     * every later register is meaningless and the bring-up has to start at
     * the clock gates instead of the controller. */
    lk_puts("YukinoXNU: usb ippc\n");
    probe_clocks();
    show2("pw_ctrl0", IPPC(0x00), "pw_ctrl2", IPPC_PW_CTRL2);
    show2("pw_sts1", IPPC_PW_STS1, "pw_sts2", IPPC_PW_STS2);
    show2("u3_ctrl", IPPC(0x30), "u2_ctrl", IPPC_U2_CTRL);
    show2("hw_id", IPPC_HW_ID, "hw_sub_id", IPPC(0xa4));

    /* The MAC registers live behind the device power domain. Reading them
     * while IPPC still reports SSUSB_IP_DEV_PDN means reading an unclocked
     * block: the bus can return a DECERR or, worse, hang the interconnect. */
    lk_u32 control = 0, status = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_CTRL2, &control)) {
        lk_puts("YukinoXNU: usb mac skipped: ippc unreadable\n");
        return;
    }
    if (control & SSUSB_IP_DEV_PDN) {
        lk_puts("YukinoXNU: usb mac skipped: device power down set\n");
        note_three(26, "usb", " pw_ctrl2", control, " pw_sts2", 0, " hw_id", 0);
        return;
    }
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_STS2, &status)) {
        lk_puts("YukinoXNU: usb mac skipped: pw_sts2 unreadable\n");
        note_three(26, "usb", " pw_ctrl2", control, " pw_sts2", 0, " hw_id", 0);
        return;
    }
    if (!(status & SSUSB_U2_MAC_SYS_RST_B_STS)) {
        lk_puts("YukinoXNU: usb mac skipped: u2 mac still in reset\n");
        note_three(26, "usb", " pw_ctrl2", control, " pw_sts2", status, " hw_id", 0);
        return;
    }
    lk_puts("YukinoXNU: usb mac\n");
    show2("lv1isr", DEV(0x0000), "lv1ier", DEV(0x0004));
    show2("cap_ep0ffsz", DEV(0x0c04), "cap_epinfo", DEV(0x0c10));
    show2("misc_ctrl", DEV(0x0c84), "device_conf", EPCTL(0x00));
    show2("power_mgmt", USB2_POWER_MGMT, "usb3_config", USB3MAC(0x1c));
    lk_u32 id = 0;
    if (!lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_HW_ID, &id))
        note_three(26, "usb", " pw_ctrl2", control, " pw_sts2", status, " hw_id", id);
}

static int wait_bit(lk_u32 address, lk_u32 mask, lk_u32 want, lk_u32 rounds)
{
    for (lk_u32 round = 0; round < rounds; ++round) {
        lk_u32 value = 0;
        if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)address, &value)) return -1;
        if ((value & mask) == want) return 0;
        for (volatile lk_u32 spin = 0; spin < 1000; ++spin) __asm__ volatile("yield");
    }
    return -1;
}

/* Clock and power-domain telemetry, read-only.
 *
 *   topckgen CLK_CFG_9 / CLK_CFG_10   drivers/clk/mediatek/clk-mt6989.c:66-69
 *     -> the muxes named usb_sel (CLK_TOP_USB_TOP_SEL = 37, the sys_ck that
 *        dt lists as <0x1a 0x25>) and ssusb_xhci_sel (38, <0x1a 0x26>).
 *        Parents: 0 = tck_26m_mx9_ck, 1 = univpll_d5_d2.
 *   SPM 0x1c001000 + 0xE10              drivers/soc/mediatek/mtk-scpsys-mt6989.c:359
 *     -> the peri-usb0 domain: CTL at +0xE10, ACK/status at +0xE14. Its caps
 *        carry IS_PWR_CON_ON, so the domain may already be up; reading the
 *        ack bit before writing anything is how that gets settled. */
#define TOPCKGEN_BASE 0x10000000UL
#define SPM_BASE      0x1c001000UL
#define PD_USB0_CTL   (SPM_BASE + 0xe10UL)
#define PD_USB0_STA   (SPM_BASE + 0xe14UL)

static void probe_clocks(void)
{
    show2("top_cfg9", TOPCKGEN_BASE + 0x00a0UL, "top_cfg10", TOPCKGEN_BASE + 0x00b0UL);
    show2("pd_usb0", PD_USB0_CTL, "pd_usb0_sta", PD_USB0_STA);
    lk_u32 top9 = 0, top10 = 0, ctl = 0, sta = 0;
    if (!lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(TOPCKGEN_BASE + 0x00a0UL), &top9) &&
        !lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(TOPCKGEN_BASE + 0x00b0UL), &top10) &&
        !lk_probe_read32((const volatile lk_u32 *)(lk_uptr)PD_USB0_CTL, &ctl) &&
        !lk_probe_read32((const volatile lk_u32 *)(lk_uptr)PD_USB0_STA, &sta)) {
        lk_u32 cksta = 0;
        if (!lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(TOPCKGEN_BASE + 0x0234UL), &cksta)) {
            lk_puts("YukinoXNU: usb cksta1="); lk_puthex(cksta);
            lk_puts(" cfg9="); lk_puthex(top9);
            lk_puts(" cfg10="); lk_puthex(top10); lk_puts("\n");
            /* The sticky line carries the two registers that decide the next
             * move: the mux status (is usb_sel actually toggling) and the
             * domain state. cfg9 is already known to select univpll_d5_d2. */
            note_three(29, "usb clk", " cksta1", cksta, " pd", ctl, " sta", sta);
        } else {
            note_three(29, "usb clk", " cfg9", top9, " pd", ctl, " sta", sta);
        }
    }
}

void lk_platform_usb_bringup(void)
{
    lk_u32 sts1 = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_STS1, &sts1)) {
        lk_puts("YukinoXNU: usb up refused: sts1 unreadable\n");
        return;
    }
    /* ssusb_check_clocks() (mtu3_plat.c:395) requires all three before the
     * block may be touched. A write with the clocks missing is a bus hang,
     * not a failed write, so this gate is never skipped. */
    if ((sts1 & PW_STS1_READY) != PW_STS1_READY) {
        lk_puts("YukinoXNU: usb up refused: clocks not stable sts1=");
        lk_puthex(sts1); lk_puts("\n");
        note_three(27, "usb up", " sts1", sts1, " sts2", 0, " pm", 0);
        return;
    }
    lk_u32 control = 0, u2 = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_CTRL2, &control) ||
        lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_U2_CTRL, &u2)) {
        lk_puts("YukinoXNU: usb up refused: ippc unreadable\n");
        return;
    }
    if ((control & SSUSB_IP_DEV_PDN) &&
        lk_probe_write32((volatile lk_u32 *)(lk_uptr)IPPC_PW_CTRL2, control & ~SSUSB_IP_DEV_PDN)) {
        lk_puts("YukinoXNU: usb up refused: dev_pdn write\n");
        return;
    }
    /* mtu3_device_enable() clears port disable, port power down and host select
     * together; the port cannot be reached until all three are gone. */
    lk_u32 u2_want = u2 & ~(SSUSB_U2_PORT_DIS | SSUSB_U2_PORT_PDN |
                            SSUSB_U2_PORT_HOST | SSUSB_U2_PORT_VBUSVALID);
    if (lk_probe_write32((volatile lk_u32 *)(lk_uptr)IPPC_U2_CTRL, u2_want)) {
        lk_puts("YukinoXNU: usb up refused: u2_ctrl write\n");
        return;
    }
    lk_u32 sts1_after = 0;
    if (!lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_STS1, &sts1_after)) {
        lk_puts("YukinoXNU: usb pdn cleared sts1="); lk_puthex(sts1_after);
        lk_puts(" pw_ctrl2="); lk_puthex(control & ~SSUSB_IP_DEV_PDN); lk_puts("\n");
    }
    if (wait_bit(IPPC_PW_STS2, SSUSB_U2_MAC_SYS_RST_B_STS,
                 SSUSB_U2_MAC_SYS_RST_B_STS, 2000)) {
        lk_u32 sts2 = 0;
        (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_STS2, &sts2);
        lk_puts("YukinoXNU: usb up: u2 mac reset never released sts2=");
        lk_puthex(sts2); lk_puts("\n");
        note_three(27, "usb up", " sts1", sts1, " sts2", sts2, " pm", 0);
        return;
    }
    /* mtu3_hs_softconn_set(true): SOFT_CONN | SUSPENDM_ENABLE. */
    lk_u32 management = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)USB2_POWER_MGMT, &management) ||
        lk_probe_write32((volatile lk_u32 *)(lk_uptr)USB2_POWER_MGMT,
                         management | SOFT_CONN | SUSPENDM_ENABLE)) {
        lk_puts("YukinoXNU: usb up: soft connect refused\n");
        return;
    }
    lk_u32 sts2 = 0, after = 0, back = 0, u2_now = 0;
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_STS2, &sts2);
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)USB2_POWER_MGMT, &after);
    /* Read everything back: a write that silently did nothing is the failure
     * mode this register block produces when the clock is missing. */
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_PW_CTRL2, &back);
    (void)lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC_U2_CTRL, &u2_now);
    lk_puts("YukinoXNU: usb up sts1="); lk_puthex(sts1);
    lk_puts(" sts2="); lk_puthex(sts2);
    lk_puts(" pm="); lk_puthex(after);
    lk_puts(" ctrl2="); lk_puthex(back);
    lk_puts(" u2="); lk_puthex(u2_now); lk_puts("\n");
    note_three(27, "usb up", " sts2", sts2, " ctrl2", back, " u2", u2_now);
}