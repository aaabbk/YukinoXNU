#!/usr/bin/env python3
"""Wrap the compressed XNU container as a boot-partition trailer.

The prelinked kernel collection is far larger than the space the boot image may
claim: the image front has to end before the stock vbmeta blob, and a device
boot partition is 64 MiB with ~22 MiB already used by the loader itself. So the
collection rides in the partition's spare tail, where the bootloader never
hashes it, and LK reads it back over UFS at a compiled-in offset.

Layout written here (little endian):

    "YKKC" u32 version u64 compressed_bytes   followed by the gzip stream

The uncompressed size stays in the gzip trailer (ISIZE); LK validates both
before it inflates anything, and refuses a trailer whose header disagrees with
the stream it actually read.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

MAGIC = b"YKKC"
VERSION = 1
HEADER = struct.Struct("<4sIQ")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--payload", type=Path, required=True,
                        help="gzip-compressed YUKXNU01 container (pack-xnu.py --compress gzip)")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    try:
        stream = args.payload.read_bytes()
        if not stream.startswith(b"\x1f\x8b\x08"):
            raise ValueError("payload must be a gzip stream (pack-xnu.py --compress gzip)")
        isize = struct.unpack_from("<I", stream, len(stream) - 4)[0]
        if not isize:
            raise ValueError("gzip trailer states an empty payload")
        trailer = HEADER.pack(MAGIC, VERSION, len(stream)) + stream
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(trailer)
        report = {"format": "YKKC", "version": VERSION,
                  "compressed_bytes": len(stream), "inflated_bytes": isize,
                  "trailer_bytes": len(trailer),
                  "payload_sha256": hashlib.sha256(stream).hexdigest(),
                  "trailer_sha256": hashlib.sha256(trailer).hexdigest()}
        if args.report:
            args.report.write_text(json.dumps(report, indent=2) + "\n")
        print(f"XNU collection trailer: {args.output} ({len(trailer)} bytes, "
              f"{isize} bytes inflated)")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
