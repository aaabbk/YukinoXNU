#!/usr/bin/env python3
"""Check UniXNU packaging with two tiny, independent job directories."""
import hashlib
import importlib.util
import io
import json
import lzma
from pathlib import Path
import runpy
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

BUILD = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("unixnu", BUILD / "verify-unixnu.py")
unixnu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(unixnu)
pack = runpy.run_path(str(BUILD / "pack-xnu.py"))["pack"]
lz4 = runpy.run_path(str(BUILD / "boot_image.py"))["lz4_legacy_payload"]

FLAGS = dict(allow_missing=False, mapping_complete=True, loadable=True, runtime_qualified=True)
KERNEL = struct.pack("<8I", 0xfeedfacf, 0x0100000c, 0x80000002, 12, 0, 0, 0, 0) + b"test"
ARGS = "-v cpus=1"


def receipt(**changes):
    return {**FLAGS, "missing": {}, "stubbed": {}, **changes}


class PrelinkTests(unittest.TestCase):
    def test_each_flag_can_block_qualification(self):
        for name, wanted in FLAGS.items():
            with self.subTest(name=name):
                result = unixnu.prelink_summary(receipt(**{name: not wanted}))
                self.assertIs(result[name], not wanted)
                self.assertEqual(result["blockers"], [name])
                self.assertIs(result["diagnostic_only"], True)

    def test_required_fields_and_boolean_types(self):
        for bad in (None, [], "receipt"):
            with self.subTest(receipt=bad), self.assertRaisesRegex(ValueError, "receipt object"):
                unixnu.prelink_summary(bad)
        for name in receipt():
            incomplete = receipt()
            del incomplete[name]
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, name):
                unixnu.prelink_summary(incomplete)
        for name, wanted in FLAGS.items():
            for bad in (int(wanted), str(wanted), None):
                with self.subTest(name=name, bad=bad), self.assertRaisesRegex(ValueError, name):
                    unixnu.prelink_summary(receipt(**{name: bad}))

    def test_shared_target_is_counted_once_per_owner(self):
        groups = {"A": {"0x10": 2, "0x20": 4}, "B": {"0x10": 3}}
        for name in ("missing", "stubbed"):
            with self.subTest(name=name):
                result = unixnu.prelink_summary(receipt(**{name: groups}))
                self.assertEqual(result[name], dict(owners=2, owner_targets=3, unique_targets=2, sites=9))
                self.assertEqual(result["blockers"], [name])
                self.assertIs(result["diagnostic_only"], True)

    def test_malformed_references(self):
        for name in ("missing", "stubbed"):
            for bad in ([], {"A": {}}, {"A": []}, {"": {"0x10": 1}}, {"A": {"oops": 1}},
                        {"A": {"0x10": True}}, {"A": {"0x10": 0}}, {"A": {"0x10": "2"}}):
                with self.subTest(name=name, bad=bad), self.assertRaises(ValueError):
                    unixnu.prelink_summary(receipt(**{name: bad}))


