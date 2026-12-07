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

struct entry {
    const char *name;
    lk_u32 address;
};

/* Clock and power state first: if these do not read back as real silicon,
 * every later register is meaningless and the bring-up has to start at the
 * clock gates instead of the controller. */
static const struct entry ippc_registers[] = {
    {"pw_ctrl0", IPPC(0x00)},
    {"pw_ctrl2", IPPC(0x08)},
    {"pw_sts1", IPPC(0x10)},
    {"pw_sts2", IPPC(0x14)},
    {"u3_ctrl", IPPC(0x30)},
    {"u2_ctrl", IPPC(0x50)},
    {"hw_id", IPPC(0xa0)},
    {"hw_sub_id", IPPC(0xa4)},
};

/* Capability and configuration of the controller itself. */
static const struct entry mac_registers[] = {
    {"cap_ep0ffsz", DEV(0x0c04)},
    {"cap_epinfo", DEV(0x0c10)},
    {"misc_ctrl", DEV(0x0c84)},
    {"device_conf", EPCTL(0x00)},
    {"power_mgmt", USB2(0x04)},
    {"usb3_config", USB3MAC(0x1c)},
};

static void read_block(const struct entry *entries, lk_u32 count)
{
    lk_u32 index = 0;
    while (index < count) {
        lk_u32 value = 0;
        const struct entry *entry = &entries[index++];
        lk_puts(entry->name);
        if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)entry->address, &value)) {
            lk_puts("=FAULT");
        } else {
            lk_puts("="); lk_puthex(value);
        }
        /* Two registers per line: the QR log carries 180 characters a frame
         * and a boot should not spend its budget on whitespace. */
        if (index % 2 == 0 || index == count) lk_puts("\n");
        else lk_puts(" ");
    }
}

void lk_platform_usb_probe(void)
{
    lk_puts("YukinoXNU: usb ippc\n");
    read_block(ippc_registers,
               (lk_u32)(sizeof(ippc_registers) / sizeof(ippc_registers[0])));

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
        return;
    }
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)IPPC(0x14), &status)) {
        lk_puts("YukinoXNU: usb mac skipped: pw_sts2 unreadable\n");
        return;
    }
    /* SSUSB_U2_MAC_SYS_RST_B_STS: the U2 MAC is out of reset (bit 0). */
    if (!(status & 1U)) {
        lk_puts("YukinoXNU: usb mac skipped: u2 mac still in reset\n");
        return;
    }
    lk_puts("YukinoXNU: usb mac\n");
    read_block(mac_registers,
               (lk_u32)(sizeof(mac_registers) / sizeof(mac_registers[0])));
}
