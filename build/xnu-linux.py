#!/usr/bin/env python3
"""Build XNU's source-only ARM64 profile on Linux or macOS."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import fcntl
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import time
import urllib.request

IS_DARWIN = platform.system() == "Darwin"
# Xcode still ships GNU make 3.81, which predates --output-sync (4.0). Passing it
# stops the build before the first rule runs, so only ask for it on Linux.
MAKE_SYNC = [] if IS_DARWIN else ["--output-sync=target"]
# The LTO comparison kernel for XnuPrelink is built by Apple's toolchain: only
# xcrun's ld64 carries libLTO, and cctools-port is configured without LTO here.
REFERENCE_BUILD = os.environ.get("YUKINO_XNU_REFERENCE") == "1"
ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "build/tools/xnu-linux"
OUT = ROOT / "out/xnu/linux"
LLVM = ROOT / "build/tools/llvm/usr/lib/llvm-18/bin"
MANIFEST = ROOT / "build/xnu-linux.json"
DEVICE_CONFIG = None
# Source generation. 8796 is the tree this port grew up on; 12377 is the public
# tree that pairs with iOS 27. Each generation carries its own complete series.
# 12377 ships two consolidated patches: UniXNU's arm64e series applied to the
# pristine pin, then this port's deltas on top. Both are exact (`--fuzz=0`),
# because they are generated as diffs against the commit the pin names.
PINNED_SOURCE = os.environ.get("YUKINO_XNU_SOURCE", "8796")
if PINNED_SOURCE not in ("8796", "12377"):
    raise SystemExit("YUKINO_XNU_SOURCE must be 8796 or 12377")
SOURCE_MANIFEST = ROOT / ("xnu/source.json" if PINNED_SOURCE == "8796"
                          else f"xnu/source-{PINNED_SOURCE}.json")
PATCH_FUZZ = "0"
# The XNU makefiles upgrade "arm64" to "arm64e" for the kernel unless
# ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG is pre-set, so the choice has to be
# explicit here. The default keeps the non-PAC kernel this tree boots today.
PINNED_ARCH = os.environ.get("YUKINO_XNU_ARCH", "arm64")
if PINNED_ARCH not in ("arm64", "arm64e"):
    raise SystemExit("YUKINO_XNU_ARCH must be arm64 or arm64e")
# The production kernel builds without LTO. The symbol-bearing LTO comparison
# kernel is the reference build (YUKINO_XNU_REFERENCE=1, build-reference.yml);
# YUKINO_XNU_LTO=1 remains available for an explicit diagnostic build.
LTO_BUILD = REFERENCE_BUILD or os.environ.get("YUKINO_XNU_LTO", "0") == "1"
# Keep the current native-PAC kernel ABI: kexts carry their own PAC, while the
# kernel C code is built without Apple's ptrauth instrumentation.  Upstream
# clang uses YUKINO_NO_APPLE_PAC for this; Apple clang needs the feature flags
# disabled explicitly on an arm64e target.
MACOS_ARM64E_NO_PAC_FLAGS = (
    " -DYUKINO_NO_APPLE_PAC=1"
    " -fno-ptrauth-calls"
    " -fno-ptrauth-returns"
    " -fno-ptrauth-intrinsics"
    " -fno-ptrauth-indirect-gotos"
    " -fno-ptrauth-auth-traps"
    # Apple clang 17 still gives cold-split and machine-outlined helpers
    # pacibsp/autibsp/retab even with -fno-ptrauth-returns (28 hits in the
    # non-LTO VMAPPLE kernel). Those generated helpers would trip
    # yukino_pac_autodetect and keep the PAC keys enabled for a kernel whose
    # real functions have no ptrauth instructions. Both passes are optional
    # size optimizations; disabling them keeps production at zero PAC hits.
    " -mno-outline"
    " -Xclang -fno-split-cold-code"
)


def target_ptrauth_flags():
    """Keep the kernel's existing native-PAC/no-Apple-PAC ABI on Darwin arm64e."""
    if IS_DARWIN and PINNED_ARCH == "arm64e":
        return MACOS_ARM64E_NO_PAC_FLAGS
    return ""


sys.path.insert(0, str(ROOT / "build"))
from config import configuration, products
from functools import lru_cache


@lru_cache(maxsize=None)
def native_configuration(path):
    config = configuration(path)
    if config["XNU_NATIVE_SUPPORTED"] != "1":
        raise ValueError(f"native XNU is not enabled by {path}")
    return config


def selected_device():
    if DEVICE_CONFIG is not None:
        return Path(DEVICE_CONFIG).resolve()
    available = []
    for _, path in sorted(set(products().values())):
        config = configuration(ROOT / path)
        if config["XNU_NATIVE_SUPPORTED"] == "1":
            available.append(ROOT / path)
    if len(available) != 1:
        raise ValueError("select a native XNU device with --device-config")
    return available[0]


def patch_series(device_config=None):
    """Apply shared, SoC and device overlays in that order, without make evaluation."""
    config = Path(device_config or selected_device()).resolve()
    if not config.is_relative_to((ROOT / "devices").resolve()) or config.name != "device.mk":
        raise ValueError("XNU device configuration must be a devices/.../device.mk file")
    values = {}
    for line in config.read_text().splitlines():
        match = re.fullmatch(r"\s*(SOC_VENDOR|SOC)\s*:=\s*([A-Za-z0-9_-]+)\s*(?:#.*)?", line)
        if match:
            if match[1] in values:
                raise ValueError(f"duplicate {match[1]} in {config}")
            values[match[1]] = match[2]
    if set(values) != {"SOC_VENDOR", "SOC"}:
        raise ValueError(f"literal SOC_VENDOR and SOC are required in {config}")
    # A newer generation ships one consolidated patch against its own pin: the 8796
    # series cannot be replayed on it reliably (its hunks move and the relocated
    # ones land in the wrong place), so the two kinds of tree never mix.
    base = "8796" if PINNED_SOURCE == "8796" else PINNED_SOURCE
    directories = [ROOT / "platform/common/xnu" / base,
                   ROOT / "platform" / values["SOC_VENDOR"] / values["SOC"] / "xnu" / base,
                   config.parent / "xnu" / base]
    result = []
    for directory in directories:
        for path in sorted(directory.glob("*.patch")):
            if not path.resolve().is_relative_to(ROOT.resolve()) or not path.is_file():
                raise ValueError(f"invalid XNU patch: {path}")
            result.append(path)
    return result


def bootstrap_sources():
    config = native_configuration(str(selected_device()))
    result = []
    for key in ("XNU_COMMON_SOURCES", "XNU_PLATFORM_SOURCES", "XNU_DEVICE_SOURCES"):
        for name in config[key].split():
            path = (ROOT / name).resolve()
            if not path.is_relative_to(ROOT) or not path.is_file():
                raise ValueError(f"invalid native source: {name}")
            if path in result:
                raise ValueError(f"duplicate native source: {name}")
            result.append(path)
    return result


def stage_target(path):
    config = native_configuration(str(selected_device()))
    mappings = dict(item.split("=", 1) for item in config["XNU_SOURCE_MAP"].split())
    name = str(path.relative_to(ROOT))
    if name in mappings:
        target = Path(mappings[name])
    else:
        filename = (path.parent.name + "_" + path.name if path.parent.name in ("block", "virtio", "ufs", "gpio", "i2c")
                    else "smccc.s" if path.suffix == ".S" else path.name)
        target = Path("libkern/yukino") / filename
    if target.is_absolute() or ".." in target.parts:
        raise ValueError(f"invalid native staging destination: {target}")
    return target


def digest(path):
    value = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for data in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(data)
    return value.hexdigest()


def pthread_patches():
    return sorted((ROOT / "platform/common/xnu/libpthread/514.100.2").glob("*.patch"))


def crypto_patches():
    return sorted((ROOT / "platform/common/xnu/bearssl/7bea48e5").glob("*.patch"))


def hfs_patches():
    return sorted((ROOT / "platform/common/xnu/hfs/627.100.6").glob("*.patch"))


def hid_patches():
    return sorted((ROOT / "platform/common/xnu/iohid/1915.140.3").glob("*.patch"))


def build_fingerprint():
    files = [Path(__file__), MANIFEST, SOURCE_MANIFEST, selected_device(),
             ROOT / "build/xnu.mk", ROOT / "build/config.mk", ROOT / "build/config.py",
             ROOT / native_configuration(str(selected_device()))["PLATFORM_CONFIG"]]
    files += sorted(path for path in (ROOT / "build/linux").rglob("*")
                    if path.is_file() and "__pycache__" not in path.parts)
    files += patch_series()
    files += pthread_patches()
    files += crypto_patches()
    files += hfs_patches()
    files += hid_patches()
    files += bootstrap_sources()
    if software_aes_required():
        files += [ROOT / "application/xnu/NativeAES.cpp",
                  ROOT / "application/xnu/OriginalAESABI.h",
                  ROOT / "application/xnu/yukino_software_aes_probe.cpp",
                  ROOT / "application/xnu/software-aes-24A446.json"]
    value = hashlib.sha256()
    value.update(b"arch=" + PINNED_ARCH.encode() + b"\0")
    for path in files:
        value.update(str(path.relative_to(ROOT)).encode() + b"\0")
        value.update(path.read_bytes())
    return value.hexdigest()


def environment():
    env = os.environ.copy()
    env.update(TMPDIR=str(TOOLS / "tmp"), LC_ALL="C")
    env["KERNEL_BUILD_DATE"] = os.environ.get("KERNEL_BUILD_DATE", "Sat Oct 24 00:00:00 UTC 2026")
    env["KERNEL_BUILD_OBJROOT"] = "YukinoXNU/xnu/linux"
    env["PATH"] = os.pathsep.join(map(str, [TOOLS / "bin", LLVM])) + os.pathsep + env["PATH"]
    return env


