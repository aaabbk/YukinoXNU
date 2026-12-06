# XNU-side model drivers. The first bring-up has no verified touch or button
# transport, so the adapters answer "not ready" instead of pretending to be
# hardware; see xnu_input.c.
XNU_DEVICE_SOURCES += devices/realme/RE6022L1/xnu/xnu_input.c
