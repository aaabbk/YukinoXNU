# realme Neo7 (RMX5060 / RE6022L1, MT6989): loader bring-up plus the XNU port.
# The loader side is proven (menu, input, display handoff, Android chainload).
# The XNU side is being ported from the MT6985 model: the kernel now builds for
# this device, and the boot entry stays gated until the bring-up profile is
# wired, so a normal image never advertises a kernel it cannot start.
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
XNU_NATIVE_SUPPORTED := 1
# One CPU until the MT6989 PSCI affinity map is verified (lk_platform_smp_config
# refuses, so the profile declares a single-CPU handoff). Raising this without
# the map would promise secondaries that cannot be started.
XNU_CPU_COUNT := 1
XNU_UFS_ROOT_PARTITION := userdata

# Captured from the RMX5060 flash package (same bytes as the live boot_a dump).
BOOT_HEADER ?= inputs/realme-RE6022L1/boot.header
VENDOR_BOOT ?= inputs/realme-RE6022L1/vendor_boot.img
LIVE_FDT ?= inputs/realme-RE6022L1/live.dtb
BOOT_BASE ?= inputs/realme-RE6022L1/boot.base.img
BOOT_PARTITION_SIZE := 67108864
# The stock boot partition declares ramdisk_size = 0; the generic ramdisk lives
# in init_boot. A tiny gzip cpio here would sit in front of the 63 MiB initrd
# and tell the kernel's initramfs unpacker the wrong compression format.
BOOT_NO_RAMDISK := 1
# Flash the whole partition so a shorter image never leaves a stale tail.
BOOT_PAD := 1
DISPLAY_DPI := 560

# The stock kernel slot is extracted from the captured boot partition and
# linked into the loader, so the Android entry never depends on a storage read
# at boot time. The probe below stays as evidence that the UFS chain and the
# GPT still agree with what was captured.
ANDROID_KERNEL_PAYLOAD := out/RE6022L1-android-kernel.lz4
CONTROLLER_MODULES += ufs
DEVICE_SOURCES += devices/realme/RE6022L1/android/android_probe.c
DEVICE_SOURCES += devices/realme/RE6022L1/android/android_boot.c
DEVICE_SOURCES += devices/realme/RE6022L1/power/power.c

include devices/realme/RE6022L1/display/display.mk
include devices/realme/RE6022L1/input/input.mk
include devices/realme/RE6022L1/memory/memory.mk
include devices/realme/RE6022L1/xnu/xnu.mk
