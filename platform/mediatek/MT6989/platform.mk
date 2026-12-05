# MT6989 platform, M1 stage: only the loader's platform interface.
# Storage, display handoff and XNU glue are added once their addresses are
# taken from the pinned MT6989 kernel sources.
PLATFORM_INCLUDES := platform/mediatek/MT6989/include
PLATFORM_SOURCES += platform/mediatek/MT6989/boot/early.c \
                    platform/mediatek/MT6989/power/watchdog.c \
                    platform/mediatek/MT6989/storage/ufs_resources.c \
                    platform/mediatek/MT6989/input/keys.c \
                    platform/mediatek/MT6985/bus/pmif.c \
                    platform/mediatek/MT6985/storage/ufs.c
PLATFORM_VIRTUAL_TIMER_IRQ := 27
