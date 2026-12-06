#!/usr/bin/env python3
"""Extract the kernel slot of an Android boot image for embedding in the loader.

The chainload path needs the stock kernel image, not the whole 64 MiB boot
partition: only the bytes the header declares as the kernel slot are copied,
and the compression wrapper is left exactly as the vendor bootloader shipped
it (LZ4 legacy on the v4 GKI path). The loader decodes it at boot, so the
output is small enough to ride inside the LK image and no storage read is
needed to start Android.

Prints a one-line JSON report so the build log records what was extracted.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

PAGE = 4096


def read_header(data):
    if len(data) < PAGE or data[:8] != b"ANDROID!":
        raise ValueError("input is not an Android boot image")
    kernel_size = struct.unpack_from("<I", data, 8)[0]
    ramdisk_size = struct.unpack_from("<I", data, 12)[0]
    header_version = struct.unpack_from("<I", data, 40)[0]
    if not kernel_size:
        raise ValueError("boot image declares no kernel")
    if header_version not in (0, 1, 2):
        # v3/v4 fix the page size at 4096 regardless of the legacy field.
        pass
    return kernel_size, ramdisk_size, header_version


def compression(data):
    if data[:4] == b"\x02\x21\x4c\x18":
        return "lz4-legacy"
    if data[:3] == b"\x1f\x8b\x08":
        return "gzip"
    if len(data) >= 60 and data[56:60] == b"ARM\x64":
        return "raw"
    return "unknown"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True,
                        help="captured stock boot partition image")
    parser.add_argument("--output", type=Path, required=True,
                        help="kernel slot to embed in the loader")
    args = parser.parse_args()
    try:
        data = args.image.read_bytes()
        kernel_size, ramdisk_size, header_version = read_header(data)
        if kernel_size > len(data) - PAGE:
            raise ValueError("kernel slot extends beyond the input image")
        kernel = data[PAGE:PAGE + kernel_size]
        if args.output.resolve() == args.image.resolve():
            raise ValueError("output must not overwrite the input")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(kernel)
        print(json.dumps({
            "output": str(args.output),
            "bytes": len(kernel),
            "kernel_size_field": kernel_size,
            "ramdisk_size_field": ramdisk_size,
            "header_version": header_version,
            "compression": compression(kernel),
            "sha256": hashlib.sha256(kernel).hexdigest(),
        }))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
