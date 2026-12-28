# MT6989 USB device bring-up notes

Working notes for a loader-side adb port. Every statement below points at
the vendor source line it came from; nothing here is inferred from a
register name.

Sources (`/root/XNU/本机源码/解压/usb/`, extracted from
`realme_neo7-AndroidB-vendor-source-master.zip`):

| file | what it answers |
|---|---|
| `mtu3_hw_regs.h` | register offsets and bit definitions |
| `mtu3_core.c` | power-on, CSR init, endpoint config |
| `mtu3_plat.c` | clocks, IPPC probe, `ssusb_check_clocks()` |
| `mtu3_qmu.c` | descriptor rings for data endpoints |
| `mtu3_gadget.c`, `mtu3_gadget_ep0.c` | gadget and control endpoint |
| `phy-mtk-tphy.c` | U2/U3 PHY |

DT node (`inputs/realme-RE6022L1/live.dtb`, decompiled): `usb0@11201000`,
`reg = <0 0x11201000 0 0x2e00  0 0x11203e00 0 0x100>`,
`reg-names = "mac", "ippc"`, `dr_mode = "otg"`,
`maximum-speed = "high-speed"`.

## 1. Address map

MAC register blocks are offsets from `mac_base = 0x11201000`
(`mtu3_hw_regs.h:14-18`):

| block | offset | VA |
|---|---|---|
| `SSUSB_DEV_BASE` | 0x0000 | 0x11201000 |
| `SSUSB_EPCTL_CSR_BASE` | 0x0800 | 0x11201800 |
| `SSUSB_USB3_MAC_CSR_BASE` | 0x1400 | 0x11202400 |
| `SSUSB_USB2_CSR_BASE` | 0x2400 | 0x11203400 |

IPPC registers are offsets from `ippc_base = 0x11203e00`
(`mtu3_hw_regs.h:21`).

## 2. Power on (IPPC)

`mtu3_device_enable()` at `mtu3_core.c:209`:

```c
mtu3_clrbits(ibase, U3D_SSUSB_IP_PW_CTRL2, SSUSB_IP_DEV_PDN);        /* 0x08 bit0 */
mtu3_clrbits(ibase, SSUSB_U2_CTRL(0),
    (SSUSB_U2_PORT_DIS | SSUSB_U2_PORT_PDN | SSUSB_U2_PORT_HOST_SEL));
return ssusb_check_clocks(mtu->ssusb, check_clk);
```

Bit values (`mtu3_hw_regs.h`):

| name | offset | bit |
|---|---|---|
| `SSUSB_IP_DEV_PDN` | IPPC + 0x08 | 0 (`:521`) |
| `SSUSB_U2_PORT_DIS` | IPPC + 0x50 | 0 (`:585`) |
| `SSUSB_U2_PORT_PDN` | IPPC + 0x50 | 1 (`:584`) |
| `SSUSB_U2_PORT_HOST` | IPPC + 0x50 | 2 (`mtu3_hw_regs.h:583`) |
| `SSUSB_U2_PORT_VBUSVALID` | IPPC + 0x50 | 9 (`:581`) |
| `SSUSB_U2_PORT_HOST_SEL` | = VBUSVALID | HOST (`:586`) |

`check_clk` is 0 because `u3_capable` is false on a high-speed-only node
(`mtu3_core.c:216-217` only sets it for U3).

## 3. Wait for the clocks

`ssusb_check_clocks()` at `mtu3_plat.c:395`:

```c
check_val = ex_clks | SSUSB_SYS125_RST_B_STS | SSUSB_SYSPLL_STABLE |
            SSUSB_REF_RST_B_STS;
readl_poll_timeout(ibase + U3D_SSUSB_IP_PW_STS1, value,
        (check_val == (value & check_val)), 100, 20000);
readl_poll_timeout(ibase + U3D_SSUSB_IP_PW_STS2, value,
        (value & SSUSB_U2_MAC_SYS_RST_B_STS), 100, 10000);
```

Poll registers (`mtu3_hw_regs.h:493-500`):

