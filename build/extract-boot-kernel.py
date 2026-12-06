#!/usr/bin/env python3
"""Extract the kernel slot of an Android boot image for embedding in the loader.

The chainload path needs the stock kernel image, not the whole 64 MiB boot
partition: only the bytes the header declares as the kernel slot are copied,
and no storage read is needed to start Android.

Two output formats:

  lz4   the vendor LZ4 legacy frame, byte-for-byte as the boot partition
        shipped it. Nothing is decoded here, so the build stays dumb and the
        loader keeps its own LZ4 decoder agreement with the vendor.
  lzma  a "YKAL" container (magic, text_offset, declared Image size, stream
        bytes) around an LZMA1 alone stream of the decoded Image. This is the
        only codec that fits the Android Image *and* the XNU payload inside
        one LK image while staying below the kernel-slot size this bootloader
        has already been proven to accept. Decoding the stock LZ4 frame here
        needs no external tool: the block format is implemented below.

Prints a one-line JSON report so the build log records what was extracted.
"""
import argparse
import hashlib
import json
import lzma
import struct
from pathlib import Path

# --- LZ4 legacy frame and block decoder ------------------------------------
#
# Legacy frame: LE32 magic 0x184C2102, then [LE32 block size][block]*. Blocks
# are independent (no cross-block matches), which is what makes a streaming
# implementation this small possible. Block format: token nibbles, optional
# 255-chained lengths, literals, LE16 offset, match copy that may overlap.
LZ4_LEGACY_MAGIC = b"\x02\x21\x4c\x18"
LZ4_BLOCK_MAX = 8 * 1024 * 1024


def _length(data, pos, base):
    length = base
    if base != 15:
        return length, pos
    while True:
        if pos >= len(data):
            raise ValueError("truncated LZ4 length")
        extra = data[pos]
        pos += 1
        length += extra
        if extra != 255:
            return length, pos


def _lz4_block(block, out):
    pos = 0
    while pos < len(block):
        token = block[pos]
        pos += 1
        literals, pos = _length(block, pos, token >> 4)
        if pos + literals > len(block):
            raise ValueError("truncated LZ4 literals")
        out += block[pos:pos + literals]
        pos += literals
        if pos == len(block):
            return
        if pos + 2 > len(block):
            raise ValueError("truncated LZ4 offset")
        offset = block[pos] | block[pos + 1] << 8
        pos += 2
        if not offset or offset > len(out):
            raise ValueError("LZ4 back-reference before the start of output")
        match, pos = _length(block, pos, token & 0x0f)
        match += 4
        start = len(out) - offset
        for i in range(match):
            out.append(out[start + i])


def lz4_legacy_decode(frame):
    if not frame.startswith(LZ4_LEGACY_MAGIC):
        raise ValueError("input is not an LZ4 legacy frame")
    out = bytearray()
    pos = 4
    while pos < len(frame):
        if pos + 4 > len(frame):
            raise ValueError("truncated LZ4 block header")
        size = struct.unpack_from("<I", frame, pos)[0]
        pos += 4
        if not size:
            break
        if size > LZ4_BLOCK_MAX or pos + size > len(frame):
            raise ValueError("LZ4 block size exceeds the frame")
        _lz4_block(frame[pos:pos + size], out)
        pos += size
    return bytes(out)


def wrap_ykal(image, stream):
    """28-byte header the loader's android_boot.c parses (same as corot)."""
    return b"YKAL" + struct.pack("<QQQ", 0, len(image), len(stream)) + stream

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
    parser.add_argument("--format", choices=("lz4", "lzma"), default="lz4",
                        help="lz4 keeps the vendor frame; lzma re-encodes it "
                             "inside a YKAL container for a smaller image")
    args = parser.parse_args()
    try:
        data = args.image.read_bytes()
        kernel_size, ramdisk_size, header_version = read_header(data)
        if kernel_size > len(data) - PAGE:
            raise ValueError("kernel slot extends beyond the input image")
        kernel = data[PAGE:PAGE + kernel_size]
        if args.output.resolve() == args.image.resolve():
            raise ValueError("output must not overwrite the input")
        source_compression = compression(kernel)
        image_bytes = None
        if args.format == "lzma":
            decoded = lz4_legacy_decode(kernel)
            if len(decoded) < 64 or decoded[56:60] != b"ARMd":
                raise ValueError("decoded kernel slot is not an arm64 Image")
            # FORMAT_ALONE is the .lzma container (13-byte header + stream),
            # which is exactly what lk_lzma_alone_decode parses.
            stream = lzma.compress(decoded, format=lzma.FORMAT_ALONE,
                                   preset=9 | lzma.PRESET_EXTREME)
            kernel = wrap_ykal(decoded, stream)
            image_bytes = len(decoded)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(kernel)
        print(json.dumps({
            "output": str(args.output),
            "format": args.format,
            "bytes": len(kernel),
            "image_bytes": image_bytes,
            "source_compression": source_compression,
            "kernel_size_field": kernel_size,
            "ramdisk_size_field": ramdisk_size,
            "header_version": header_version,
            "sha256": hashlib.sha256(kernel).hexdigest(),
        }))
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
