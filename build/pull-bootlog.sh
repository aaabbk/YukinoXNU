#!/bin/sh
# Pull the loader's sticky notes out of the ramoops console zone.
#
# The loader writes its verdicts into 4 KiB slots at the top of the ramoops
# console window (0x480b0000..0x480d0000), which sits inside the same zone the
# kernel exposes as /sys/fs/pstore/console-ramoops-0. Reading that file needs
# root, so the device side runs through su.
#
# Usage:
#   build/pull-bootlog.sh                 # print the notes
#   OUT=bootlog.txt build/pull-bootlog.sh # save them
#   SERIAL=xxxx build/pull-bootlog.sh     # pick a device
#   STORE=1 build/pull-bootlog.sh         # also append on the device
#
# STORE=1 writes to /data/local/yukino/bootlog.txt on the phone, which survives
# a power cycle; without it the notes are only printed, and the next boot
# overwrites the zone.
set -eu

ADB="adb"
if [ -n "${SERIAL:-}" ]; then ADB="adb -s $SERIAL"; fi
OUT="${OUT:-}"
STORE="${STORE:-0}"
PSTORE="${PSTORE:-/sys/fs/pstore/console-ramoops-0}"
STORE_PATH="/data/local/yukino/bootlog.txt"

# tr strips the NUL padding the zone carries between slots; grep keeps only the
# loader's own lines, whose prefix is fixed.
READ='tr -d "\000" < '"$PSTORE"' | grep -ao "YXNU:[[:print:]]*" || true'

if [ "$STORE" = "1" ]; then
    $ADB shell "su -c 'mkdir -p /data/local/yukino && tr -d \"\\000\" < $PSTORE | grep -ao \"YXNU:[ -~]*\" >> $STORE_PATH || true'"
    echo "appended on device: $STORE_PATH"
fi

NOTES=$($ADB shell "su -c '$READ'")

if [ -z "$NOTES" ]; then
    echo "no loader notes in $PSTORE" >&2
    echo "(the zone is rewritten by the kernel; boot the loader and read again)" >&2
    exit 1
fi

if [ -n "$OUT" ]; then
    printf '%s\n' "$NOTES" > "$OUT"
    echo "saved $OUT"
else
    printf '%s\n' "$NOTES"
fi
