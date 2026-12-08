#!/usr/bin/env python3
"""Decode the loader's persistent boot log window.

The window is 4096 bytes of header followed by 32 slots of 8192 bytes. Every
field is little endian; the header and each slot carry an FNV-1a checksum so a
torn write is refused instead of printed.

The window must live on a partition created for it (a dedicated "yukinolog"
entry, or the tail of userdata once that has been carved deliberately). It must
never be an existing vendor or system partition: those belong to the firmware,
and a single stray write there can leave the device unbootable.

  adb shell su -c "dd if=/dev/block/by-name/<log-partition> bs=4096 count=65" > w.bin
  python3 build/read-bootlog.py w.bin            # newest record
  python3 build/read-bootlog.py w.bin --all      # every intact record
"""

import argparse
import struct
import sys

HEADER = 4096
SLOT = 8192
SLOTS = 32
TEXT = SLOT - 32
MAGIC = b"YUKLOG01"
SLOT_MAGIC = 0x544C5359


def fnv1a(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def parse_header(window):
    if len(window) < HEADER:
        raise SystemExit("window shorter than one header block")
    magic = window[0:8]
    version, header_bytes, slot_bytes, slot_count, next_slot, state, sequence, check = \
        struct.unpack_from("<8I", window, 8)
    if magic != MAGIC:
        raise SystemExit("bad magic %r" % magic)
    if fnv1a(window[:36]) != check:
        raise SystemExit("header checksum mismatch")
    if header_bytes != HEADER or slot_bytes != SLOT or slot_count != SLOTS:
        raise SystemExit("unexpected geometry %d/%d/%d" % (header_bytes, slot_bytes, slot_count))
    build = window[40:104].split(b"\0")[0].decode("ascii", "replace")
    return {"version": version, "next_slot": next_slot, "state": state,
            "sequence": sequence, "build": build}


def parse_slot(window, index):
    offset = HEADER + index * SLOT
    if len(window) < offset + SLOT:
        return None
    magic, tag, length, sequence, check, state = struct.unpack_from("<6I", window, offset)
    if magic != SLOT_MAGIC or state != 2 or length > TEXT:
        return None
    text = window[offset + 32:offset + 32 + length]
    if (fnv1a(text) ^ sequence) != check:
        return None
    return {"index": index, "tag": tag, "sequence": sequence, "text": text}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("window")
    parser.add_argument("--all", action="store_true")
    args = parser.parse_args()
    window = open(args.window, "rb").read()
    header = parse_header(window)
    print("header: version=%d sequence=%d next_slot=%d build=%s"
          % (header["version"], header["sequence"], header["next_slot"], header["build"]))
    records = []
    for index in range(SLOTS):
        slot = parse_slot(window, index)
        if slot:
            records.append(slot)
    if not records:
        print("no intact record")
        return 1
    records.sort(key=lambda r: r["sequence"])
    chosen = records if args.all else records[-1:]
    for slot in chosen:
        print("--- slot %d tag=%d sequence=%d" % (slot["index"], slot["tag"], slot["sequence"]))
        sys.stdout.write(slot["text"].decode("utf-8", "replace"))
        if not slot["text"].endswith(b"\n"):
            print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
