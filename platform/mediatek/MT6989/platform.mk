# MT6989 platform: loader interface plus the XNU-side glue.
#
# MT6989 keeps MT6985's display programming model, so display.h and the frame
# submission implementation are shared; this SoC contributes its own FDT
# resource map in platform/mediatek/MT6989/display/display_resources.c and its
# own XNU publication in platform/mediatek/MT6989/xnu/.
#
# The entropy parser is the generic "arm,sec-rng" SMCCC contract: live.dts
# hwrng is compatible "arm,sec-rng", methods "smc", method-fid [02 6a],
# quality [03 84] - byte-identical to the MT6985 node, so the same source is
# reused rather than duplicated.
PLATFORM_INCLUDES := platform/mediatek/MT6989/include
PLATFORM_INCLUDES += platform/mediatek/MT6985/include
PLATFORM_SOURCES += platform/mediatek/MT6989/boot/early.c \
                    platform/mediatek/MT6989/power/watchdog.c \
                    platform/mediatek/MT6989/usb/usb_probe.c \
                    platform/mediatek/MT6989/storage/ufs_resources.c \
                    platform/mediatek/MT6989/input/keys.c \
                    platform/mediatek/MT6985/bus/pmif.c \
                    platform/mediatek/MT6985/storage/ufs.c
PLATFORM_VIRTUAL_TIMER_IRQ := 27
# Read-only SSUSB inventory on every boot. It writes nothing, so it cannot
# disturb the IP the bootloader left behind, and its eight IPPC registers are
# the only way to tell "not clocked" from "wrong sequence" without a second
# flash.
PLATFORM_FLAGS += -DLK_DIAGNOSTIC_USB

include platform/mediatek/MT6985/entropy/entropy.mk
include platform/mediatek/MT6989/xnu/xnu.mk