| register | offset | required bit |
|---|---|---|
| `U3D_SSUSB_IP_PW_STS1` | IPPC + 0x10 (`:488`) | `SSUSB_SYSPLL_STABLE` bit0 (`:532`), `SSUSB_REF_RST_B_STS` bit8 (`:531`), `SSUSB_SYS125_RST_B_STS` bit10 (`:530`) |
| `U3D_SSUSB_IP_PW_STS2` | IPPC + 0x14 | `SSUSB_U2_MAC_SYS_RST_B_STS` bit0 (`:535`) |

The bootloader prints `[USB] SSUSB_SYS125_RST_B_STS NG` when this poll
fails, which is the same check and confirms the same IP.

## 4. MAC CSR init (high-speed only)

`mtu3_csr_init()` at `mtu3_core.c:389`, U2 part only:

```c
mtu3_clrbits(mbase, U3D_LINK_RESET_INFO, WTCHRP_MSK);      /* USB2 CSR + 0x24, GENMASK(19,16) */
mtu3_setbits(mbase, U3D_POWER_MANAGEMENT, LPM_HRWE);
mtu3_writel(mbase, U3D_USB2_EPCTL_LPM, L1_EXIT_EP0_CHK);
mtu3_writel(mbase, U3D_USB2_EPCTL_LPM_FC_CHK, 0);
```

`U3D_POWER_MANAGEMENT` is `SSUSB_USB2_CSR_BASE + 0x0004`
(`mtu3_hw_regs.h:415`), so 0x11203404. `LPM_HRWE` is bit 10
(`:433`), `U3D_USB2_EPCTL_LPM` is EPCTL + 0x28 (`:272`) with
`L1_EXIT_EP0_CHK` bit 0 (`:294`).

## 5. Soft connect

`mtu3_hs_softconn_set()` at `mtu3_core.c:196`:

```c
mtu3_setbits(mbase, U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);
```

`SOFT_CONN` is bit 6, `SUSPENDM_ENABLE` is bit 0 (`mtu3_hw_regs.h:436-439`).

`mtu3_dev_on_off()` at `mtu3_core.c:473` is the caller: for a
high-speed-only device it disables USB3 and then sets the HS pullup.

## 6. Not yet extracted

These are required before step 3 of the plan (host sees an enumeration)
and are the next reading task:

| item | where to look |
|---|---|
| clock gates for `sys_ck` / `host_ck` / `frmcnt_ck` | `mtu3_plat.c` clock setup; DT phandles `0x1a 0x25`, `0x1a 0x26`, `0x4b 0x15` |
| `vusb33-supply` regulator enable | `mtu3_plat.c`, PHY driver |
| U2 PHY init (register sequence, eye diagram, slew) | `phy-mtk-tphy.c` `mtk_phy_init()` at `:1982` |
| EP0 handling | `mtu3_gadget_ep0.c` |
| QMU rings and descriptor format | `mtu3_qmu.c`, `mtu3.h` |
| endpoint CSR fields | `mtu3_hw_regs.h` `MU3D_EP_TXCR0` / `RXCR0` |

## 7. Bootloader cross-check

`capture/boot/lk_a.img` (the stock `lk_a` partition, 16 MiB) contains the
same MTK USB driver as the kernel tree: it prints
`[USB] SSUSB_SYS125_RST_B_STS NG`, `[USB][QMU] Tx EP%d checksum error!`,
`[USB] U2 pullup D%s`, and `[USB] udc cannot start before init`.

The image was imported into Ghidra as a raw AArch64 binary at
0x40000000 (`/root/XNU/ghidra_proj/RMX5060`, program `lk_a.img`).
Direct string cross-references do not resolve: neither `adrp+add` pairs
nor plain pointer words in the image point at those strings, which means
the bootloader addresses its rodata through a shared base register
(PIC-style) rather than per-string relocation. Recovering that base by
hand is not worth the time right now, so the kernel source stays the
authoritative spec and the device itself is the oracle:

* read IPPC `PW_STS1` / `PW_STS2` before touching anything,
* then repeat the section 2 + 3 sequence and read them again.

That experiment needs one CI build and one boot, and it either produces
non-`0xffffffff` values or tells us the block is not clocked at all.
