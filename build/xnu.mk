# Shared opt-in iOS/UFS bring-up policy. Devices can replace or append flags.
XNU_BOOT_ARGS ?= -v serial=3 debug=0x8 keepsyms=1 -noprogress yukino-irq-test=1 \
    rd=yukino0 yukino-test-init=1 yukino-no-rtc=1 yukino-unsealed-root=1 \
    yukino-ios-userland=1 ignition_level=1 yukino-root-rw=1 yukino-aks-test=1 \
    launchd_unsecure_cache=1 yukino-watchdog-test=1 yukino-gui=1 yukino-sandbox-test=1 yukino-panic-halt=1


# Shared native XNU source set. Hardware adapters are supplied by device/SoC.
# Nothing here may name a SoC: the per-SoC glue (including its headers) belongs
# to platform/<vendor>/<soc>/xnu/xnu.mk, which appends to XNU_PLATFORM_SOURCES.
XNU_COMMON_SOURCES := \
    application/block/io.c \
    application/block/gpt.c \
    application/block/cache.c \
    application/block/queue.c \
    application/include/lk/block_queue.h \
    application/include/lk/block_cache.h \
    application/ext4/read.c \
    application/include/lk/ext4.h \
    platform/qemu/virt/virtio/block.c \
    application/xnu/kernel_storage.c \
    application/xnu/yukino_io_media.cpp \
    application/include/IOKit/storage/IOBlockStorageDevice.h \
    application/include/IOKit/storage/IOMedia.h \
    application/include/IOKit/storage/IOStorage.h \
    application/include/IOKit/storage/IOStorageDeviceCharacteristics.h \
    application/include/IOKit/storage/IOStorageProtocolCharacteristics.h \
    application/include/IOKit/storage/IOStorageControllerCharacteristics.h \
    application/xnu/bootlog.c \
    application/xnu/yukino_fips.c \
    application/xnu/yukino_source_compat.c \
    application/include/lk/block.h \
    application/include/lk/virtio_block.h \
    platform/common/ufs/host.c \
    platform/common/ufs/scsi.c \
    platform/common/ufs/uic.c \
    application/include/lk/ufs.h \
    application/include/lk/ufshci.h \
    application/include/lk/xnu_storage.h \
    application/include/lk/endian.h \
    application/entropy/arm64.c \
    application/entropy/random.c \
    application/entropy/seed.c \
    application/entropy/secure_provider.c \
    application/arch/arm64/smccc.S \
    application/include/lk/arm64_el2.h \
    application/xnu/kernel_console.c \
    application/include/lk/xnu_console.h \
    application/xnu/kernel_sample.c \
    application/xnu/kernel_task_sample.c \
    application/include/lk/wifi_runtime.h \
    application/include/lk/wifi_ios.h \
    application/include/lk/wifi_scan.h \
    application/include/lk/wifi_station.h \
    application/include/lk/wifi_registry.h \
    application/include/lk/wifi_nvram.h \
    application/include/lk/wifi_dma.h \
    application/include/lk/wifi.h \
    application/include/lk/pcie.h \
    application/include/lk/xnu_wifi.h \
    application/include/lk/power.h \
    application/include/lk/xnu_power.h \
    application/include/lk/xnu_buttons.h \
    application/include/lk/buttons.h \
    platform/common/include/goodix.h \
    application/include/lk/xnu_touch.h \
    application/xnu/kernel_platform.cpp \
    application/xnu/kernel_cpu.cpp \
    application/xnu/kernel_keystore.cpp \
    application/xnu/kernel_surface.cpp \
    application/xnu/kernel_framebuffer.cpp \
    application/include/lk/xnu_surface.h \
    application/include/lk/xnu_frame_refs.h \
    application/include/lk/fb_blit.h \
    application/include/lk/xnu_surface_use.h \
    application/include/lk/xnu_swap.h \
    application/include/lk/xnu_user_memory.h \
    application/include/lk/xnu_keybag_state.h \
    application/simplefb/blit.c \
    application/xnu/kernel_trace.c \
    application/xnu/kernel_trace_vectors.S \
    application/include/lk/xnu_trace.h \
    application/include/lk/xnu_trace_asm.h \
    application/include/lk/secure_rng.h \
    application/include/lk/smccc.h \
    application/simplefb/layout.c \
    application/include/lk/font.h \
    application/include/lk/simplefb.h \
    application/include/lk/fdt.h \
    application/include/lk/memory.h \
    application/xnu/kernel_random.c \
    application/include/lk/xnu_random.h \
    platform/common/gic/affinity.c \
    platform/common/gic/group1.c \
    application/xnu/kernel_irq.c \
    application/include/lk/xnu_irq.h \
    application/include/lk/gic.h \
    application/include/lk/memory_map.h \
    application/include/lk/entropy.h \
    application/include/lk/types.h

XNU_SOURCE_MAP += \
    application/xnu/kernel_platform.cpp=iokit/Kernel/arm/YukinoPlatformExpert.cpp \
    application/xnu/kernel_cpu.cpp=iokit/Kernel/arm/YukinoCPU.cpp \
    application/xnu/kernel_irq.c=osfmk/arm64/yukino_irq.c \
    application/xnu/kernel_trace.c=osfmk/arm64/yukino_trace.c \
    application/xnu/kernel_trace_vectors.S=osfmk/arm64/yukino_trace_vectors.s \
    application/xnu/kernel_console.c=osfmk/arm64/yukino_console.c \
    application/xnu/kernel_storage.c=bsd/dev/yukino_storage.c \
    application/xnu/yukino_io_media.cpp=libkern/yukino/yukino_io_media.cpp \
    application/xnu/bootlog.c=bsd/dev/yukino_bootlog.c \
    application/xnu/kernel_sample.c=bsd/dev/yukino_sample.c \
    application/xnu/kernel_task_sample.c=osfmk/kern/yukino_task_sample.c

# HID service sources append after the common set is fixed above.
include application/hid/hid.mk
