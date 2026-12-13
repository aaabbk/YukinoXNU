#!/usr/bin/env python3
"""Append the prelink collection to the loader image.

The stock bootloader loads the whole kernel slot (our raw Image) to kernel_addr
at its own speed; nothing else in the boot path reads storage. Appending the
collection - LZMA1 "alone", the codec the loader already carries for the
Android Image - lets the loader inflate it from RAM instead of reading 80 MB
over UFS at 0.6 MB/s.

Trailer layout (must match application/xnu/embedded.c):

    +0  "YKCOL001" (8)
    +8  u32 format (1 = LZMA1 alone)
    +12 u32 reserved
    +16 u64 compressed bytes
    +24 u64 raw bytes
    +32 stream

The ARM64 Image header's image_size is updated to cover the trailer, so the
loader's own bound and pack-boot-v4's check both describe what is really there.
"""
import argparse
import lzma
import struct
import sys
from pathlib import Path

MAGIC = b"YKCOL001"
HEADER = 32
FORMAT_LZMA = 1


def load_or_compress(collection: Path, cache: Path | None) -> bytes:
    if cache and cache.is_file():
        data = cache.read_bytes()
        print(f"reuse {cache} ({len(data)} B)", file=sys.stderr)
        return data
    raw = collection.read_bytes()
    data = lzma.compress(raw, format=lzma.FORMAT_ALONE,
                         preset=9 | lzma.PRESET_EXTREME)
    if cache:
        cache.parent.mkdir(parents=True, exist_ok=True)
        cache.write_bytes(data)
    print(f"compressed {len(raw)} -> {len(data)} B ({len(raw)/len(data):.2f}x)",
          file=sys.stderr)
    return data


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lk", type=Path, required=True, help="raw lk.bin from the loader build")
    parser.add_argument("--collection", type=Path, required=True,
                        help="YUKXNU01 prelink container read from the xnu partition")
    parser.add_argument("--cache", type=Path, help="reuse this compressed copy when present")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()

    lk = args.lk.read_bytes()
    if len(lk) < 68 or lk[56:60] != b"ARM\x64":
        raise SystemExit("lk.bin is not a raw arm64 Image")
    declared = struct.unpack_from("<Q", lk, 16)[0]
    if declared != len(lk):
        raise SystemExit(f"Image header image_size {declared} != file {len(lk)}")

    stream = load_or_compress(args.collection, args.cache)
    raw_size = args.collection.stat().st_size
    trailer = bytearray()
    trailer += MAGIC
    trailer += struct.pack("<II", FORMAT_LZMA, 0)
    trailer += struct.pack("<QQ", len(stream), raw_size)
    trailer += stream

    image = bytearray(lk) + trailer
    struct.pack_into("<Q", image, 16, len(image))  # image_size covers the trailer
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    print(f"lk {len(lk)} + trailer {len(trailer)} = {len(image)} B -> {args.output}",
          file=sys.stderr)
    if args.report:
        import json
        args.report.write_text(json.dumps({
            "lk_bytes": len(lk), "trailer_bytes": len(trailer),
            "image_bytes": len(image), "collection_raw": raw_size,
            "collection_lzma": len(stream),
        }, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