def apply_patch(patch, source, fuzz, rejects):
    """Apply one patch, keeping rejects out of the tree.

    The shared 8796 series cannot place every hunk on 12377; those hunks are
    re-expressed by the generation's own patch and the leftover reject files are
    what proves the adaptation covered them.
    """
    path = OUT / "logs" / (patch.stem + ".log")
    path.parent.mkdir(parents=True, exist_ok=True)
    reject = rejects / (patch.stem + ".rej")
    with path.open("wb") as stream:
        result = subprocess.run(["patch", "--batch", "--forward", "-p1", "--fuzz=" + fuzz,
                                 "-i", str(patch), "-r", str(reject)],
                                cwd=source, env=environment(), stdout=stream,
                                stderr=subprocess.STDOUT)
    if reject.exists() and reject.stat().st_size == 0:
        reject.unlink()
    return result.returncode


# A diagnostic header, as in "IOUserServer.h:169:2: error: expected ')'". The
# shape is matched rather than the word "error" because every compile command
# line carries -Werror and would otherwise be mistaken for a diagnostic.
DIAGNOSTIC = re.compile(r":\d+(?::\d+)?: (?:fatal )?error:")


def diagnostics(text, limit=200):
    """Return every diagnostic with the source line and caret underneath it.

    Printing the message line alone never says which token the parser gave up
    on; the caret and the line it points into are the evidence. The full log
    stays on disk, so the excerpt can be short.
    """
    excerpt, index = [], 0
    while index < len(text) and limit:
        if not DIAGNOSTIC.search(text[index]):
            index += 1
            continue
        block = text[index:index + 12]
        while len(block) > 1 and not block[-1].strip():
            block.pop()
        excerpt.extend(block)
        excerpt.append("")
        limit -= 1
        index += len(block)
    if excerpt:
        return excerpt
    # No compiler diagnostic to quote (a tool died before printing one, or the
    # failure is a make/脚本 error). The last lines of the log name the command,
    # so keep them line-wise instead of a 40-character tail.
    lines = text if isinstance(text, list) else text.splitlines()
    return lines[-60:]


