#!/usr/bin/env python3
"""Linux-native cross compiler for the experimental source-only ARM64 profile."""
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]


def target(raw, root=ROOT):
    """Match the triple to the -arch the XNU makefiles pass.

    makedefs/MakeInc.def upgrades "arm64" to "arm64e" for the kernel unless
    ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG is pre-set, so the arch of a build
    arrives as -arch and not through this wrapper. A triple that disagrees with
    it makes clang reject the command line instead of producing the object.

    The OS half comes from the deployment flag makedefs picked: PLATFORM=MacOSX
    emits -mmacosx-version-min and an embedded platform emits -miphoneos-version-
    min. Naming the version in the triple as well makes clang see two targets
    and reject the command line under -Werror, so the iOS triple carries no
    version of its own.
    """
    triple = "arm64"
    if "-arch" in raw:
        index = raw.index("-arch") + 1
        if index < len(raw) and raw[index] in ("arm64", "arm64e"):
            triple = raw[index]
    if any(arg.startswith("-miphoneos-version-min") for arg in raw):
        return f"--target={triple}-apple-ios"
    return f"--target={triple}-apple-macos13.5"


def arguments(args, root=ROOT):
    # Flags Apple's clang accepts and upstream rejects. -mno-implicit-sme arrives
    # from the 12377 makedefs; there is no SME anywhere in this port and the
    # wrapper already disables FP/SIMD for the bootstrap sources.
    upstream_unknown = ("-mno-implicit-sme",)
    result = [arg for arg in args
              if arg != "-enable-trivial-auto-var-init-zero-knowing-it-will-be-removed-from-clang"
              and arg not in upstream_unknown]
    # Upstream clang implements the arm64e target but not Apple's
    # __builtin_ptrauth_* family, so xnu's Apple PAC code cannot compile here.
    # Keep the object arm64e and let the patch compile that code out; a Darwin
    # host has the real builtins and must not take this path.
    if sys.platform != "darwin" and "-arch" in result:
        index = result.index("-arch") + 1
        if index < len(result) and result[index] == "arm64e":
            result.append("-DYUKINO_NO_APPLE_PAC=1")
    if not any(flag in result for flag in ("-c", "-E", "-S", "-fsyntax-only")):
        result += ["--ld-path=" + str(root / "build/tools/xnu-linux/bin/arm64-apple-darwin22-ld")]
    # Bootstrap hardware/console helpers can run before SIMD ownership and
    # normal exception handling are established. Ordinary structure copies
    # must not silently become FP/NEON instructions or unaligned wide accesses.
    sources = [Path(arg) for arg in args if arg.endswith(".c")]
    if any("/libkern/yukino/" in str(path) or
           ("/osfmk/arm64/" in str(path) and path.name.startswith("yukino_")) for path in sources):
        result += ["-mgeneral-regs-only", "-mstrict-align"]
    # LLVM otherwise lowers Mach-O global destructors to userspace __cxa_atexit.
    # The kernel uses its own __mod_term_func lifecycle, including kext unload.
    if any(arg.endswith((".cpp", ".cc", ".cxx")) for arg in result):
        result += ["-mllvm", "-disable-atexit-based-global-dtor-lowering"]
    return [target(result), "-DYUKINO_EXPERIMENTAL_CLANG=1",
            "-include", str(root / "build/linux/compiler-compat.h"), *result]


if __name__ == "__main__":
    cc = ROOT / "build/tools/llvm/usr/lib/llvm-18/bin/clang"
    os.execv(str(cc), [str(cc), *arguments(sys.argv[1:])])
