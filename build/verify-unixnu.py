#!/usr/bin/env python3
"""Check the final RE6022L1 boot image against the separate UniXNU kernel job.

Exit 0 means the packaging is consistent, not that the device can boot.
The supported prelink gate is a strict zero-residual closure: allow_missing is
false, mapping_complete is true, and missing/stubbed are empty. Upstream
XnuPrelink statically writes loadable and runtime_qualified false (the same
semantics recorded by diting's 24B156 require_complete_prelink), so those two
fields are reported but are not required to be true.
With --require-qualified, exit 2 when that strict closure gate is not met.
"""
import argparse
import hashlib
import json
import lzma
from pathlib import Path
import runpy
import struct
import sys


BOOT_SIZE = 64 * 1024 * 1024
TRAILER = struct.Struct("<8sIIQQ")
CONTAINER = struct.Struct("<8sII10Q")
# The pin binds the module order and every byte: D83 24B156 static, then System.
TRUST_SHA256 = "73261da3fa6c5642108b9a0a7652457f73a699cddc6c4c4f20ac1c6c5ed9e4a8"
TRUST_BYTES = 96228
# Keep the original pre-decompression bound for the complete container.
MAX_CONTAINER = CONTAINER.size + 512 * 1024 * 1024 + 1024
boot = runpy.run_path(str(Path(__file__).with_name("extract-boot-kernel.py")))


def check(condition, message):
    if not condition:
        raise ValueError(message)


def prelink_summary(receipt):
    check(isinstance(receipt, dict), "expected a kernel receipt object")
    required = dict(allow_missing=False, mapping_complete=True)
    for name in required:
        check(type(receipt.get(name)) is bool, f"invalid or absent {name}")
    for name in ("loadable", "runtime_qualified"):
        check(type(receipt.get(name)) is bool, f"invalid or absent {name}")
    result = {name: receipt[name] for name in
              ("allow_missing", "mapping_complete", "loadable", "runtime_qualified")}
    result["qualification"] = "strict-complete-prelink"
    result["qualification_note"] = (
        "XnuPrelink reports loadable/runtime_qualified statically false; the gate is "
        "allow_missing=false, mapping_complete=true and zero missing/stubbed")
    blockers = [name for name, wanted in required.items() if receipt[name] != wanted]
    for name in ("missing", "stubbed"):
        groups = receipt.get(name)
        check(isinstance(groups, dict), f"invalid or absent {name}")
        addresses = set()
        targets = sites = 0
        for owner, refs in groups.items():
            check(owner and isinstance(refs, dict) and refs, f"invalid {name} group")
            for address, count in refs.items():
                check(type(count) is int and count > 0, f"invalid {name} count")
                addresses.add(int(address, 16))
                targets += 1
                sites += count
        # An address shared by several components counts once per owner in CI.
        result[name] = dict(owners=len(groups), owner_targets=targets,
                            unique_targets=len(addresses), sites=sites)
        if targets:
            blockers.append(name)
    result["blockers"] = blockers
    result["diagnostic_only"] = bool(blockers)
    return result


def unpack_slot(slot, lk, augment):
    size = len(lk)
    check(size >= 68 and lk[56:60] == b"ARM\x64" and
          struct.unpack_from("<Q", lk, 16)[0] == size, "bad LK Image header")
    # augment-payload changes image_size; pack_v4 zeroes text_offset.
    check(slot[:8] == lk[:8] and slot[8:24] == struct.pack("<QQ", 0, len(slot)) and
          slot[24:size] == lk[24:], "boot slot does not contain this loader")
    magic, fmt, reserved, compressed, raw_size = TRAILER.unpack_from(slot, size)
    stream = slot[size + TRAILER.size:]
    check((magic, fmt, reserved, compressed) == (b"YKCOL001", 1, 0, len(stream)),
          "invalid YKCOL001 header or length")
    check(CONTAINER.size <= raw_size <= MAX_CONTAINER, "invalid YKCOL001 raw size")
    for name, value in dict(lk_bytes=size, trailer_bytes=len(slot) - size,
                            image_bytes=len(slot), collection_raw=raw_size,
                            collection_lzma=compressed).items():
        check(augment[name] == value, f"augment mismatch: {name}")
    decoder = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE, memlimit=128 * 1024 * 1024)
    raw = decoder.decompress(stream, max_length=raw_size + 1)
    check(decoder.eof and not decoder.unused_data and len(raw) == raw_size,
          "invalid collection stream or raw size")
    return raw


