#!/usr/bin/env bash
# Run from the loader checkout. Use host C only. No device access or kernel execution.
set -euo pipefail
test "$#" = 2 || { echo "usage: $0 container.bin host.adt" >&2; exit 2; }
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -DLK_XNU_BOOTSTRAP -DLK_UNIXNU_D83 -DLK_XNU_CPU7 \
    -Iapplication/include -Iplatform/common/include \
    -Iplatform/mediatek/MT6989/include -Iplatform/mediatek/MT6985/include \
    build/tests/unixnu_handoff.c application/xnu/{adt,boot_args,macho,payload,platform,prepare,trace}.c \
    application/memory/ranges.c application/fdt/{fdt,resources}.c application/simplefb/layout.c \
    devices/realme/RE6022L1/memory/memory_map.c platform/mediatek/MT6985/entropy/entropy.c \
    platform/mediatek/MT6989/{xnu/xnu,display/display_resources,storage/ufs_resources}.c \
    -o "$tmp/handoff"
"$tmp/handoff" inputs/realme-RE6022L1/live.dtb "$1" "$2"
