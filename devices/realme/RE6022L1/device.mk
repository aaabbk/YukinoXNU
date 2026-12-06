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
# First entry only: enough to bring the kernel, console, timer and GIC up and
# to halt on a panic. The corot userland flags (ios-userland, root-rw, launchd,
# sandbox) return once this board has a provisioned HFS root to exercise.
XNU_BOOT_ARGS := -v serial=3 debug=0x8 keepsyms=1 -noprogress \
    yukino-irq-test=1 yukino-no-rtc=1 yukino-panic-halt=1
# No root partition yet: userdata still holds Android's F2FS data. The ADT is
# published read-only and the kernel must not mount (or repair) that volume
# until ios.sh has provisioned an HFS root there.
XNU_UFS_ROOT_PARTITION :=
# The bootstrap image is the ramoops-display build: that diagnostic is the one
# that carries the display pipeline, which the XNU console adopts.
# LK_XNU_BOOTSTRAP stays off by default: the normal image is the Android
# one, and CI enables the bring-up profile explicitly with --xnu-bootstrap.
XNU_BOOTSTRAP_DIAGNOSTIC := ramoops-display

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
#
# LZMA instead of the vendor LZ4 frame: the Image decodes to 34.1 MiB, and the
# vendor frame (16.5 MiB) plus the XNU payload (11.1 MiB) plus the loader no
# longer fit one image. Re-encoding the *decoded* Image gives 9.9 MiB, so both
# entries ride in one kernel slot of ~14.8 MiB, below the 17.0 MiB slot this
# bootloader already loads today. The cost is the cached decode window, which
# is where the range coder runs fast.
ANDROID_KERNEL_FORMAT := lzma
ANDROID_KERNEL_PAYLOAD := out/RE6022L1-android-kernel.lzma
# XNU's Mach-O (11.1 MiB) shrinks to 4.3 MiB gzip; the loader inflates it in
# the same decode window before lk_xnu_prepare sees it.
XNU_PAYLOAD_COMPRESS := gzip
CONTROLLER_MODULES += ufs
DEVICE_SOURCES += devices/realme/RE6022L1/android/android_probe.c
DEVICE_SOURCES += devices/realme/RE6022L1/android/android_boot.c
DEVICE_SOURCES += devices/realme/RE6022L1/power/power.c

include devices/realme/RE6022L1/display/display.mk
include devices/realme/RE6022L1/input/input.mk
include devices/realme/RE6022L1/memory/memory.mk
include devices/realme/RE6022L1/xnu/xnu.mk
