# LK-side payload decompression: a shared gzip inflate, the LZ4 legacy frame
# decoder for Android boot kernel slots, the LZMA1 alone decoder used by the
# compressed Android payload, and the cached decode window (identity-mapped,
# D-cache on) that makes multi-megabyte streams viable.
MODULE_SOURCES += application/compress/gzip.c \
    application/compress/lz4.c \
    application/compress/lzma.c \
    application/compress/window.c
