# QR encoder used by the in-loader log export: the on-screen frame the host
# scans instead of needing a serial port. Project Nayuki's MIT-licensed
# qrcodegen, unmodified, with its own static buffers (no heap).
MODULE_SOURCES += application/qr/qrcodegen.c application/qr/qr_shim.c
PLATFORM_INCLUDES += application/qr
