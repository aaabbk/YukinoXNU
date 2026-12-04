# Model display: reuses the bootloader-programmed 1264x2780 scanout.
DEVICE_SOURCES += devices/realme/RE6022L1/display/framebuffer.c

# MT6989 keeps the MT6985 OVL/DSI/mutex programming model. Reuse the corot
# frame-submission implementation, whose register invariants match the RMX5060
# handoff, and supply only this SoC's FDT resource map.
ifeq ($(DIAGNOSTIC),ramoops-display)
PLATFORM_FLAGS += -DLK_DISPLAY_MT6989 -DLK_DISPLAY_SWEEP
PLATFORM_INCLUDES += platform/mediatek/MT6985/include
PLATFORM_SOURCES += platform/mediatek/MT6985/display/display.c \
                    platform/mediatek/MT6989/display/display_resources.c
endif
