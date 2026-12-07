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

static void record_summary(lk_u32 control, lk_u32 status, lk_u32 id);

void lk_platform_usb_probe(void)
{
    /* Clock and power state first: if these do not read back as real silicon,
     * every later register is meaningless and the bring-up has to start at
     * the clock gates instead of the controller. */
    lk_puts("YukinoXNU: usb ippc\n");
    show2("pw_ctrl0", IPPC(0x00), "pw_ctrl2", IPPC(0x08));
    show2("pw_sts1", IPPC(0x10), "pw_sts2", IPPC(0x14));
    show2("u3_ctrl", IPPC(0x30), "u2_ctrl", IPPC(0x50));
    show2("hw_id", IPPC(0xa0), "hw_sub_id", IPPC(0xa4));

    /* The MAC registers live behind the device power domain. Reading them
     * while IPPC still reports SSUSB_IP_DEV_PDN (bit 0 of PW_CTRL2) means
     * reading an unclocked block: the bus can return a DECERR or, worse, hang
     * the interconnect. The bootloader leaves this bit set when it jumps with
     * USB down, so consult it before the second half of the inventory. */
    lk_u32 control = 0, status = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC(0x08), &control)) {
        lk_puts("YukinoXNU: usb mac skipped: ippc unreadable\n");
        return;
    }
    if (control & 1U) {
        lk_puts("YukinoXNU: usb mac skipped: device power down set\n");
        record_summary(control, 0, 0);
        return;
    }
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC(0x14), &status)) {
        lk_puts("YukinoXNU: usb mac skipped: pw_sts2 unreadable\n");
        record_summary(control, 0, 0);
        return;
    }
    /* SSUSB_U2_MAC_SYS_RST_B_STS: the U2 MAC is out of reset (bit 0). */
    if (!(status & 1U)) {
        lk_puts("YukinoXNU: usb mac skipped: u2 mac still in reset\n");
        record_summary(control, status, 0);
        return;
    }
    lk_puts("YukinoXNU: usb mac\n");
    show2("cap_ep0ffsz", DEV(0x0c04), "cap_epinfo", DEV(0x0c10));
    show2("misc_ctrl", DEV(0x0c84), "device_conf", EPCTL(0x00));
    show2("power_mgmt", USB2(0x04), "usb3_config", USB3MAC(0x1c));
    lk_u32 id = 0;
    if (!lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC(0xa0), &id))
        record_summary(control, status, id);
}

/* The console ring is the only place a boot log lives, and booting Android
 * replaces the pstore console. Keep the three values the next decision depends
 * on in a sticky slot so they can be read back after the phone has booted
 * anything at all. */
static void record_summary(lk_u32 control, lk_u32 status, lk_u32 id)
{
    char text[80];
    lk_u32 at = 0;
    const char *head = "usb pw_ctrl2=0x";
    const lk_u32 values[3] = {control, status, id};
    const char *labels[2] = {" pw_sts2=0x", " hw_id=0x"};
    for (lk_u32 i = 0; head[i]; ++i) text[at++] = head[i];
    for (lk_u32 v = 0; v < 3; ++v) {
        for (lk_u32 i = 0; i < 8; ++i) {
            lk_u32 digit = (values[v] >> (28 - 4 * i)) & 15;
            text[at++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
        }
        if (v < 2) {
            const char *label = labels[v];
            for (lk_u32 i = 0; label[i]; ++i) text[at++] = label[i];
        }
    }
    text[at] = 0;
    lk_platform_note_long(26, text);
}