def check_container(raw, kernel, args, trust=None):
    magic, version, header, total, ko, ks, ro, rs, co, cs, to, ts, reserved = CONTAINER.unpack_from(raw)
    check((magic, version, header, total) == (b"YUKXNU01", 1, CONTAINER.size, len(raw)),
          "invalid YUKXNU01 header")
    check(not (ro or rs or reserved), "unexpected ramdisk or flags")
    check(ko == header and ks == len(kernel) and raw[ko:ko + ks] == kernel,
          "boot image kernel differs from kernel job")
    check(co == ((ko + ks + 15) & ~15) and cs == len(args) + 1 and raw[co:co + cs] == args + b"\0",
          "boot image arguments differ from kernel job")
    end = co + cs
    if trust is None:  # Old kernel artifacts have neither a bundle nor a TC segment.
        check(not (to or ts) and end == total, "unexpected optional payload or trailing data")
    else:
        check(len(trust) == TRUST_BYTES and hashlib.sha256(trust).hexdigest() == TRUST_SHA256,
              "expected the original D83 24B156 Static + System bundle")
        check(to == ((end + 15) & ~15) and ts == len(trust) and to + ts == total
              and not any(raw[end:to]) and raw[to:] == trust, "trust cache layout or contents differ from kernel job")
    check([w for w in args.split() if w.startswith(b"cpus=")] == [b"cpus=1"],
          "loader requires exactly one cpus=1")


def verify(kernel_dir, image):
    dist = image.parent
    check(not kernel_dir.samefile(dist), "provide the separate kernel job artifact")
    receipt = json.loads((kernel_dir / "kernel.json").read_bytes())
    kernel = (kernel_dir / "kernel.macho").read_bytes()
    digest = hashlib.sha256(kernel).hexdigest()
    check(receipt["candidate_written"] is True and receipt["candidate_bytes"] == len(kernel)
          and receipt["candidate_sha256"] == digest, "kernel/receipt mismatch")
    magic, cpu, subtype, kind = struct.unpack_from("<4I", kernel)
    check((magic, cpu, subtype & 0xffffff, kind) == (0xfeedfacf, 0x0100000c, 2, 12)
          and receipt["format"] == "MH_FILESET" and receipt["page_size"] == 16384,
          "expected a 16 KiB arm64e MH_FILESET")
    summary = prelink_summary(receipt)
    for name in ("kernel.json", "kernel.args", "kernel.macho"):
        expected = kernel if name == "kernel.macho" else (kernel_dir / name).read_bytes()
        check((dist / name).read_bytes() == expected, f"different {name} in image archive")
    args = (kernel_dir / "kernel.args").read_bytes().removesuffix(b"\n")
    check(0 < len(args) < 1024 and all(32 <= b <= 126 for b in args), "invalid kernel.args")
    report = json.loads(image.with_suffix(".json").read_bytes())
    data = image.read_bytes()
    size, rd, version = boot["read_header"](data)
    check(len(data) == report["size"] == report["partition_size"] == BOOT_SIZE and
          version == report["header_version"] == 4 and rd == 0 and report["ramdisk"] == "none"
          and report["kernel_compression"] == "lz4" and size <= len(data) - boot["PAGE"],
          "invalid boot-v4 layout")
    check(hashlib.sha256(data).hexdigest() == report["sha256"], "boot image SHA-256 mismatch")
    slot = boot["lz4_legacy_decode"](data[boot["PAGE"]:boot["PAGE"] + size])
    augmented = (dist / "lk-aug.bin").read_bytes()
    check(slot == augmented[:8] + bytes(8) + augmented[16:] and
          hashlib.sha256(augmented).hexdigest() == report["inputs"]["kernel"],
          "boot slot/augmented loader mismatch")
    augment = json.loads((dist / "augment.json").read_bytes())
    raw = unpack_slot(slot, (dist / "lk.bin").read_bytes(), augment)
    check(raw == (dist / "container.bin").read_bytes(), "different container in boot slot")
    bundle = kernel_dir / "trust.bundle"
    trust = bundle.read_bytes() if bundle.exists() else None
    check_container(raw, kernel, args, trust)
    return dict(image_sha256=report["sha256"], image_bytes=len(data), slot_bytes=size,
                trustcache_bytes=len(trust) if trust else 0, trustcache_sha256=TRUST_SHA256 if trust else None,
                kernel_bytes=len(kernel), kernel_sha256=digest, page_size=receipt["page_size"],
                kernel_args=args.decode("ascii"), container_sha256=hashlib.sha256(raw).hexdigest(),
                augment=augment, prelink=summary, device_tested=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel_dir", type=Path, help="extracted kernel artifact")
    parser.add_argument("image", type=Path, help="boot .img in the extracted image artifact")
    parser.add_argument("--require-qualified", action="store_true")
    args = parser.parse_args()
    try:
        report = verify(args.kernel_dir, args.image)
    except (OSError, ValueError, KeyError, TypeError, struct.error, lzma.LZMAError) as exc:
        parser.exit(1, f"UniXNU verification failed: {exc}\n")
    print(json.dumps(report, indent=2))
    if report["prelink"]["diagnostic_only"]:
        print("Diagnostic only; not for boot: " + ", ".join(report["prelink"]["blockers"]),
              file=sys.stderr)
        if args.require_qualified:
            return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
