#pragma once

#include <lk/types.h>

/* Read-only inventory of the MT6989 SSUSB block.
 *
 * Nothing here writes: every access goes through lk_probe_read32, so an
 * unclocked or DEVAPC-protected block reports a fault instead of aborting
 * the boot, and the IP state is left exactly as the bootloader handed it
 * over. Addresses come from the live device tree (usb0@11201000) and the
 * register map in the vendor driver (mtu3_hw_regs.h).
 */
void lk_platform_usb_probe(void);
/* Power the device controller up the way mtu3_core.c does for a high-speed
 * port: clear SSUSB_IP_DEV_PDN, clear the U2 port disable/power-down/host bits,
 * wait for the U2 MAC reset to release, then assert the HS soft connect.
 * Refuses to write anything while PW_STS1 says the clocks are not stable. */
void lk_platform_usb_bringup(void);
