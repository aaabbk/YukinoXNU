# realme Neo7 (RMX5060 / RE6022L1, MT6989): M1 loader-only bring-up.
# XNU stays off until the UFS/PMIF/display bring-up is ported; this product
# exists to compile and pack a bootable LK with the captured stock inputs.
SOC_VENDOR := mediatek
SOC := MT6989
# The Miuix boot menu is the product's own interface: with the flag unset the
# loader falls back to lk_memu_render(), which only appends the same text the
# console already printed. The menu flag must precede the platform include, the
# same way the diagnostic default does, because the per-domain makefiles test
# it while they are being included.
LK_MEMU_MIUIX ?= 1
PLATFORM_CONFIG := platform/$(SOC_VENDOR)/$(SOC)/platform.mk
include $(PLATFORM_CONFIG)

DIAGNOSTIC ?= ramoops-display
DEVICE_DIAGNOSTICS := ramoops ramoops-display
XNU_NATIVE_SUPPORTED := 0
XNU_CPU_COUNT := 8
XNU_UFS_ROOT_PARTITION := userdata

# Captured from the RMX5060 flash package (same bytes as the live boot_a dump).
BOOT_HEADER ?= inputs/realme-RE6022L1/boot.header
VENDOR_BOOT ?= inputs/realme-RE6022L1/vendor_boot.img
LIVE_FDT ?= inputs/realme-RE6022L1/live.dtb
BOOT_BASE ?= inputs/realme-RE6022L1/boot.base.img
BOOT_PARTITION_SIZE := 67108864
DISPLAY_DPI := 560

include devices/realme/RE6022L1/display/display.mk
include devices/realme/RE6022L1/input/input.mk
include devices/realme/RE6022L1/memory/memory.mk
