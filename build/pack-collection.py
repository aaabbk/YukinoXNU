#!/usr/bin/env python3
"""Wrap the prelinked XNU container for the carved root partition.

The prelinked kernel collection is far larger than the space a boot image may
claim: the image front has to end before the stock vbmeta blob. The root image
(work/ios-image/build-userdata.py) therefore writes the collection into a
134.22 MB window at the first megabyte of `xnu`, and LK reads it back over UFS.

Layout written here (little endian), same header in both forms:

    "YKKU" u32 version u64 stored_bytes   followed by the raw container
    "YKKC" u32 version u64 stored_bytes   followed by the gzip stream

Raw is the default for the root partition: the window holds 80.09 MB without
compression, so pressing it through gzip only adds a decode step (and a way to
fail) on the one path that has to work first. The compressed form stays for
images that still carry the collection in a boot-partition trailer.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

MAGIC_RAW = b"YKKU"
MAGIC_GZIP = b"YKKC"
VERSION = 1
HEADER = struct.Struct("<4sIQ")
CONTAINER_MAGIC = b"YUKXNU01"


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--payload", type=Path, required=True,
                        help="YUKXNU01 container from pack-xnu.py")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    parser.add_argument("--compress", choices=("none", "gzip"), default="none",
                        help="none = store the container as-is (root partition); "
                             "gzip = YKKC trailer form")
    args = parser.parse_args()
    try:
        stream = args.payload.read_bytes()
        if args.compress == "gzip":
            if not stream.startswith(b"\x1f\x8b\x08"):
                raise ValueError("payload must be a gzip stream "
                                 "(pack-xnu.py --compress gzip)")
            inflated = struct.unpack_from("<I", stream, len(stream) - 4)[0]
            if not inflated:
                raise ValueError("gzip trailer states an empty payload")
            magic = MAGIC_GZIP
        else:
            if not stream.startswith(CONTAINER_MAGIC):
                raise ValueError(f"payload must start with {CONTAINER_MAGIC.decode()}")
            inflated = len(stream)
            magic = MAGIC_RAW
        trailer = HEADER.pack(magic, VERSION, len(stream)) + stream
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(trailer)
        report = {"format": magic.decode(), "version": VERSION,
                  "stored_bytes": len(stream), "payload_bytes": inflated,
                  "trailer_bytes": len(trailer),
                  "payload_sha256": hashlib.sha256(stream).hexdigest(),
                  "trailer_sha256": hashlib.sha256(trailer).hexdigest()}
        if args.report:
            args.report.write_text(json.dumps(report, indent=2) + "\n")
        print(f"XNU collection {magic.decode()}: {args.output} "
              f"({len(trailer)} bytes stored, {inflated} bytes payload)")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()