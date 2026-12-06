#!/usr/bin/env python3
"""Build pinned Linux APFS readers and HFS+ image tools without host installation."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent.parent
PREFIX = ROOT / 'build/tools/ios-root'
BUILD = ROOT / 'out/ios-tools'
spec = importlib.util.spec_from_file_location('fetch', ROOT / 'build/xnu-linux.py')
fetch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetch)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', type=int, default=8)
    parser.add_argument('--hfsprogs', default=None,
                        help='directory holding native mkfs.hfsplus/fsck.hfsplus; '
                             'defaults to the pinned amd64 copy')
    parser.add_argument('--cmake', default=None,
                        help='cmake binary; defaults to the pinned amd64 copy, '
                             'which only runs on an amd64 host')
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    manifest = json.loads((ROOT / 'build/ios-tools.json').read_text())
    PREFIX.mkdir(parents=True, exist_ok=True)
    BUILD.mkdir(parents=True, exist_ok=True)
    def package(pin):
        return fetch.fetch_file('https://archive.ubuntu.com/ubuntu/'+pin['path'], pin['sha256'])
    with ThreadPoolExecutor(max_workers=4) as workers:
        archives = list(workers.map(package, manifest['packages']))
    for archive in archives:
        subprocess.run(['dpkg-deb', '-x', str(archive), str(PREFIX)], check=True)
    sources = {name: fetch.fetch_source(pin) for name, pin in manifest['sources'].items()}
    # The pinned cmake is an amd64 package. On an amd64 host that is exactly
    # what the manifest pins; on an arm64 host the binary cannot exec at all
    # (no amd64 loader), so an explicitly requested host cmake is used instead
    # and the tool version is reported in the receipt. The *sources* stay
    # pinned either way, so the produced tools are the same code.
    def runs(path, *probe):
        try:
            return subprocess.run([str(path), *probe], capture_output=True,
                                  timeout=60).returncode == 0
        except (OSError, subprocess.SubprocessError):
            return False

    cmake = Path(args.cmake) if args.cmake else PREFIX / 'usr/bin/cmake'
    if not args.cmake and not runs(cmake, '--version'):
        host = shutil.which('cmake')
        if not host:
            raise ValueError('pinned cmake does not run on this host and no '
                             'host cmake is installed (apt install cmake g++)')
        print('pinned cmake does not run here; using '+host, flush=True)
        cmake = Path(host)
    env = os.environ.copy()
    env['LD_LIBRARY_PATH'] = str(PREFIX / 'usr/lib/x86_64-linux-gnu')+':'+env.get('LD_LIBRARY_PATH', '')
    env['TMPDIR'] = str(BUILD)
    apfs = BUILD / 'apfs-source'
    if not apfs.exists():
        shutil.copytree(sources['apfs'], apfs, ignore=shutil.ignore_patterns('.git'))
        shutil.copytree(sources['lzfse'], apfs / '3rdparty/lzfse', dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns('.git'))
    hfs = BUILD / 'hfsplus-source'
    shutil.copytree(sources['hfsplus'], hfs, dirs_exist_ok=True, ignore=shutil.ignore_patterns('.git'))
    for patch in sorted((ROOT / 'platform/common/xnu/libdmg-hfsplus/7ac55ec').glob('*.patch')):
        subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i', str(patch)], cwd=hfs, check=True)
    for name, source, target in [('apfs', apfs, 'apfs-fuse'), ('hfsplus', hfs, 'hfsplus')]:
        obj = BUILD / (name+'-obj')
        flags = ['-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_POLICY_VERSION_MINIMUM=3.5',
                 '-DCMAKE_EXE_LINKER_FLAGS=-L'+str(PREFIX / 'usr/lib/x86_64-linux-gnu')]
        if name == 'apfs':
            flags += ['-DCMAKE_C_FLAGS=-I'+str(PREFIX / 'usr/include'),
                      '-DCMAKE_CXX_FLAGS=-I'+str(PREFIX / 'usr/include')]
        with (BUILD / (name+'.log')).open('wb') as log:
            subprocess.run([str(cmake), '-S', str(source), '-B', str(obj), *flags], env=env,
                           stdout=log, stderr=subprocess.STDOUT, check=True)
            subprocess.run([str(cmake), '--build', str(obj), '--target', target, '-j', str(args.jobs)], env=env,
                           stdout=log, stderr=subprocess.STDOUT, check=True)
        print(name+': built', flush=True)
    (PREFIX / 'bin').mkdir(exist_ok=True)
    subprocess.run(['cc', '-O2', '-I'+str(sources['lzfse']/'src'),
                    str(sources['lzfse']/'src/lzfse_main.c'), str(BUILD/'apfs-obj/liblzfse.a'),
                    '-o', str(PREFIX/'bin/lzfse')], env=env, check=True)
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-I'+str(hfs/'includes'),
                    str(ROOT/'build/hfs-image.c'), str(BUILD/'hfsplus-obj/hfs/libhfs.a'),
                    str(BUILD/'hfsplus-obj/common/libcommon.a'), '-lz', '-o', str(PREFIX/'bin/hfs-image')],
                   env=env, check=True)
    subprocess.run(['cc','-O2','-Wall','-Wextra','-Werror','-I'+str(hfs/'includes'),
                    str(ROOT/'build/hfs-read.c'),str(BUILD/'hfsplus-obj/hfs/libhfs.a'),
                    str(BUILD/'hfsplus-obj/common/libcommon.a'),'-lz','-o',str(PREFIX/'bin/hfs-read')],env=env,check=True)
    # mkfs/fsck come from the pinned amd64 hfsprogs package, which cannot exec
    # on an arm64 host. --hfsprogs points at a native build instead; the HFS+
    # image format is the same, and the receipt records which pair was used.
    # Some cmake versions emit the executable without its x bits; the image
    # builder tests -x and would rebuild forever.
    for path in (BUILD / 'apfs-obj/apfs-fuse', BUILD / 'hfsplus-obj/hfs/hfsplus'):
        if path.is_file():
            path.chmod(0o755)
    hfsprogs = Path(args.hfsprogs) if args.hfsprogs else PREFIX / 'sbin'
    if not args.hfsprogs and not runs(hfsprogs / 'mkfs.hfsplus', '-h'):
        host = shutil.which('mkfs.hfsplus')
        if not host:
            raise ValueError('pinned mkfs.hfsplus does not run on this host and '
                             'no native copy is installed (apt install hfsprogs)')
        print('pinned mkfs.hfsplus does not run here; using '+host, flush=True)
        hfsprogs = Path(host).parent
    for name, path in [('apfs-fuse', BUILD / 'apfs-obj/apfs-fuse'),
                       ('hfsplus', BUILD / 'hfsplus-obj/hfs/hfsplus'),
                       ('mkfs.hfsplus', hfsprogs / 'mkfs.hfsplus'),
                       ('fsck.hfsplus', hfsprogs / 'fsck.hfsplus')]:
        if not path.is_file() and not path.is_symlink():
            raise ValueError('missing HFS tool: '+str(path))
        target = PREFIX / 'bin' / name
        target.unlink(missing_ok=True)
        target.symlink_to(path)
    inputs = [ROOT/'build/ios-tools.json', Path(__file__).resolve(), ROOT/'build/hfs-image.c',ROOT/'build/hfs-read.c']
    inputs += sorted((ROOT/'platform/common/xnu/libdmg-hfsplus/7ac55ec').glob('*.patch'))
    (PREFIX / 'receipt.json').write_text(json.dumps({
        'inputs': {str(path.relative_to(ROOT)): fetch.digest(path) for path in inputs},
        'host_packages_installed': False,
        'cmake': str(cmake),
        'hfsprogs': str(hfsprogs)}, indent=2)+'\n')


if __name__ == '__main__':
    main()