def run(args, log, cwd=ROOT):
    path = OUT / "logs" / (log + ".log")
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as stream:
        result = subprocess.run(list(map(str, args)), cwd=cwd, env=environment(),
                                stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        text = path.read_text(errors="replace").splitlines()
        print("\n".join(diagnostics(text)), file=sys.stderr)
        raise RuntimeError(f"{log} failed ({result.returncode}); full log: {path}")
    print(f"{log}: OK", flush=True)


def fetch_file(url, checksum):
    cache = ROOT / "build/tools/downloads"
    cache.mkdir(parents=True, exist_ok=True)
    destination = cache / url.rsplit("/", 1)[-1]
    # apt-get encodes the epoch in cached filenames; accept only an exact hash.
    if not destination.exists():
        for candidate in cache.glob(destination.name.split("_", 1)[0] + "_*.deb"):
            if digest(candidate) == checksum:
                return candidate
    if destination.exists() and digest(destination) == checksum:
        return destination
    partial = destination.with_suffix(destination.suffix + ".part")
    try:
        with urllib.request.urlopen(url, timeout=60) as source, partial.open("wb") as output:
            shutil.copyfileobj(source, output)
        if digest(partial) != checksum:
            raise ValueError(f"download SHA256 mismatch: {destination.name}")
        partial.replace(destination)
    finally:
        partial.unlink(missing_ok=True)
    return destination


def fetch_source(pin):
    destination = ROOT / "build/tools" / pin["directory"]

    def git(*args):
        return subprocess.check_output(["git", "-C", str(destination), *args], text=True).strip()

    if not destination.exists():
        destination.mkdir(parents=True)
        git("init", "--quiet")
        git("remote", "add", "origin", pin["repository"])
        git("fetch", "--quiet", "--depth=1", "origin", pin["commit"])
        git("-c", "advice.detachedHead=false", "checkout", "--quiet", "--detach", pin["commit"])
    if (git("rev-parse", "HEAD") != pin["commit"] or
            git("remote", "get-url", "origin") != pin["repository"]):
        raise ValueError(f"source differs from pin; refusing to reset {destination}")
    if git("status", "--porcelain"):
        # The commit is the pin, so a dirty tree can only be this port's own
        # patch on top of it -- iig-port takes one to build for a Darwin target.
        # A job runs the recipe twice (kernel, then payload), so the second pass
        # finds that patch in place. Drop it and let the caller reapply it rather
        # than failing a run that has already built everything.
        git("reset", "--hard", "--quiet", pin["commit"])
        git("clean", "-fdq")
    return destination


def bootstrap(manifest, jobs):
    if not IS_DARWIN and (platform.system(), platform.machine()) != ("Linux", "x86_64"):
        raise ValueError("this package recipe supports Linux x86_64 and macOS (arm64) hosts")
    native = ("git", "make", "perl", "patch") if IS_DARWIN else (
        "git", "make", "gcc", "g++", "bison", "flex", "m4", "perl", "patch", "dpkg-deb")
    for tool in native:
        if not shutil.which(tool):
            raise ValueError(f"missing native build dependency: {tool}")
    for directory in (TOOLS / "bin", TOOLS / "tmp", TOOLS / "obj"):
        directory.mkdir(parents=True, exist_ok=True)
    if IS_DARWIN:
        # Apple's toolchain supplies clang, ld64 (with libLTO), mig, iig,
        # unifdef, flex, bison and gm4; there is nothing to unpack or build.
        for tool in ("clang", "ld", "ld-classic", "mig", "migcom", "iig", "unifdef",
                     "plutil", "flex", "bison", "gm4", "nm", "strip", "lipo", "otool", "libtool"):
            if subprocess.run(["xcrun", "--find", tool], capture_output=True).returncode:
                raise ValueError(f"macOS toolchain has no {tool}")
        # Other steps still spell the Mach-O tools with the Linux prefix
        # (build_firehose archives with arm64-apple-darwin22-ar). Provide those
        # names as thin xcrun wrappers instead of teaching every caller.
        bin_dir = TOOLS / "bin"
        bin_dir.mkdir(parents=True, exist_ok=True)
        for name in ("ar", "ranlib", "nm", "strip", "lipo", "libtool", "otool",
                     "nmedit", "dsymutil", "install_name_tool"):
            wrapper = bin_dir / ("arm64-apple-darwin22-" + name)
            wrapper.write_text(f'#!/bin/sh\nexec xcrun {name} "$@"\n')
            wrapper.chmod(0o755)
        # Only the vendored inputs that stage_* actually copy. cctools, mig,
        # iig and unifdef come from xcrun on this host.
        host_tools = {"cctools", "mig", "iig", "unifdef"}
        return {name: fetch_source(pin) for name, pin in manifest["sources"].items()
                if name not in host_tools}
    packages = [{**package, "url": "https://archive.ubuntu.com/ubuntu/" + package["path"]}
                for package in manifest["packages"]]
    with ThreadPoolExecutor(max_workers=4) as workers:
        archives = list(workers.map(lambda package: fetch_file(package["url"], package["sha256"]), packages))
    for package, archive in zip(packages, archives):
        destination = TOOLS if package["package"] == "tcsh" else ROOT / "build/tools/llvm"
        run(["dpkg-deb", "-x", archive, destination], "extract-" + package["package"])
    sources = {name: fetch_source(pin) for name, pin in manifest["sources"].items()}
    obj = TOOLS / "obj/cctools"
    obj.mkdir(parents=True, exist_ok=True)
    if not (obj / "Makefile").exists():
        run([sources["cctools"] / "cctools/configure", "--prefix=" + str(TOOLS),
             "--target=arm64-apple-darwin22", "--disable-lto-support", "--disable-tapi-support"],
            "cctools-configure", obj)
    run(["make", f"-j{jobs}"], "cctools-build", obj)
    run(["make", "install"], "cctools-install", obj)
    mig = sources["mig"] / "migcom.tproj"
    obj = TOOLS / "obj/mig"
    obj.mkdir(parents=True, exist_ok=True)
    run(["bison", "-d", "-o", obj / "parser.c", mig / "parser.y"], "mig-parser")
    run(["flex", "-o", obj / "lexxer.c", mig / "lexxer.l"], "mig-lexer")
    files = [mig / (name + ".c") for name in "error global header mig routine server statement string type user utils".split()]
    run(["gcc", "-O2", '-DMIG_VERSION="bootstrap_cmds-138"', "-I" + str(mig),
         "-I" + str(obj), "-I" + str(sources["mig"] / "compat/non_apple"),
         *files, obj / "parser.c", obj / "lexxer.c", "-o", TOOLS / "bin/migcom"], "mig-build")
    shutil.copy2(mig / "mig.sh", TOOLS / "bin/mig")
    (TOOLS / "bin/mig").chmod(0o755)
    # iig-port is a single file linked against libclang's C API. It has to be
    # told where clang's resource headers live, and the Darwin-defaulting patch
    # is what makes it emit Apple-flavoured output on Linux.
    iig = sources["iig"]
    run(["patch", "-d", str(iig), "-p1", "--batch", "--forward",
         "-i", str(ROOT / "build/linux/iig-port-darwin-target.patch")], "iig-port-patch")
    libdir = LLVM.parent / "lib"
    run([str(LLVM / "clang++"), "-O2", "-std=c++17",
         f'-DUNIXNU_CLANG_RESOURCE_DIR="{libdir / "clang" / "18"}"',
         "-I" + str(LLVM.parent / "include"),
         str(iig / "iig.cpp"),
         f"-Wl,-rpath,{libdir}", "-L" + str(libdir), "-lclang", "-ldl",
         "-o", TOOLS / "bin/iig"], "iig-build")
    obj = TOOLS / "obj/unifdef"
    obj.mkdir(parents=True, exist_ok=True)
    (obj / "version.h").write_text('"@(#) $Version: unifdef-2.12 $\\n"\n')
    run(["gcc", "-O2", "-I" + str(obj), sources["unifdef"] / "unifdef.c", "-o", TOOLS / "bin/unifdef"], "unifdef-build")
    (TOOLS / "receipt.json").write_text(json.dumps({"manifest_sha256": digest(MANIFEST),
                                                  "kernel_support_archive": False}, indent=2) + "\n")


def prepare_source():
    run([sys.executable, ROOT / "build/fetch-xnu.py"], "xnu-source")
    patches = patch_series()
    fingerprint = hashlib.sha256(SOURCE_MANIFEST.read_bytes() +
                                 json.dumps(native_configuration(str(selected_device())), sort_keys=True).encode() +
                                 b"".join(str(path.relative_to(ROOT)).encode() + b"\0" + path.read_bytes()
                                          for path in patches)).hexdigest()
    stamp = OUT / "source-patches.json"
    source = OUT / "source"
    # The build-tree cache restores source, obj and sdk together under a prefix
    # key, so a run can start with a freshly generated source tree next to the
    # previous run's objects. make then sees every object as newer than the
    # regenerated sources and links the stale member list, which keeps objects
    # for files the options just removed. Stamp the object tree with the
    # fingerprint it belongs to and drop it when that fingerprint moves.
    objects = OUT / "obj"
    object_stamp = objects / ".source-sha256"
    if objects.exists() and (not object_stamp.exists()
                             or object_stamp.read_text().strip() != fingerprint):
        shutil.rmtree(objects)
    if source.exists():
        if not stamp.exists() or json.loads(stamp.read_text())["sha256"] != fingerprint:
            history = OUT / "history" / ("source-" + str(time.time_ns()))
            history.mkdir(parents=True)
            source.rename(history / "source")
            if stamp.exists():
                stamp.rename(history / stamp.name)
            print(f"Preserved previous generated source: {history}", flush=True)
    if not source.exists():
        shutil.copytree(ROOT / "xnu/upstream", source, ignore=shutil.ignore_patterns(".git"))
        if IS_DARWIN:
            # doconf looks up config/MASTER.<arch>.<machine> with a lowercase
            # machine name. The Linux host never finds it (the tree ships
            # MASTER.arm64.VMAPPLE), a case-insensitive macOS filesystem does,
            # and the resulting option set differs: the macOS reference build
            # lost CONFIG_JETSAM and vm_compressor.c then failed on
            # memorystatus_swap_all_apps. Drop the file so both hosts configure
            # from MASTER alone; the reference must match the boot kernel.
            for name in ("MASTER.arm64.VMAPPLE", "MASTER.arm64.vmapple", "MASTER.arm64.Vmapple"):
                (source / "config" / name).unlink(missing_ok=True)

        rejects = OUT / "rejects"
        if rejects.exists():
            shutil.rmtree(rejects)
        rejects.mkdir(parents=True)
        shared = ROOT / "platform/common/xnu/8796"
        for patch in patches:
            status = apply_patch(patch, source, PATCH_FUZZ, rejects)
            tolerable = PINNED_SOURCE != "8796" and shared in patch.parents
            if status and not tolerable:
                raise RuntimeError(f"{patch.stem} failed ({status}); see logs/{patch.stem}.log")
            print(f"{patch.stem}: {'OK' if not status else 'deferred to the adaptation'}", flush=True)
        # A reject file is written per patch, so its presence alone proves nothing:
        # the generation's own patch may have landed the same lines afterwards.
        # Demand instead that every rejected addition exists in the final tree.
        # bsd/vm/vm_unix.c is exempt on purpose: its hunks only widen a syscall to
        # the macOS target and the first 12377 build does not need it.
        deferred = {"bsd/vm/vm_unix.c"}
        missing = []
        for reject in sorted(rejects.iterdir()):
            target = source / reject.name[:-len(".rej")]
            if not target.exists():
                missing.append(reject.name)
                continue
            relative = str(target.relative_to(source))
            if relative in deferred:
                continue
            text = target.read_text(errors="replace")
            for line in reject.read_text(errors="replace").splitlines():
                if line.startswith("+") and not line.startswith("+++") and line[1:].strip():
                    if line[1:] not in text:
                        missing.append(relative)
                        break
        if missing:
            raise RuntimeError("rejected hunks are not in the final tree: " + ", ".join(sorted(set(missing))))
        stamp.write_text(json.dumps({"sha256": fingerprint}) + "\n")
    objects.mkdir(parents=True, exist_ok=True)
    object_stamp.write_text(fingerprint + "\n")
    if IS_DARWIN:
        makeinc = source / "makedefs/MakeInc.def"
        marker = "\t-enable-trivial-auto-var-init-zero-knowing-it-will-be-removed-from-clang \\\n"
        if makeinc.is_file():
            text = makeinc.read_text()
            if marker in text:
                # 8796's makedefs still asks for this upstream-clang-only
                # spellchecker escape hatch; Xcode 16's clang rejects it as an
                # unknown argument. 12377 already dropped the flag. The Linux
                # target-cc wrapper strips it; on macOS the XNU makefiles use
                # xcrun clang directly, so remove it from the generated tree.
                makeinc.write_text(text.replace(marker, ""))
                print("removed unsupported Apple-clang flag from 8796 MakeInc.def", flush=True)
    # 12377 dropped the external projects XNU still includes: TrustCache
    # (pmap_cs.h), CoreEntitlements (amfi.h) and CoreTrust. The OS profiles take
    # them from 8796.101.5. This runs on every build, not only when the tree is
    # regenerated, because the source directory is restored from cache.
    for vendored in sorted((ROOT / "xnu/external").iterdir()):
        if not vendored.is_dir():
            continue
        # Add only what the pin does not ship: 12377 still carries CoreTrust, and
        # overwriting it with the older vendored copy removed constants that
        # libkern/coretrust/coretrust.h references.
        root = source / "EXTERNAL_HEADERS" / vendored.name
        for item in sorted(vendored.rglob("*")):
            if not item.is_file():
                continue
            target = root / item.relative_to(vendored)
            if not target.exists():
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(item, target)
    destination = source / "libkern/yukino"
    destination.mkdir(parents=True, exist_ok=True)
    targets = set()
    for path in bootstrap_sources():
        if path.suffix in (".c", ".S", ".cpp"):
            target = source / stage_target(path)
            if target in targets:
                raise ValueError(f"native sources collide at {target}")
            targets.add(target)
            target.parent.mkdir(parents=True, exist_ok=True)
            if not target.exists() or target.read_bytes() != path.read_bytes():
                shutil.copy2(path, target)
    # Historical patches contain registration entries for the first port.
    # Retain only the selected native modules; additional adapters register from
    # their configuration, without editing common patches or this builder.
    selected = {str(path.relative_to(source)) for path in targets}
    registered = set()
    for registry in ("libkern/conf/files", "iokit/conf/files.arm64"):
        path = source / registry
        lines = []
        for line in path.read_text().splitlines():
            words = line.split()
            if words and words[0].startswith("libkern/yukino/"):
                if words[0] not in selected:
                    continue
                registered.add(words[0])
                if registry == "iokit/conf/files.arm64":
                    # doconf reads the word after "optional" as a config option
                    # (MASTER defines IOKITCPP); a bare "optional" aborts the
                    # generated Makefile, silently reusing a stale one. Both
                    # patches and appended entries must use one valid spelling,
                    # and iokitcpp never changes how a .c file is compiled.
                    line = words[0] + " optional iokitcpp"
            lines.append(line)
        text = "\n".join(lines) + "\n"
        if path.read_text() != text:
            path.write_text(text)
    with (source / "iokit/conf/files.arm64").open("a") as output:
        for name in sorted(selected - registered):
            if name.startswith("libkern/yukino/"):
                output.write(name + " optional iokitcpp\n")
    for executable in (ROOT / "build/linux").glob("*.py"):
        executable.chmod(0o755)
    # iig writes its headers and implementations inside the source tree, which
    # is itself cached between runs. A header left over from an interrupted or
    # older iig run looks newer than its .iig and make never rebuilds it, so the
    # compiler sees a truncated file that no source in the tree explains.
    for definition in (source / "iokit/DriverKit").glob("*.iig"):
        for suffix in (".h", ".iig.cpp"):
            definition.with_suffix(suffix).unlink(missing_ok=True)
    return source


def stage_pthread(source, manifest):
    provider = ROOT / "build/tools" / manifest["sources"]["libpthread"]["directory"]
    target = source / "bsd/pthread/yukino_provider"
    for directory in ("kern", "private", "include"):
        shutil.copytree(provider / directory, target / directory, dirs_exist_ok=True)
    shutil.copy2(ROOT / "build/linux/sdk/TargetConditionals.h", target / "TargetConditionals.h")
    for patch in pthread_patches():
        run(["patch", "--batch", "--fuzz=0", "-p1", "-i", patch], "pthread-" + patch.stem, target)


def stage_crypto(source, manifest):
    provider = ROOT / "build/tools" / manifest["sources"]["bearssl"]["directory"]
    target = source / "libkern/crypto/yukino_bearssl"
    shutil.copytree(provider / "inc", target / "inc", dirs_exist_ok=True)
    (target / "src/symcipher").mkdir(parents=True, exist_ok=True)
    files = ("inner.h", "config.h", *["symcipher/" + name + ".c" for name in
             ("aes_ct", "aes_ct_enc", "aes_ct_dec", "aes_ct_cbcenc", "aes_ct_cbcdec")],
             "hash/md5.c", "hash/sha1.c", "hash/sha2big.c", "codec/dec32le.c", "codec/enc32le.c",
             "codec/dec32be.c", "codec/enc32be.c", "codec/dec64be.c", "codec/enc64be.c")
    for name in files:
        (target / "src" / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(provider / "src" / name, target / "src" / name)
    shutil.copy2(provider / "LICENSE.txt", target / "LICENSE.txt")
    for patch in crypto_patches():
        run(["patch", "--batch", "--fuzz=0", "-p1", "-i", patch], "bearssl-" + patch.stem, target)


def stage_hfs(source, manifest):
    provider = ROOT / "build/tools" / manifest["sources"]["hfs"]["directory"]
    target = source / "bsd/yukino_hfs"
    for directory in ("core", "hfs_encodings"):
        shutil.copytree(provider / directory, target / directory, dirs_exist_ok=True)
    shutil.copy2(ROOT / "build/linux/sdk/TargetConditionals.h", target / "TargetConditionals.h")
    for patch in hfs_patches():
        run(["patch", "--batch", "--fuzz=0", "-p1", "-i", patch], "hfs-" + patch.stem, target)
    if PINNED_SOURCE != "8796":
        # The provider is staged after the patch series, so the declaration a newer
        # tree dropped has to be written into the file itself.
        # The provider is legacy source: several units are not valid UTF-8, so the
        # declaration is prepended as bytes rather than decoded text.
        marker = b"/* yukino: declaration removed with the snapshot event API */"
        head = (b"struct vnode;\n" + marker + b"\n"
                b"int nspace_snapshot_event(struct vnode *, long, unsigned long long, void *);\n"
                b"int resolve_nspace_item(struct vnode *, unsigned long long);\n"
                b"int vfs_materialize_file(struct vnode *, unsigned long long, long long, long long);\n"
                b"int vfs_materialize_dir(struct vnode *, unsigned long long, char *, unsigned long);\n")
        for unit in sorted((target / "core").glob("*.c")):
            text = unit.read_bytes()
            if marker not in text:
                unit.write_bytes(head + text)


def stage_hid(source, manifest):
    pin=manifest["sources"]["iohid"]
    provider=ROOT/"build/tools"/pin["directory"]
    target=source/"iokit/Kernel/arm/yukino_hid"
    target.mkdir(parents=True,exist_ok=True)
    for name,relative in pin["files"].items():
        if Path(name).name!=name or ".." in Path(relative).parts:
            raise ValueError("invalid HID provider path")
        shutil.copy2(provider/relative,target/name)
    for patch in hid_patches():
        run(["patch","--batch","--fuzz=0","-p1","-i",patch],"iohid-"+patch.stem,target)
    for source_name,target_name in (("event_service.h","IOHIDEventService.h"),
                                    ("debug.h","IOHIDDebug.h"),("graphics_types.h","IOGraphicsTypes.h")):
        shutil.copy2(ROOT/"application/hid"/source_name,target/target_name)


def stage_sdk(manifest):
    sdk = OUT / "sdk"
    sources = {name: ROOT / "build/tools" / pin["directory"] for name, pin in manifest["sources"].items()}
    for relative, filename in (("usr/local/libexec", "availability.pl"), ("usr/include", "AvailabilityVersions.h")):
        directory = sdk / relative
        directory.mkdir(parents=True, exist_ok=True)
        shutil.copy2(sources["availability"] / filename, directory / filename)
    (sdk / "usr/local/libexec/availability.pl").chmod(0o755)
    for directory in ("include", "private"):
        shutil.copytree(sources["libplatform"] / directory, sdk / "usr/local/include", dirs_exist_ok=True)
    destination = sdk / "usr/local/include/kernel/os"
    destination.mkdir(parents=True, exist_ok=True)
    shutil.copy2(ROOT / "build/linux/sdk/TargetConditionals.h", destination.parent / "TargetConditionals.h")
    (sdk / "usr/local/lib/kernel/platform").mkdir(parents=True, exist_ok=True)
    for header in (sources["libdispatch"] / "os").glob("*.h"):
        unifdef = "unifdef" if IS_DARWIN else str(TOOLS / "bin/unifdef")
        result = subprocess.run([unifdef, "-DKERNEL=1", "-DOS_FIREHOSE_SPI=1",
                                 "-DOS_VOUCHER_ACTIVITY_SPI_TYPES=1", "-UOS_VOUCHER_ACTIVITY_SPI", str(header)],
                                stdout=subprocess.PIPE, check=False)
        if result.returncode not in (0, 1):
            raise ValueError(f"unifdef failed on {header}")
        (destination / header.name).write_bytes(result.stdout)


def make_options(source, jobs):
    options = {"SRCROOT": source, "VERSDIR": source, "OBJROOT": OUT / "obj", "SYMROOT": OUT / "sym",
               "DSTROOT": OUT / "dst", "SDKROOT_RESOLVED": OUT / "sdk", "HOST_SDKROOT_RESOLVED": "/",
               "SDKVERSION": "17.0", "PLATFORM": "iPhoneOS", "PLATFORMPATH": OUT / "sdk", "HOST_OS_VERSION": "0",
               "PLUTIL": ROOT / "build/linux/plutil.py", "CC": ROOT / "build/linux/target-cc.py",
               "CXX": ROOT / "build/linux/target-cc.py", "HOST_CC": ROOT / "build/linux/host-cc.py",
               "HOST_FLEX": "flex", "HOST_BISON": "bison", "HOST_GM4": "m4",
               # These are Linux ELF build tools, with no Mach-O signing step.
               "HOST_CODESIGN": "/bin/true", "HOST_CODESIGN_ALLOCATE": "/bin/true",
               # 12377's script has no shebang, so the makefile's bare invocation
               # reaches /bin/sh; give the variable an interpreter.
               # 12377's script has no shebang; on Linux the rule runs the
               # variable bare, so it needs an interpreter. On Darwin the rule
               # already prepends python3 and a second path becomes the script.
               "VM_SANITIZE_ADOPTION_CHECK": (str(source / "tools/vm_sanitize_enforcement.py")
                                              if IS_DARWIN else
                                              f"{sys.executable} {source}/tools/vm_sanitize_enforcement.py"),
               "MIG": TOOLS / "bin/mig", "MIGCOM": TOOLS / "bin/migcom", "MIGCC": ROOT / "build/linux/target-cc.py",
               "IIG": TOOLS / "bin/iig", "UNIFDEF": TOOLS / "bin/unifdef", "DSYMUTIL": LLVM / "dsymutil",
               "ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG": PINNED_ARCH, "YUKINO_NO_KDK": "1",
               "LD_KERNEL_LIBS": "", "BUILD_STATIC_LINK": "0",
               "LDFLAGS_KERNEL_ONLY_CONFIG_RELEASEARM64": "",
               # This loader maps the segments itself and no kcgen runs, so the kernel
               # stays an MH_EXECUTE with chained fixups. -add_split_seg_info is still
               # required: XnuPrelink refuses a native image without split-segment
               # relocation information ("Native image has no split-segment relocation
               # information"), and that record is what lets the fileset emitter rebase
               # our segments into a collection. Upstream XNU links arm64e kernels with
               # it whenever XNU_KERNEL_CHAINED_FIXUPS=1.
               "LDFLAGS_KERNEL_ONLY_SUBARCH_arm64": "-Wl,-kernel,-threaded_starts_section",
               "LDFLAGS_KERNEL_ONLY_SUBARCH_arm64e": "-Wl,-add_split_seg_info,-kernel,-threaded_starts_section",
               "BUILD_LTO": "1" if LTO_BUILD else "0", "BUILD_DSYM": "0",
               "DO_CTFMERGE": "0", "CTFCONVERT": "", "CTFMERGE": "",
               "CTFINSERT": "", "CTFDUMP": "", "GIT": "git", "SCAN_BUILD": "",
               "MEMORY_SIZE": os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE"),
               "SYSCTL_HW_PHYSICALCPU": jobs, "SYSCTL_HW_LOGICALCPU": jobs, "MAKEJOBS": f"-j{jobs}",
               "TARGET_CONFIGS": "RELEASE ARM64 VMAPPLE", "VERBOSE": "YES", "RC_DARWIN_KERNEL_VERSION": "22.6.0"}
    # Upstream tracks command-line flags, including for assembly. Changing our
    # wrappers/profile must invalidate objects just like changing the compiler.
    config = native_configuration(str(selected_device()))
    generation = "" if PINNED_SOURCE == "8796" else (" -DYUKINO_XNU_" + PINNED_SOURCE)
    compat = ""
    ptrauth = target_ptrauth_flags()
    if IS_DARWIN:
        compat = (" -DYUKINO_EXPERIMENTAL_CLANG=1 -include "
                  + str(ROOT / "build/linux/compiler-compat.h"))
    options["OTHER_CFLAGS"] = (compat + ptrauth + generation +
                              " -DYUKINO_BUILD_ABI_HASH=" + build_fingerprint()[:16] +
                              " -I" + str(ROOT / "application/include") +
                              " -I" + str(ROOT / "platform/common/include") +
                              "".join(" -I" + str(ROOT / item) for item in
                                      config["PLATFORM_INCLUDES"].split()) +
                              "".join(" " + flag for flag in
                                      config.get("XNU_PLATFORM_FLAGS", "").split()) +
                              " -I" + str(source / "iokit/Kernel/arm/yukino_hid"))
    warnings = "unused-parameter missing-field-initializers unknown-warning-option deprecated-declarations unused-but-set-variable enum-enum-conversion enum-conversion reserved-identifier single-bit-bitfield-constant-conversion null-pointer-subtraction invalid-offsetof gnu-folding-constant reorder-init-list enum-compare deprecated-enum-enum-conversion void-pointer-to-enum-cast void-pointer-to-int-cast pointer-to-int-cast sign-compare c99-designator cast-function-type-strict cast-function-type-mismatch anon-enum-enum-conversion deprecated-anon-enum-enum-conversion deprecated-volatile bounds-safety-legacy-checks-enabled unterminated-string-initialization default-const-init-field-unsafe"
    options["WARNFLAGS_STD"] = "-Wall -Wextra -Werror " + " ".join("-Wno-" + name for name in warnings.split())
    if IS_DARWIN:
        # Absolute paths, never "xcrun tool": SETUP/config invokes the lexer as
        #   env M4=$(HOST_GM4) $(HOST_FLEX) --header-file=...
        # so a value with a space makes the shell run gm4 with flex's arguments.
        def tool(name):
            return subprocess.check_output(["xcrun", "--find", name], text=True).strip()
        clang, clangxx = tool("clang"), tool("clang++")
        options.update({
            "CC": clang, "CXX": clangxx, "HOST_CC": clang, "HOST_CXX": clangxx, "MIGCC": clang,
            "PLUTIL": tool("plutil"), "MIG": tool("mig"), "MIGCOM": tool("migcom"),
            "IIG": tool("iig"), "UNIFDEF": tool("unifdef"),
            "HOST_FLEX": tool("flex"), "HOST_BISON": tool("bison"), "HOST_GM4": tool("gm4"),
            # Host tools are not signed; /bin/true ignores the allocate invocation.
            "HOST_CODESIGN": "/usr/bin/true", "HOST_CODESIGN_ALLOCATE": "/usr/bin/true",
            "DSYMUTIL": tool("dsymutil"), "GIT": "git",
        })
        for name in ("strip", "lipo", "libtool", "otool", "nm", "nmedit"):
            options[name.upper()] = tool(name)
        # SETUP's host tools link with -mmacosx-version-min=$(HOST_OS_VERSION) and
        # -isysroot $(HOST_SDKROOT); "0" and "/" (the Linux wrapper's values) make
        # clang reject the whole build_setup step.
        options["HOST_OS_VERSION"] = subprocess.check_output(
            ["sw_vers", "-productVersion"], text=True).strip()
        # The Linux recipe injects these from build/linux/target-cc.py; xcrun
        # clang gets no wrapper, so the compat profile has to be spelled out.
        options["OTHER_CXXFLAGS"] = (
            "-mllvm -disable-atexit-based-global-dtor-lowering" + ptrauth)
        options["HOST_SDKROOT_RESOLVED"] = subprocess.check_output(
            ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
        # The comparison kernel is never loaded: it exists so the prelink
        # matcher can read its symbols and layout. Keep its reference-only
        # exports and libc escapes out of the production LTO kernel.
        exports = ""
        extra = ""
        if REFERENCE_BUILD:
            keep = ("memcmp", "memcpy", "memmove", "memset", "bzero", "bcopy",
                    "strlen", "strcmp", "strncmp", "strlcpy", "strlcat", "memchr", "strchr")
            exports = "".join(f",-exported_symbol,_{name}" for name in keep)
            extra = ",-undefined,dynamic_lookup"
        # ld-prime (the default ld in Xcode 16) internalises the bitcode memcmp.
        # Classic ld64 has the tested LTO and split-segment path.
        linker = ""
        try:
            linker = "-fuse-ld=" + subprocess.check_output(
                ["xcrun", "--find", "ld-classic"], text=True).strip() + " "
        except (OSError, subprocess.CalledProcessError):
            linker = ""
        # The kernel is an executable that loads kext plug-ins.  With LTO,
        # ld64 is otherwise allowed to internalise or inline global functions
        # away; -export_dynamic keeps them as global symbols so XnuPrelink and
        # kexts can resolve the same KPI surface the non-LTO kernel had.
        lto_globals = ",-export_dynamic" if LTO_BUILD else ""
        if LTO_BUILD:
            options["LDFLAGS_KERNEL_ONLY_SUBARCH_arm64"] += ",-export_dynamic"
        # The prelinked fileset path uses split-segment records and chained
        # fixups.  -threaded_starts_section is the separate standalone-MH_EXECUTE
        # fallback; passing it together with -add_split_seg_info makes Xcode 16's
        # ld-classic emit an empty LC_DYLD_CHAINED_FIXUPS for an LTO kernel.
        # XNU's own XNU_KERNEL_CHAINED_FIXUPS=1 branch likewise uses only
        # -add_split_seg_info and -kernel.
        # The LTO link can leave a branch to the no-LTO stack protector object
        # unresolved (ld: branch out of range to ___stack_chk_fail (0x0)).
        # Root the symbol explicitly so LTO's dead-strip pass keeps its
        # definition from stack_protector.o.
        lto_keep = ",-u,___stack_chk_fail" if LTO_BUILD else ""
        options["LDFLAGS_KERNEL_ONLY_SUBARCH_arm64e"] = (
            linker + "-Wl,-add_split_seg_info,-kernel" +
            lto_globals + lto_keep + exports + extra)
    else:
        for name in ("strip", "lipo", "libtool", "otool", "nm", "nmedit"):
            options[name.upper()] = TOOLS / ("bin/arm64-apple-darwin22-" + name)
    if IS_DARWIN:
        # XNU links its kernel with -nostdlib, so compiler-rt has to be named:
        # __chkstk_darwin/__stack_chk_fail come from builtins. Only the
        # comparison reference takes the profile runtime; a production kernel
        # has PGO disabled and must not inherit the runtime's PAC instructions
        # (they would make yukino_pac_autodetect preserve PAC keys for a
        # no-Apple-PAC kernel). Ask the clang that is actually compiling for
        # its resource directory and take the iOS variants; fail loudly with
        # the directory listing if the names move.
        resource = subprocess.check_output(
            [options["CC"], "-print-resource-dir"], text=True).strip()
        # Xcode 16 keeps the per-platform runtimes somewhere under the resource
        # directory but the exact subdirectory moves between releases, so search
        # for them instead of naming a path.
        libs = sorted(Path(resource).rglob("libclang_rt*.a"))

        def pick(predicate):
            for candidate in libs:
                if predicate(candidate.name):
                    return candidate
            return None

        # Xcode ships the Darwin builtins either as libclang_rt.builtins_ios.a or
        # as the umbrella libclang_rt.ios.a; the simulator variants must not be
        # linked into an arm64 device kernel.
        builtins = (pick(lambda n: "builtins" in n and "ios" in n and "sim" not in n)
                    or pick(lambda n: n in ("libclang_rt.ios.a", "libclang_rt.arm64_ios.a"))
                    or pick(lambda n: n.endswith("_ios.a") and "sim" not in n
                            and not any(k in n for k in ("san", "fuzzer", "profile", "abi"))))
        if builtins is None:
            names = ", ".join(sorted({p.name for p in libs})[:60])
            raise ValueError(f"no compiler-rt builtins under {resource}: {names or 'nothing'}")
        found = [builtins]
        if REFERENCE_BUILD:
            profile = (pick(lambda n: "profile" in n and "ios" in n and "sim" not in n)
                       or pick(lambda n: n == "libclang_rt.profile_ios.a"))
            if profile is not None:
                found.append(profile)
        print("compiler-rt: " + " ".join(path.name for path in found), flush=True)
        # Overriding this variable drops the default "-L$(SDKROOT)/usr/local/lib/
        # kernel -lfirehose_kernel", which is where build_firehose() put the
        # firehose archives. Keep that prefix and append compiler-rt.
        sdk_kernel = OUT / "sdk/usr/local/lib/kernel"
        archives = [f"-L{sdk_kernel}", f"-L{sdk_kernel / 'platform'}", "-lfirehose_kernel",
                    *[str(path) for path in found]]
        if software_aes_required():
            archives.append(
                f"-Wl,-force_load,{sdk_kernel / 'libyukino_software_aes.a'}")
        if LTO_BUILD:
            # osfmk/device/subrs.c defines memcmp, but under LTO ld64 can still
            # report the reference from arm_init as "bitcode symbol ... not
            # compiled in". A CI scan of the objects (nm) showed the definition
            # sitting in osfmk/RELEASE/subrs.o, so force that object into the
            # link: a real definition wins over the internalised bitcode one.
            subrs = OUT / "obj/RELEASE_ARM64_VMAPPLE/osfmk/RELEASE/subrs.o"
            if subrs.is_file():
                archives.append(f"-Wl,-force_load,{subrs}")
        if REFERENCE_BUILD:
            # libclang_rt.profile_ios.a is a userland runtime: it references
            # __stderrp and fprintf, and a kernel has no libc to satisfy them.
            # The comparison kernel is never loaded, so two empty definitions
            # are enough to finish the link and keep the profile entry points
            # that OSKextGrabPgoData refers to.
            stubs = OUT / "reference-stubs.c"
            stubs.parent.mkdir(parents=True, exist_ok=True)
            stubs.write_text(
                "void *__stderrp = 0;\n"
                "int fprintf(void *stream, const char *format, ...)\n"
                "{ (void)stream; (void)format; return 0; }\n")
            stub_object = OUT / "reference-stubs.o"
            subprocess.run([options["CC"], "-target", "arm64-apple-ios17.0", "-mkernel",
                            "-c", str(stubs), "-o", str(stub_object)], check=True)
            archives.append(str(stub_object))
        options["LD_KERNEL_ARCHIVES"] = " ".join(archives)
    if LTO_BUILD:
        # Both the release kernel and the comparison reference use Apple's LTO
        # layout.  The existing source patch keeps osfmk/device/subrs.o as real
        # machine code so non-LTO arm_init can resolve _memcmp.
        options["LDFLAGS_KERNEL_LTO"] = "-Wl,-mllvm,-inline-threshold=100"
        options["BUILD_DSYM"] = "0"
    if IS_DARWIN:
        # The macOS-side doconf run does not pick CONFIG_JETSAM from
        # config/MASTER the way the Linux run does (observed in the macOS
        # compile line: CONFIG_MEMORYSTATUS present, CONFIG_JETSAM absent, and
        # vm_compressor.c then fails on memorystatus_swap_all_apps).  The booted
        # kernel has the same requirement as the comparison kernel.
        options["OTHER_CFLAGS"] += " -DCONFIG_JETSAM=1"
        options["OTHER_CXXFLAGS"] += " -DCONFIG_JETSAM=1"
    return options


def make(source, jobs, target):
    options = make_options(source, jobs)
    run(["make", "-r", *MAKE_SYNC, "-C", source, f"-j{jobs}",
         *[key + "=" + str(value) for key, value in options.items()], target], "xnu-" + target)


def core_options(source, jobs, component=None):
    options = make_options(source, jobs)
    target = OUT / "obj/RELEASE_ARM64_VMAPPLE"
    options.update(CURRENT_KERNEL_CONFIG="RELEASE", CURRENT_ARCH_CONFIG="ARM64",
                   CURRENT_MACHINE_CONFIG="VMAPPLE", CURRENT_BUILD_CONFIG="RELEASE^ARM64^VMAPPLE",
                   SOURCE=str(source) + "/", TARGET=target, OBJPATH=target, RELATIVE_SOURCE_PATH=".")
    if component:
        options.update(SOURCE=str(source / component) + "/", TARGET=target / component,
                       RELATIVE_SOURCE_PATH="./" + component)
    return options


def build_firehose(source, jobs, manifest):
    target = OUT / "obj/RELEASE_ARM64_VMAPPLE"
    configuration = target / "osfmk/conf"
    configuration.mkdir(parents=True, exist_ok=True)
    options = core_options(source, jobs, "osfmk/conf")
    options["TARGET"] = target / "osfmk"
    run(["make", "-r", "-C", configuration, "-f", source / "osfmk/conf/Makefile",
         *[key + "=" + str(value) for key, value in options.items()],
         target / "osfmk/RELEASE/Makefile"], "firehose-kernel-config")
    dispatch = ROOT / "build/tools" / manifest["sources"]["libdispatch"]["directory"]
    library = OUT / "sdk/usr/local/lib/kernel/libfirehose_kernel.a"
    obj = OUT / "firehose_buffer.o"
    recipe = OUT / "firehose.mk"
    # Use the real generated kernel configuration and matching ARM64 flags.
    # The library sees exported kernel APIs, as in Apple's libfirehose target.
    recipe.write_text(
        f"include {target}/osfmk/RELEASE/Makefile\n"
        ".PHONY: yukino-firehose\n"
        "yukino-firehose:\n"
        "\t$(KCC) $(filter-out -DMACH_KERNEL_PRIVATE -DXNU_KERNEL_PRIVATE,$(CFLAGS)) $(INCFLAGS) "
        "-DDISPATCH_USE_DTRACE=0 -DOS_ATOMIC_CONFIG_MEMORY_ORDER_DEPENDENCY=1 "
        "-DOS_ATOMIC_CONFIG_STARVATION_FREE_ONLY=0 "
        f"-I{dispatch} -I{source}/libkern/firehose -I{source}/libkern "
        f"-c {dispatch}/src/firehose/firehose_buffer.c -o {obj}\n"
        f"\t{TOOLS}/bin/arm64-apple-darwin22-ar rcs {library} {obj}\n")
    options = core_options(source, jobs, "osfmk")
    run(["make", "-r", "-C", target / "osfmk/RELEASE", "-f", recipe,
         *[key + "=" + str(value) for key, value in options.items()],
         "yukino-firehose"], "firehose-build")


def software_aes_required():
    # SoftwareAES/NativeAES is the 24A446 arm64e IOAESAccelerator provider.
    # Other source generations or arch targets do not share this ABI.
    return IS_DARWIN and PINNED_SOURCE == "12377" and PINNED_ARCH == "arm64e"


MIN_LLVM_OBJCOPY_MAJOR = 20


def llvm_objcopy_major(path):
    try:
        result = subprocess.run([path, "--version"], capture_output=True,
                                text=True, timeout=10)
    except (OSError, subprocess.SubprocessError):
        return 0
    match = re.search(r"version\s+(\d+)", result.stdout)
    return int(match.group(1)) if match else 0


def find_llvm_objcopy():
    candidates = []
    which = shutil.which("llvm-objcopy")
    if which:
        candidates.append(which)
    if IS_DARWIN:
        result = subprocess.run(["xcrun", "--find", "llvm-objcopy"],
                                capture_output=True, text=True)
        if result.returncode == 0:
            candidates.append(result.stdout.strip())
        # Hosted macOS 26 runners ship keg-only Homebrew llvm@20.  Mach-O
        # --globalize-symbol is available from LLVM 20, so prefer the lowest
        # installed supported version and never fall back to llvm@18.
        for prefix in ("/opt/homebrew", "/usr/local"):
            opt = Path(prefix) / "opt"
            versioned = []
            if opt.is_dir():
                for path in opt.glob("llvm@*/bin/llvm-objcopy"):
                    match = re.search(r"llvm@(\d+)$", path.parent.parent.name)
                    versioned.append(
                        (int(match.group(1)) if match else -1, path))
            for _, path in sorted(versioned, key=lambda item: item[0]):
                candidates.append(str(path))
            candidates.append(f"{prefix}/opt/llvm/bin/llvm-objcopy")
    for candidate in candidates:
        if (candidate and Path(candidate).is_file() and
                llvm_objcopy_major(candidate) >= MIN_LLVM_OBJCOPY_MAJOR):
            return candidate
    raise ValueError(
        "llvm-objcopy >= 20 is required for SoftwareAES (Mach-O "
        "--globalize-symbol); use the runner's llvm@20 or install llvm@20")


def macho_object(raw):
    """Minimal 64-bit Mach-O object reader for the NativeAES vtable."""
    magic, _cpu, _sub, _filetype, ncmds, _sizeofcmds, _flags = \
        struct.unpack_from("<IiiIIII", raw, 0)
    if magic != 0xFEEDFACF:
        raise ValueError(f"unexpected Mach-O object magic {magic:#x}")
    offset = 32
    segments = []
    symtab = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", raw, offset)
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = raw[offset + 8:offset + 24].rstrip(b"\0").decode()
            vmaddr, vmsize, fileoff, filesize, _maxprot, _initprot, nsects, _flags = \
                struct.unpack_from("<QQQQIIII", raw, offset + 24)
            sections = []
            section_offset = offset + 72
            for _ in range(nsects):
                sectname = raw[section_offset:section_offset + 16].rstrip(b"\0").decode()
                addr, size = struct.unpack_from("<QQ", raw, section_offset + 32)
                file_offset, _align, reloff, nreloc, _sflags, _r1, _r2, _r3 = \
                    struct.unpack_from("<IIIIIIII", raw, section_offset + 48)
                sections.append(dict(name=sectname, va=addr, size=size,
                                     offset=file_offset, reloff=reloff,
                                     nreloc=nreloc))
                section_offset += 80
            segments.append(dict(name=segname, va=vmaddr, size=vmsize,
                                 sections=sections))
        elif cmd == 0x2:  # LC_SYMTAB
            symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", raw, offset + 8)
            symtab = (symoff, nsyms, stroff, strsize)
        offset += cmdsize
    if symtab is None:
        raise ValueError("NativeAES object has no symbol table")
    symoff, nsyms, stroff, _strsize = symtab
    symbols = []
    for index in range(nsyms):
        strx, n_type, _n_sect, _n_desc, value = struct.unpack_from(
            "<IBBHQ", raw, symoff + index * 16)
        end = raw.index(b"\0", stroff + strx)
        name = raw[stroff + strx:end].decode()
        symbols.append((name, value, n_type))
    return segments, symbols


def build_software_aes(source, jobs, manifest):
    """Build the SoftwareAES provider as a late kernel archive."""
    if not software_aes_required():
        return
    target = OUT / "obj/RELEASE_ARM64_VMAPPLE"
    # The iokit Makefile has the same CXX/CXXFLAGS/INCFLAGS the kernel uses.
    configuration = target / "iokit/conf"
    configuration.mkdir(parents=True, exist_ok=True)
    options = core_options(source, jobs, "iokit/conf")
    options["TARGET"] = target / "iokit"
    run(["make", "-r", "-C", configuration, "-f", source / "iokit/conf/Makefile",
         *[key + "=" + str(value) for key, value in options.items()],
         target / "iokit/RELEASE/Makefile"], "software-aes-config")

    aes_out = OUT / "software-aes"
    aes_out.mkdir(parents=True, exist_ok=True)
    native_src = ROOT / "application/xnu/NativeAES.cpp"
    probe_src = ROOT / "application/xnu/yukino_software_aes_probe.cpp"
    native_obj = aes_out / "NativeAES.o"
    probe_obj = aes_out / "yukino_software_aes_probe.o"
    bindings_s = aes_out / "yukino_software_aes_bindings.S"
    addresses_s = aes_out / "yukino_software_aes_addresses.S"
    bindings_o = aes_out / "yukino_software_aes_bindings.o"
    addresses_o = aes_out / "yukino_software_aes_addresses.o"
    recipe = aes_out / "software-aes.mk"
    recipe.write_text(
        f"include {target}/iokit/RELEASE/Makefile\n"
        ".PHONY: yukino-software-aes-cpp yukino-software-aes-asm\n"
        "yukino-software-aes-cpp:\n"
        f"\t$(CXX) $(CXXFLAGS) $(CFLAGS) $(CXXWARNFLAGS) $(INCFLAGS) -I{ROOT / 'application/xnu'} "
        f"-I{ROOT / 'application/include'} -I{source / 'osfmk'} -I{source / 'libkern'} "
        f"-I{source / 'bsd'} -I{source / 'iokit'} -I{source / 'EXTERNAL_HEADERS'} "
        f"-I{OUT / 'obj/bsd'} -I{target / 'iokit/RELEASE'} -Wno-error -fno-lto "
        f"-c {native_src} -o {native_obj}\n"
        f"\t$(CXX) $(CXXFLAGS) $(CFLAGS) $(CXXWARNFLAGS) $(INCFLAGS) -I{ROOT / 'application/xnu'} "
        f"-I{ROOT / 'application/include'} -I{source / 'osfmk'} -I{source / 'libkern'} "
        f"-I{source / 'bsd'} -I{source / 'iokit'} -I{source / 'EXTERNAL_HEADERS'} "
        f"-I{OUT / 'obj/bsd'} -I{target / 'iokit/RELEASE'} -Wno-error -fno-lto "
        f"-c {probe_src} -o {probe_obj}\n"
        "yukino-software-aes-asm:\n"
        f"\t$(CC) $(SFLAGS) $(INCFLAGS) -I{OUT / 'obj/bsd'} -I{target / 'iokit/RELEASE'} "
        f"-c {bindings_s} -o {bindings_o}\n"
        f"\t$(CC) $(SFLAGS) $(INCFLAGS) -I{OUT / 'obj/bsd'} -I{target / 'iokit/RELEASE'} "
        f"-c {addresses_s} -o {addresses_o}\n")
    run(["make", "-r", "-C", aes_out, "-f", recipe,
         *[key + "=" + str(value) for key, value in options.items()],
         "yukino-software-aes-cpp"], "software-aes-cpp")

    # NativeAES was copied from UniXNU's SoftwareAES component.  The object's
    # static initializer must not run during OSRuntimeInitializeCPP(); the
    # probe calls it after the CryptoAcceleratorFamily has loaded.
    objcopy = find_llvm_objcopy()
    native_late = aes_out / "NativeAES.late.o"
    run([objcopy, "--remove-section=__DATA,__mod_init_func",
         "--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp",
         str(native_obj), str(native_late)], "software-aes-late")

    fixture = json.loads((ROOT / "application/xnu/software-aes-24A446.json").read_text())
    if fixture["kernelcache_sha256"] != (
            "349c4692a6a85df0d396681f28d2d48dc04b95c6d60df0f94d84501e3d0c57e3"):
        raise ValueError("SoftwareAES ABI does not name the 24A446 kernelcache")
    slide = int(fixture["collection_slide"], 16)
    if slide != 0x1f000000000:
        raise ValueError("SoftwareAES collection slide changed; regenerate the ABI")
    slots = [(int(target_va, 16), int(diversity, 16))
             for target_va, diversity in fixture["slots"]]
    pure_target = int(fixture["pure_target"], 16)
    own = ("__ZN9NativeAES", "__ZNK9NativeAES")
    family = ("19IOCryptoAccelerator", "16IOAESAccelerator")

    raw = native_obj.read_bytes()
    segments, symbols = macho_object(raw)
    vtable = next(value for name, value, _kind in symbols if name == "__ZTV9NativeAES")
    vtable_section = next(section for segment in segments
                          for section in segment["sections"]
                          if section["va"] <= vtable < section["va"] + section["size"])
    relocation_map = {}
    for index in range(vtable_section["nreloc"]):
        address, bits = struct.unpack_from(
            "<II", raw, vtable_section["reloff"] + index * 8)
        reloc_type = bits >> 28
        # The production kernel is built with YUKINO_NO_APPLE_PAC and the
        # ptrauth codegen disabled, so its vtable entries are plain pointers
        # (type 0).  A PAC-enabled compiler emits type 11 instead; accept both.
        if not (bits >> 27 & 1 and bits >> 25 & 3 == 3 and
                reloc_type in (0, 11)):
            continue
        symbol_index = bits & 0xffffff
        word = struct.unpack_from(
            "<Q", raw, vtable_section["offset"] + address)[0]
        relocation_map[vtable_section["va"] + address] = (
            symbols[symbol_index][0], word, reloc_type)
    entries = [relocation_map.get(vtable + 16 + index * 8)
               for index in range(len(slots) + 1)]
    if not all(entries[:len(slots)]) or entries[len(slots)] is not None:
        raise ValueError("NativeAES vtable does not match the 24A446 AES ABI")
    bindings = {name: int(value, 16) + slide
                for name, value in fixture["bindings"].items()}
    pac_checked = 0
    for index, (name, word, reloc_type) in enumerate(entries[:len(slots)]):
        if reloc_type == 11:
            if not (word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and
                    (word >> 32) & 0xffff == slots[index][1]):
                raise ValueError(
                    f"NativeAES vtable slot {index} ({name}) diversity mismatch")
            pac_checked += 1
        if name.startswith(own):
            continue
        if any(token in name for token in family):
            if slots[index][0] == pure_target:
                raise ValueError(f"abstract original AES slot {index} is implemented")
            bindings.setdefault(name, slots[index][0] + slide)
    undefined = {name for name, _value, kind in symbols
                 if kind == 1 and any(token in name for token in family)}
    missing = undefined - set(bindings)
    if missing:
        raise ValueError(f"unbound original AES symbols: {sorted(missing)}")

    text = [".text", ".p2align 2"]
    addresses = [".text"]
    for name in sorted(bindings):
        value = bindings[name]
        if name.endswith("10gMetaClassE") or name.startswith("__ZTV"):
            addresses.append(f".globl {name}")
            addresses.append(f".set {name}, {value:#x}")
        else:
            text += [f".globl {name}", f"{name}:", " bti c", f" b {name}.original"]
            addresses += [f".globl {name}.original",
                          f".set {name}.original, {value:#x}"]
    bindings_s.write_text("\n".join(text) + "\n")
    addresses_s.write_text("\n".join(addresses) + "\n")
    run(["make", "-r", "-C", aes_out, "-f", recipe,
         *[key + "=" + str(value) for key, value in options.items()],
         "yukino-software-aes-asm"], "software-aes-asm")

    library = OUT / "sdk/usr/local/lib/kernel/libyukino_software_aes.a"
    library.parent.mkdir(parents=True, exist_ok=True)
    library.unlink(missing_ok=True)
    archive = ["xcrun", "ar"] if IS_DARWIN else ["ar"]
    run([*archive, "rcs", str(library), str(native_late), str(bindings_o),
         str(addresses_o), str(probe_obj)], "software-aes-archive")
    print(f"SoftwareAES: {len(bindings)} original bindings, "
          f"{len(slots)} vtable slots ({pac_checked} PAC-checked)", flush=True)


def build_kernel(source, jobs):
    target = OUT / "obj/RELEASE_ARM64_VMAPPLE"
    # doconf turns the files.* lists into per-component Makefiles and those are
    # cached with the build tree. A component list that gained entries would
    # otherwise be ignored, leaving the new objects out of the link.
    for stale in target.rglob("RELEASE/Makefile"):
        stale.unlink(missing_ok=True)
    options = core_options(source, jobs)
    # The 12377 link kept a lock_ticket_pv.o after the option that builds it was
    # turned off, and the console log never says whether that came from a stale
    # object or from doconf still emitting the file. Say both out loud; the build
    # log only shows the error window, so this is the only place it can be read.
    print(f"obj tree present: {target.exists()}, "
          f"objects: {len(list(target.rglob('*.o')))}, "
          f"lock_ticket_pv.o: {(target / 'osfmk/RELEASE/lock_ticket_pv.o').exists()}",
          flush=True)
    # Upstream build_all builds every kernel component and the final Mach-O.
    # config_all additionally packages the complete macOS KDK KPI/dSYM SDK;
    # that is a different product from this source-only core-kernel profile.
    # -k keeps make walking the other translation units after one fails. Without
    # it a build reports the first broken file only, and every fix costs a full
    # round trip to see the next one.
    try:
        run(["make", "-r", *MAKE_SYNC, "-C", target, "-f", source / "Makefile", f"-j{jobs}", "-k",
             *[key + "=" + str(value) for key, value in options.items()], "build_all"], "xnu-kernel")
    except Exception:
        for recipe in sorted(target.rglob("RELEASE/Makefile")):
            text = recipe.read_text(errors="replace")
            print(f"{recipe.relative_to(target)}: CONFIG_PV_TICKET={'CONFIG_PV_TICKET' in text}", flush=True)
        for listing in sorted(target.rglob("*.filelist")):
            if "lock_ticket_pv" in listing.read_text(errors="replace"):
                print(f"{listing.relative_to(target)}: lists lock_ticket_pv", flush=True)
        raise
    # 8796 left kernel.release.<mach> behind; the 12377 rules stop at the linked
    # image under a different name, so look for what the build actually wrote
    # instead of pinning one spelling. Intermediates (.unstripped, .noctf, .dSYM)
    # are not the image the packer wants.
    def finished_image(name):
        return [path for path in sorted(target.glob(name))
                if path.is_file() and ".dSYM" not in path.name and ".unstripped" not in path.name]

    candidates = finished_image("kernel.release.*") or finished_image("mach.release.*")
    if not candidates:
        listing = ", ".join(path.name for path in sorted(target.glob("*.release.*"))[:20])
        raise ValueError(f"the kernel build finished but wrote no Mach-O to {target}: {listing or 'nothing'}")
    kernel = candidates[0]
    print(f"kernel image: {kernel.name}", flush=True)
    nm = "nm" if IS_DARWIN else str(TOOLS / "bin/arm64-apple-darwin22-nm")
    undefined = subprocess.check_output([nm, "-u", str(kernel)], text=True)
    if undefined.strip():
        raise ValueError("linked XNU still has undefined symbols")
    return kernel


def finish(kernel, manifest, fingerprint):
    if build_fingerprint()!=fingerprint:
        raise ValueError('source changed during the build; rerun before publishing artifacts')
    checker = OUT / "check-xnu"
    host_cc = os.environ.get("HOST_CC", "cc")
    run([host_cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=address,undefined",
         "-I" + str(ROOT / "application/include"), ROOT / "build/check-xnu.c",
         ROOT / "application/xnu/macho.c", ROOT / "application/memory/ranges.c",
         "-o", checker], "check-xnu-build")
    inspection = subprocess.run([str(checker), str(kernel)], env=environment(), capture_output=True, text=True)
    (OUT / "logs/loader-inspect.log").write_text(inspection.stdout + inspection.stderr)
    if inspection.returncode:
        # The log is the only place the inspector names the load command or
        # segment it refused; carry it into the failure instead of a file the
        # runner discards.
        detail = (inspection.stdout + inspection.stderr).strip()
        print("--- production lk Mach-O inspector ---", file=sys.stderr)
        print(inspection.stdout, file=sys.stderr)
        print(inspection.stderr, file=sys.stderr)
        print("--- end production lk Mach-O inspector ---", file=sys.stderr)
        raise ValueError("source-only XNU does not pass the production lk Mach-O inspector: "
                         + (detail[-1200:] or "no diagnostic from the inspector"))
    layout = json.loads(inspection.stdout)
    output = OUT / "kernel"
    shutil.copy2(kernel, output.with_suffix(".part"))
    output.with_suffix(".part").replace(output)
    run([sys.executable, ROOT / "build/pack-xnu.py", "--kernel", output, "--output", OUT / "payload.bin",
         "--report", OUT / "payload.json"], "pack-xnu")
    patches = patch_series()
    compiler = (subprocess.check_output(
        ["xcrun", "--find", "clang"], text=True).strip() if IS_DARWIN
        else str(LLVM / "clang"))
    compiler_version = subprocess.check_output(
        [compiler, "--version"], text=True).splitlines()[0]
    receipt = {"success": True, "profile": manifest["profile"], "loader_inspection": layout,
               "arch": PINNED_ARCH, "lto": LTO_BUILD,
               "xnu_source": json.loads(SOURCE_MANIFEST.read_text()),
               "manifest_sha256": digest(MANIFEST),
               "build_fingerprint": fingerprint,
               "bootstrap_sources": {str(path.relative_to(ROOT)): digest(path) for path in bootstrap_sources()},
               "device_config": str(selected_device().relative_to(ROOT)),
               "patches": {str(path.relative_to(ROOT)): digest(path) for path in patches},
               "provider_patches": {str(path.relative_to(ROOT)): digest(path)
                                    for path in pthread_patches() + crypto_patches() + hfs_patches() + hid_patches()},
               "compiler": compiler_version,
               "undefined_symbols": [], "hardware_boot_verified": False, "ios_boot_verified": False,
               "artifacts": {str(path.relative_to(OUT)): {"size": path.stat().st_size, "sha256": digest(path)}
                             for path in (output, OUT / "payload.bin")}}
    (OUT / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(f"source-only XNU ({PINNED_ARCH}, lto={LTO_BUILD}): {output}")
    print("Mach-O inspection and payload packaging passed; hardware boot is not verified.")


def main():
    global DEVICE_CONFIG, OUT
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", choices=("tools", "headers", "kernel", "reference"))
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 1, 12))
    parser.add_argument("--device-config", type=Path, default=DEVICE_CONFIG,
                        help="device.mk selecting native sources and overlays; auto-selects only if exactly one native product exists")
    parser.add_argument("--out", type=Path, help="isolated build output directory under out/")
    args = parser.parse_args()
    DEVICE_CONFIG = (args.device_config or selected_device()).resolve()
    if args.stage != "tools":
        native_configuration(str(DEVICE_CONFIG))
    OUT = (args.out or ROOT / "out" / DEVICE_CONFIG.parent.name / "xnu/linux").resolve()
    if not OUT.is_relative_to(ROOT / "out") or OUT == ROOT / "out":
        parser.error("--out must be a product build directory under out/")
    patch_series()  # Reject unsupported configuration before downloading or building.
    if not 1 <= args.jobs <= 128:
        parser.error("--jobs must be between 1 and 128")
    if any(character.isspace() for character in str(ROOT)):
        parser.error("XNU's upstream makefiles require a workspace path without whitespace")
    OUT.mkdir(parents=True, exist_ok=True)
    TOOLS.mkdir(parents=True, exist_ok=True)
    with (TOOLS / ".lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if args.stage == "kernel":
            (OUT / "build.json").write_text(json.dumps({"success": False, "stage": args.stage,
                                                       "hardware_boot_verified": False}) + "\n")
        manifest = json.loads(MANIFEST.read_text())
        bootstrap(manifest, args.jobs)
        if args.stage == "tools":
            return
        fingerprint = build_fingerprint()
        source = prepare_source()
        stage_pthread(source, manifest)
        stage_crypto(source, manifest)
        stage_hfs(source, manifest)
        stage_hid(source, manifest)
        stage_sdk(manifest)
        install = TOOLS / "bin/install"
        install.unlink(missing_ok=True)
        install.symlink_to(OUT / "obj/SETUP/installfile/installfile")
        make(source, args.jobs, "exporthdrs")
        if args.stage in ("kernel", "reference"):
            build_firehose(source, args.jobs, manifest)
            build_software_aes(source, args.jobs, manifest)
            kernel = build_kernel(source, args.jobs)
            if args.stage == "reference":
                # Symbol-bearing comparison kernel for XnuPrelink: not booted, not
                # packed, so it skips the loader inspection.
                #
                # build_all writes the image, keeps every symbol in the
                # ".unstripped" sibling and then strips the shipped copy down to
                # the globals (1,149 symbols here). XnuPrelink names functions
                # through the reference's symbol table, so hand it the unstripped
                # image when the build kept one: with the stripped copy the
                # matcher reported "reference symbol anchors: 0" and the whole
                # comparison kernel contributed nothing but 104 order anchors.
                unstripped = [path for path in sorted(kernel.parent.glob(kernel.name + "*.unstripped"))
                              if path.is_file()]
                source_image = unstripped[0] if unstripped else kernel
                output = OUT / "reference-kernel"
                shutil.copy2(source_image, output)
                receipt = {"success": True, "kind": "reference",
                           "arch": PINNED_ARCH, "lto": LTO_BUILD,
                           "source_image": source_image.name,
                           "manifest_sha256": digest(MANIFEST),
                           "build_fingerprint": fingerprint,
                           "sha256": digest(output), "size": output.stat().st_size}
                (OUT / "reference.json").write_text(json.dumps(receipt, indent=2) + "\n")
                print(f"reference kernel: {output} (from {source_image.name})")
            else:
                finish(kernel, manifest, fingerprint)


def dump_generated_headers():
    """Print the DriverKit headers the build generated from the .iig sources.

    These exist only after a build, so a failure inside one of them cannot be
    reasoned about from the source tree at all -- the file has to be shown.
    """
    if not OUT.exists():
        return
    for path in sorted(OUT.rglob("IOUserServer*.h")):
        print(f"--- generated {path.relative_to(OUT)} ({path.stat().st_size} bytes) ---", file=sys.stderr)
        print("\n".join(path.read_text(errors="replace").splitlines()[:400]), file=sys.stderr)
    # A link failure is not an "error:" line, so the excerpt never carries the
    # undefined list. Say which objects the link was actually given instead.
    lists = sorted(OUT.rglob("link.filelist"))
    for path in lists:
        entries = [line.strip() for line in path.read_text(errors="replace").splitlines() if line.strip()]
        names = {Path(entry).name for entry in entries}
        print(f"--- {path.relative_to(OUT)}: {len(entries)} objects ---", file=sys.stderr)
        for probe in ("cswitch.o", "start.o", "machine_routines_asm.o", "locore.o", "pinst.o", "lowmem_vectors.o"):
            print(f"    {probe}: {'present' if probe in names else 'MISSING'}", file=sys.stderr)
    log = OUT / "logs/xnu-kernel.log"
    if log.exists():
        undefined = [line for line in log.read_text(errors="replace").splitlines()
                     if line.strip().startswith('"_') and "referenced from" not in line]
        print(f"--- undefined symbols ({len(undefined)}) ---", file=sys.stderr)
        print("\n".join(undefined[:80]), file=sys.stderr)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, RuntimeError, OSError) as error:
        # Say what failed first: the dumps below can be long and GitHub's log
        # view has been seen to swallow the exit message behind them.
        print(f"FAILED: {error}", file=sys.stderr, flush=True)
        try:
            (OUT / "failure.txt").write_text(f"{error}\n")
        except OSError:
            pass
        dump_generated_headers()
        sys.exit(str(error))