@patch.object(unixnu, "BOOT_SIZE", 8192)
class VerifyTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.job = Path(temp.name) / "kernel"
        self.dist = Path(temp.name) / "image"
        self.job.mkdir()
        self.dist.mkdir()
        self.image = self.dist / "boot.img"

    def package(self, embedded=KERNEL, args=ARGS, compressed_delta=0, raw_size=None, **changes):
        info = receipt(candidate_written=True, candidate_bytes=len(KERNEL), format="MH_FILESET",
                       candidate_sha256=hashlib.sha256(KERNEL).hexdigest(), page_size=16384, **changes)
        for directory in (self.job, self.dist):
            (directory / "kernel.json").write_text(json.dumps(info))
            (directory / "kernel.macho").write_bytes(KERNEL)
            (directory / "kernel.args").write_bytes(args.encode() + b"\n")

        # Rebuild the outer bytes and hashes even for invalid inner payloads.
        raw = pack(embedded, command_line=args)
        (self.dist / "container.bin").write_bytes(raw)
        stream = lzma.compress(raw, format=lzma.FORMAT_ALONE, preset=0)
        compressed = len(stream) + compressed_delta
        size = len(raw) if raw_size is None else raw_size
        trailer = struct.pack("<8sIIQQ", b"YKCOL001", 1, 0, compressed, size) + stream
        lk = bytearray(68)
        struct.pack_into("<IIQQQ", lk, 0, 0x14000010, 0, 0x80000, len(lk), 8)
        lk[56:60] = b"ARM\x64"
        (self.dist / "lk.bin").write_bytes(lk)
        augmented = lk + trailer
        struct.pack_into("<Q", augmented, 16, len(augmented))
        (self.dist / "lk-aug.bin").write_bytes(augmented)
        augment = dict(lk_bytes=len(lk), trailer_bytes=len(trailer), image_bytes=len(augmented),
                       collection_raw=size, collection_lzma=compressed)
        (self.dist / "augment.json").write_text(json.dumps(augment))

        # pack_v4 zeroes text_offset before encoding the slot.
        slot = lz4(augmented[:8] + bytes(8) + augmented[16:])
        header = struct.pack("<8sI8xI16xI", b"ANDROID!", len(slot), 1584, 4)
        image = header.ljust(4096, b"\0") + slot.ljust(4096, b"\0")
        self.image.write_bytes(image)
        report = dict(size=len(image), partition_size=len(image), header_version=4, ramdisk="none",
                      kernel_compression="lz4", sha256=hashlib.sha256(image).hexdigest(),
                      inputs={"kernel": hashlib.sha256(augmented).hexdigest()})
        self.image.with_suffix(".json").write_text(json.dumps(report))

    def test_verify_separate_jobs(self):
        self.package()
        report = unixnu.verify(self.job, self.image)
        self.assertEqual(report["kernel_args"], ARGS)
        self.assertEqual(report["kernel_sha256"], hashlib.sha256(KERNEL).hexdigest())
        self.assertEqual(report["prelink"]["blockers"], [])
        self.assertIs(report["prelink"]["diagnostic_only"], False)
        self.assertIs(report["device_tested"], False)
        with self.assertRaisesRegex(ValueError, "separate kernel job"):
            unixnu.verify(self.dist, self.image)
        (self.dist / "kernel.args").write_bytes(b"cpus=1\n")
        with self.assertRaisesRegex(ValueError, "different kernel.args"):
            unixnu.verify(self.job, self.image)

    def test_diagnostic_exit_status(self):
        self.package(runtime_qualified=False)
        for options, status in (([], 0), (["--require-qualified"], 2)):
            argv = ["verify-unixnu", str(self.job), str(self.image), *options]
            out, err = io.StringIO(), io.StringIO()
            with self.subTest(options=options), patch.multiple(sys, argv=argv, stdout=out, stderr=err):
                self.assertEqual(unixnu.main(), status)
                self.assertEqual(json.loads(out.getvalue())["prelink"]["blockers"], ["runtime_qualified"])
                self.assertIn("Diagnostic only", err.getvalue())

    def test_exactly_one_cpu_argument(self):
        for args in ("-v", "cpus=2", "cpus=10", "cpus=1 cpus=1", "cpus=2 cpus=1"):
            with self.subTest(args=args):
                self.package(args=args)
                with self.assertRaisesRegex(ValueError, "cpus=1"):
                    unixnu.verify(self.job, self.image)

    def test_wrong_embedded_kernel_bytes(self):
        self.package(embedded=KERNEL[:-1] + b"!")
        with self.assertRaisesRegex(ValueError, "kernel differs"):
            unixnu.verify(self.job, self.image)

    def test_bad_collection_lengths(self):
        size = len(pack(KERNEL, command_line=ARGS))
        for delta in (-1, 1):
            with self.subTest(compressed_delta=delta):
                self.package(compressed_delta=delta)
                with self.assertRaisesRegex(ValueError, "YKCOL001"):
                    unixnu.verify(self.job, self.image)
            with self.subTest(raw_delta=delta):
                self.package(raw_size=size + delta)
                with self.assertRaisesRegex(ValueError, "collection stream or raw size"):
                    unixnu.verify(self.job, self.image)

    def test_impossible_collection_lengths_rejected_before_lzma(self):
        for size in (95, 96 + 512 * 1024 * 1024 + 1024 + 1, (1 << 64) - 1):
            with self.subTest(raw_size=size):
                self.package(raw_size=size)
                with self.assertRaisesRegex(ValueError, "YKCOL001 raw size"):
                    unixnu.verify(self.job, self.image)


if __name__ == "__main__":
    unittest.main()
