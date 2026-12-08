# MT6989 XNU-side platform glue: ADT publication, inherited display console and
# inherited UFS link management. The loader itself (LK) compiles xnu.c only.
PLATFORM_SOURCES += platform/mediatek/MT6989/xnu/xnu.c
XNU_PLATFORM_SOURCES += platform/mediatek/MT6989/xnu/xnu_storage.c \
    platform/mediatek/MT6989/xnu/xnu_console.c \
    platform/mediatek/MT6985/display/display.c \
    platform/mediatek/MT6985/include/platform/display.h \
    platform/mediatek/MT6985/storage/ufs.c
# display.c carries the MT6989 register recipe behind this switch: it selects
# the RMX5060 DSI command submission and the 0x20-stride mutex layout instead
# of corot's. The LK diagnostic build sets it too (device display.mk); the XNU
# build has no PLATFORM_FLAGS, so it travels through XNU_PLATFORM_FLAGS.
XNU_PLATFORM_FLAGS += -DLK_DISPLAY_MT6989

XNU_SOURCE_MAP += platform/mediatek/MT6989/xnu/xnu_storage.c=libkern/yukino/platform_xnu_storage.c \
    platform/mediatek/MT6989/xnu/xnu_console.c=osfmk/arm64/yukino_display.c \
    platform/mediatek/MT6985/storage/ufs.c=libkern/yukino/platform_ufs.c

# CPU_OVRD is an Apple-only system register. HAS_CLUSTER comes from the shared
# arm64 profile and cannot be relied on to be zero here, so state it explicitly:
# the transition block that reads CPU_OVRD must not be assembled in.
XNU_PLATFORM_FLAGS += -DNO_CPU_OVRD=1
