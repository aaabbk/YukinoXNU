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
# Board identity for the boot menu (model name, codename).
PLATFORM_INCLUDES += devices/realme/RE6022L1/include

DIAGNOSTIC ?= ramoops-display
DEVICE_DIAGNOSTICS := ramoops ramoops-display
XNU_NATIVE_SUPPORTED := 1
# The loader brings up the eight MT6989 CPUs through PSCI. The XNU handoff
# intentionally remains single-CPU for now (the ADT emits only the boot CPU
# and the payload passes cpus=1); raising this is a separate XNU/ADT step.
XNU_CPU_COUNT := 1
# First entry only: enough to bring the kernel, console, timer and GIC up and
# to halt on a panic. The corot userland flags (ios-userland, root-rw, launchd,
# sandbox) return once this board has a provisioned HFS root to exercise.
# yukino-storage-probe=1 是 yukino_storage_probe() 的开关（bsd_init 里调用）：
# 不开它内核永远不碰 UFS，也就不会有持久化启动日志。root 仍只读。
# kextlog=0xfff: with the collection loaded, kext loading is the next thing to
# watch (unixnu's boot-arguments reference). Without it the kernel starts kexts
# silently and "apfs did not register" has no evidence behind it.
XNU_BOOT_ARGS := -v serial=3 debug=0x8 keepsyms=1 -noprogress \
    yukino-irq-test=1 yukino-no-rtc=1 yukino-panic-halt=1 \
    yukino-storage-probe=1 yukino-storage-early=1 \
    yukino-unsealed-root=1 kextlog=0xfff
# Bring-up console: the stage dump is redrawn on the real video console once it
# acquires the screen, and every completed line is pushed to the command-mode
# panel, so the log is readable on the glass instead of a black screen. Set
# YUKINO_VC_PUSH_EACH_LINE := 0 to go back to batching 16 lines per push.
# 早期存储探测：arm_init 里先推进到 KMEM 相就探 UFS，让启动日志在
# bsd_init（当前到不了）之前就能落进 xnu 的 Log 窗口。
YUKINO_EARLY_STORAGE ?= 1
ifeq ($(YUKINO_EARLY_STORAGE),1)
XNU_PLATFORM_FLAGS += -DYUKINO_EARLY_STORAGE=1
endif
# mockfs 的源文件已由 0002 补丁改成 standard（option 解析在这套 Linux 构建里
# 没把它选上），这里补上 vfs_conf.c 里 "#if MOCKFS" 需要的宏，两边必须一致。
# mockfs is the bring-up skeleton and it wins mountroot whenever it is built:
# it accepts any device and mounts. The APFS attempt needs vfs_mountroot to reach
# the apfs kext instead, so mockfs is not compiled into this product any more
# (bsd/conf/files marks the three units optional).
YUKINO_VC_PUSH_EACH_LINE ?= 1
ifeq ($(YUKINO_VC_PUSH_EACH_LINE),1)
XNU_PLATFORM_FLAGS += -DYUKINO_VC_PUSH_EACH_LINE=1
endif
# Optional still frame: spin this long after the dump, before the console takes
# over. 0 disables it; the loader raises its watchdog only when this is nonzero.
YUKINO_HOLD_SECONDS ?= 0
ifneq ($(YUKINO_HOLD_SECONDS),0)
XNU_PLATFORM_FLAGS += -DYUKINO_HOLD_SECONDS=$(YUKINO_HOLD_SECONDS)
PLATFORM_FLAGS += -DLK_WDT_ARM_SECONDS=$(shell expr $(YUKINO_HOLD_SECONDS) + 150)
endif
# Root partition: the 84 GiB `xnu` partition carved on 2026-12-11 holds the iOS
# SHNGROOT root image (manifest + OS/SystemOS/App windows, flashed in Android
# boot state). The kernel reads the GPT entry, parses the manifest and exposes
# the OS window as yukino0; it never arms writes unless `yukino-root-rw=1` is
# on the command line, so the ADT stays effectively read-only.
#
# UFS stays untouched by the loader: only the kernel's storage probe ever
# initialises the controller, so the Android entry always inherits the
# preloader's "not enabled" state it expects.
# build-unixnu uses the D83 OS UUID. Do not advertise the legacy writable
# partition to this loader profile, even if a caller supplies a make override.
ifeq ($(UNIXNU_D83),1)
ifneq ($(LK_XNU_BOOTSTRAP),1)
$(error UNIXNU_D83 needs --xnu-bootstrap)
endif
PLATFORM_FLAGS += -DLK_UNIXNU_D83
# Only the iOS selection transfers ownership. Set 0 to build the original
# entry-CPU path; this does not change the number of CPUs advertised to XNU.
XNU_BOOT_CPU ?= 7
ifeq ($(XNU_BOOT_CPU),7)
PLATFORM_FLAGS += -DLK_XNU_CPU7
else ifneq ($(XNU_BOOT_CPU),0)
$(error XNU_BOOT_CPU must be 0 or 7)
endif
override XNU_UFS_ROOT_PARTITION :=
# XNU_COLLECTION also enables the legacy UFS log. Keep trailer discovery
# but make lk_platform_log_arm return before the probe or write enable.
override XNU_LOG_OFFSET := 0
override XNU_LOG_BYTES := 0
else
XNU_UFS_ROOT_PARTITION := xnu
endif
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
# The vendor LZ4 frame, unchanged from the stock slot. XNU is gzip now (4.3 MiB
# instead of 11.1 MiB), so both entries fit again: 16.5 MiB of LZ4 frame plus
# 4.3 MiB of kernel plus ~1.5 MiB of loader is a ~21.3 MiB kernel slot. LZ4
# decodes at copy speed, which keeps the watchdog margin wide, but this is the
# first image above the 16.5 MiB the bootloader has actually been seen loading,
# so the size itself is the experiment. The LZMA variant is the fallback if the
# bootloader refuses it.
ANDROID_KERNEL_FORMAT := lz4
ANDROID_KERNEL_PAYLOAD := out/RE6022L1-android-kernel.lz4
# XNU's Mach-O (11.1 MiB) shrinks to 4.3 MiB gzip; the loader inflates it in
# the same decode window before lk_xnu_prepare sees it.
XNU_PAYLOAD_COMPRESS := gzip
CONTROLLER_MODULES += ufs
DEVICE_SOURCES += devices/realme/RE6022L1/android/android_probe.c
DEVICE_SOURCES += devices/realme/RE6022L1/log/bootlog.c
DEVICE_SOURCES += devices/realme/RE6022L1/android/android_boot.c
DEVICE_SOURCES += devices/realme/RE6022L1/power/power.c

include devices/realme/RE6022L1/display/display.mk
include devices/realme/RE6022L1/input/input.mk
include devices/realme/RE6022L1/memory/memory.mk
include devices/realme/RE6022L1/xnu/xnu.mk
