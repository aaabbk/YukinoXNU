#!/usr/bin/env python3
"""Pack raw ARM64 Mach-O, optional RAM disk and arguments for lk, without addresses."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

HEADER = struct.Struct("<8sII10Q")
MAX_TRUSTCACHE = 1024 * 1024


def trustcache_valid(data):
    """The kernel expects a count plus byte offsets, each naming a v2 module."""
    if not data:
        return True
    if len(data) < 8 or len(data) > MAX_TRUSTCACHE:
        return False
    count, = struct.unpack_from("<I", data)
    if not 1 <= count <= 16:
        return False
    header = 4 + count * 4
    if len(data) < header + 24:
        return False
    for index in range(count):
        offset, = struct.unpack_from("<I", data, 4 + index * 4)
        if not header <= offset <= len(data) - 24:
            return False
        if struct.unpack_from("<I", data, offset)[0] != 2:
            return False
    return True


def compress(payload):
    """Squeeze the packed container into a single gzip member.

    zopfli iterates the deflate search far past what gzip -9 does and still
    emits a plain RFC 1952 stream (decode cost is unchanged), so it is the
    "extreme" setting for transport size; gzip -9 is the fallback. LK's
    boot-time inflate is plain deflate, which is exactly why LZMA/xz is not
    an option: an LZMA range coder needs dozens of DRAM-resident probability
    updates per output byte and crawls with the MMU and D-cache off.
    """
    with tempfile.TemporaryDirectory() as tmp:
        raw = Path(tmp) / "payload.bin"
        raw.write_bytes(payload)
        if shutil.which("zopfli"):
            result = subprocess.run(["zopfli", "-c", str(raw)],
                                    capture_output=True, check=True)
            return result.stdout, "zopfli"
        result = subprocess.run(["gzip", "-9c", str(raw)],
                                capture_output=True, check=True)
        return result.stdout, "gzip-9"


def pack(kernel, ramdisk=b"", command_line="-v keepsyms=1", trustcache=b""):
    if not 32 <= len(kernel) <= 512 * 1024 * 1024:
        raise ValueError("bounded raw Mach-O required")
    magic, cpu, subtype, kind = struct.unpack_from("<4I", kernel)
    # CPU_SUBTYPE_ARM64E is 2 plus capability bits in the high byte; the payload
    # is copied verbatim, so both subtypes are accepted here and the loader is
    # the component that decides whether the CPU can run it.
    arm = (magic, cpu) == (0xfeedfacf, 0x0100000c)
    # 12 = MH_FILESET: a kernel collection is copied verbatim like any other
    # Mach-O; the loader accepts it and leaves the collection's chained fixups
    # to XNU, which rebases and signs them with its own PAC keys.
    if not arm or (subtype != 0 and (subtype & 0x00ffffff) != 2) or kind not in (2, 5, 12):
        raise ValueError("plain ARM64/ARM64E Mach-O or MH_FILESET required; "
                         "compressed or encrypted inputs unsupported")
    if len(ramdisk) > 128 * 1024 * 1024:
        raise ValueError("RAM disk exceeds 128 MiB")
    if not trustcache_valid(trustcache):
        raise ValueError("trust cache must be a bounded v2 module bundle")
    command = command_line.encode("ascii")
    if len(command) >= 1024 or any(ch < 32 or ch > 126 for ch in command):
        raise ValueError("command line must be printable ASCII and at most 1023 bytes")
    command += b"\0"
    data = bytearray(HEADER.size)

    def append(blob):
        if not blob:
            return 0
        data.extend(bytes((-len(data)) % 16))
        offset = len(data)
        data.extend(blob)
        return offset

    ko = append(kernel); ro = append(ramdisk); co = append(command)
    to = append(trustcache)
    HEADER.pack_into(data, 0, b"YUKXNU01", 1, HEADER.size, len(data), ko, len(kernel),
                     ro, len(ramdisk), co, len(command), to, len(trustcache), 0)
    return bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--ramdisk", type=Path)
    parser.add_argument("--trustcache", type=Path, help="v2 module bundle for /chosen/memory-map/TrustCache")
    parser.add_argument("--command-line", default="-v keepsyms=1")
    parser.add_argument("--compress", choices=("none", "gzip"), default="none",
                        help="gzip: emit the container as one gzip member; LK inflates it in DRAM")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    try:
        inputs = [args.kernel] + ([args.ramdisk] if args.ramdisk else []) + \
                 ([args.trustcache] if args.trustcache else [])
        outputs = [args.output] + ([args.report] if args.report else [])
        if len({p.resolve() for p in outputs}) != len(outputs) or any(
                p.resolve() == q.resolve() for p in inputs for q in outputs):
            raise ValueError("outputs must be distinct from each other and inputs")
        kernel = args.kernel.read_bytes()
        ramdisk = args.ramdisk.read_bytes() if args.ramdisk else b""
        trustcache = args.trustcache.read_bytes() if args.trustcache else b""
        payload = pack(kernel, ramdisk, args.command_line, trustcache)
        method = "none"
        if args.compress == "gzip":
            payload, method = compress(payload)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(payload)
        if args.report:
            args.report.parent.mkdir(parents=True, exist_ok=True)
            args.report.write_text(json.dumps({"format": "YUKXNU01", "version": 1,
                "compression": method,
                "size": len(payload), "sha256": hashlib.sha256(payload).hexdigest(),
                "container_bytes": len(pack(kernel, ramdisk, args.command_line, trustcache)),
                "kernel_sha256": hashlib.sha256(kernel).hexdigest(),
                "ramdisk_sha256": hashlib.sha256(ramdisk).hexdigest(),
                "trustcache_sha256": hashlib.sha256(trustcache).hexdigest(),
                "trustcache_bytes": len(trustcache),
                "command_line": args.command_line, "runtime_macho_validation_required": True,
                "device_tested": False}, indent=2) + "\n")
        print(f"XNU payload: {args.output} ({len(payload)} bytes)")
    except (OSError, ValueError, UnicodeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
