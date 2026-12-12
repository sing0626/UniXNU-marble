#!/usr/bin/env python3
"""Incrementally rebuild the last known-bootable iOS 18 marble kernel with upstream Adreno740 ABI v2."""
import json
import os
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

from build_ios18_arm64e import DEVICE, PROFILE, release
from build_ios18_gpu import accelerator_abi, sha

OLD_PREFIX = '/Volumes/Extra/https-github-com-oosexgang-hackios-xnu'
NEW_PREFIX = str(DEVICE.parents[1])
LLVM = Path('/opt/homebrew/opt/llvm/bin')


def rewrite_path(value: str) -> str:
    return value.replace(OLD_PREFIX, NEW_PREFIX)


def compile_from_record(record_path: Path, source: Path, obj: Path, extra_flags: list[str], env: dict, log):
    record = json.loads(record_path.read_text().strip().rstrip(','))
    directory = rewrite_path(record['directory'])
    rec_file = record['file']
    command = []
    args = iter(record['arguments'])
    for arg in args:
        if arg == rec_file:
            command.append(str(source))
        elif arg in ('-o', '-MF', '-MT', '-MJ'):
            next(args)
            if arg == '-o':
                command += ['-o', str(obj)]
        elif arg != '-flto' and not arg.startswith('-O'):
            command.append(rewrite_path(arg))
    command += extra_flags
    subprocess.run(command, cwd=directory, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)


def main():
    out = DEVICE.parents[1] / 'outputs/UniXNU_marble/ios18-port/native-metal/kernel'
    out.mkdir(parents=True, exist_ok=True)
    base = DEVICE.parents[1] / 'outputs/UniXNU_marble/ios18-port/power-v62-ios18/build'
    bt_kernel_dir = DEVICE.parents[1] / 'outputs/UniXNU_marble/ios18-port/power-v62-ios18/bluetooth-22H384/connection-timing-kernel'
    tree = base / 'tree'
    boot_dir = tree / 'build/marble-boot'
    gpu_dir = tree / 'build/marble-gpu'

    for name in ('ipsw', 'stack', 'XnuPrelink', 'tree', 'xnu'):
        link = out / name
        target = (base / name).resolve()
        if link.is_symlink() or link.exists():
            if link.resolve() != target:
                link.unlink()
                link.symlink_to(target)
        else:
            link.symlink_to(target)

    dev_records = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    c_rec = dev_records / 'bsd/DEVELOPMENT/kern_exec.o.json'
    cxx_rec = dev_records / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    env = dict(os.environ, UNIXNU_XNU_ARCH='arm64e', UNIXNU_IOS_VERSION='18.0',
               PATH=os.pathsep.join([str(Path(sys.executable).parent),
                                     '/opt/homebrew/opt/llvm/bin', '/opt/homebrew/opt/lld/bin',
                                     os.environ['PATH']]))

    adreno_src = DEVICE / 'ios18/sources/Adreno740'
    adreno_metal_src = DEVICE / 'ios18/sources/AdrenoMetal'
    gop_src = DEVICE / 'ios18/sources/GopFramebuffer'
    smmu_src = DEVICE / 'ios18/sources/ArmSmmu4K'
    pm4_src = DEVICE / 'ios18/sources/AdrenoPM4'
    fw_src = DEVICE / 'ios18/sources/AdrenoFirmware'

    gpu_out = out / 'marble-gpu'
    gpu_out.mkdir(exist_ok=True)
    shutil.copyfile(adreno_metal_src / 'OriginalAcceleratorABI.h', gpu_out / 'OriginalAcceleratorABI.h')
    accelerator_cpp = gpu_out / 'NativeAdrenoAccelerator.cpp'
    accelerator_cpp.write_text((adreno_src / 'NativeAdrenoAccelerator.cpp').read_text().replace(
        '#include "../AdrenoMetal/OriginalAcceleratorABI.h"', '#include "OriginalAcceleratorABI.h"'))

    gpu_includes = [
        tree / '.cache/xnu-work/osfmk',
        DEVICE / 'package',
        gpu_out,
        adreno_src,
        adreno_metal_src,
        gop_src,
        smmu_src,
        pm4_src,
        fw_src,
    ]
    base_gpu_flags = [
        '-O2', '-g', '-fno-sanitize=signed-integer-overflow', '-DMARBLE_IOS18_GPU=1',
        '-Wno-error', '-Wno-c99-designator', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-missing-include-dirs', '-Wno-unused-parameter', '-Wno-overloaded-virtual',
    ]
    for inc in gpu_includes:
        base_gpu_flags += ['-I', str(inc)]

    gpu_sources = [
        DEVICE / 'package/MarbleAdreno.cpp',
        DEVICE / 'package/MarbleGpu.cpp',
        *[adreno_src / ('NativeAdreno' + name + '.cpp') for name in (
            'Memory', 'Pool', 'Cpu', 'SmmuMemory', 'SmmuContext', 'Vm', 'GpuContext',
            'Ring', 'CpInit', 'Pwrup', 'Preempt', 'Submit', 'UserClient', 'Publish',
            'Timer', 'KernelTime',
        )],
        accelerator_cpp,
    ]

    updated_gpu_objs = []
    with (gpu_out / 'compile.log').open('w') as log:
        for src in gpu_sources:
            obj = gpu_out / (src.stem + '.o')
            print('GPU:', src.name, flush=True)
            rec = c_rec if src.suffix == '.c' else cxx_rec
            compile_from_record(rec, src, obj, base_gpu_flags, env, log)
            if src.name == 'NativeAdrenoAccelerator.cpp':
                updated_gpu_objs += accelerator_abi(out, obj, gpu_out)
                late = obj.with_suffix('.late.o')
                subprocess.run([LLVM / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                                '--globalize-symbol=__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp',
                                obj, late], check=True)
                obj = late
            updated_gpu_objs.append(obj)

    # Carry forward the exact bluetooth connection-timing boot objects from the last known-good kernel,
    # and recompile optimized marble-boot sources from the current tree.
    bt_objs = [bt_kernel_dir / name for name in (
        'MarbleBluetooth.o', 'MarbleBluetoothFirmware.o',
        'qbt_transport.o', 'qbt_core.o', 'qbt_linux.o',
    )]
    for obj in bt_objs:
        if not obj.is_file():
            raise RuntimeError(f'Missing baseline object: {obj}')

    boot_out = out / 'marble-boot'
    boot_out.mkdir(exist_ok=True)
    boot_flags = [
        '-O2', '-g', '-fno-sanitize=signed-integer-overflow', '-DMARBLE_IOS18_GPU=1',
        '-UDEVELOPMENT', '-UDEBUG', '-USCHED_HYGIENE_DEBUG', '-DRELEASE=1',
        '-Wno-error', '-Wno-c99-designator', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-missing-include-dirs', '-Wno-unused-parameter', '-Wno-overloaded-virtual',
        '-Wno-missing-prototypes', '-Wno-cast-align', '-Wno-atomic-implicit-seq-cst',
        '-I', str(boot_dir),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
        '-I', str(DEVICE / 'package'),
        '-I', str(DEVICE / 'package/MarblePkg/Include'),
        '-I', str(DEVICE / 'ios18/source/package/UniXNUPkg/Include'),
    ]
    boot_sources = [
        DEVICE / 'package/MarbleSystemOS.c',
        DEVICE / 'package/MarbleMetal.c',
        DEVICE / 'package/MarbleAppPublication.c',
        DEVICE / 'package/MarbleUiPolicy.c',
        DEVICE / 'package/MarbleScanout.cpp',
        DEVICE / 'package/MarbleBacklight.cpp',
        DEVICE / 'package/MarbleUsb.cpp',
        DEVICE / 'package/KeyStoreEvents.cpp',
        DEVICE / 'package/RootWatchdogPolicy.c',
        DEVICE / 'ios18/sources/GopFramebuffer/NativeLegacyDisplay.cpp',
    ]
    late_boot_sources = {'MarbleBacklight.cpp', 'MarbleUsb.cpp', 'NativeLegacyDisplay.cpp'}
    updated_boot_objs = list(bt_objs)
    with (boot_out / 'compile.log').open('w') as log:
        for src in boot_sources:
            obj = boot_out / (src.stem + '.o')
            print('BOOT:', src.name, flush=True)
            rec = c_rec if src.suffix == '.c' else cxx_rec
            compile_from_record(rec, src, obj, boot_flags, env, log)
            if src.name in late_boot_sources:
                late = obj.with_suffix('.late.o')
                subprocess.run([LLVM / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                                '--globalize-symbol=__GLOBAL__sub_I_' + src.name,
                                obj, late], check=True)
                obj = late
            updated_boot_objs.append(obj)

    gpu_archive = gpu_dir / 'libMarbleGpu.a'
    gpu_backup = out / 'base-libMarbleGpu.a'
    boot_archive = boot_dir / 'libMarbleBoot.a'
    boot_backup = out / 'base-libMarbleBoot.a'
    shutil.copy2(gpu_archive, gpu_backup)
    shutil.copy2(boot_archive, boot_backup)
    try:
        subprocess.run(['xcrun', 'ar', 'r', gpu_archive, *updated_gpu_objs], check=True)
        subprocess.run(['xcrun', 'ar', 'r', boot_archive, *updated_boot_objs], check=True)
        release(tree, out, env, tomllib.loads(PROFILE.read_text()))
    finally:
        shutil.copy2(gpu_backup, gpu_archive)
        shutil.copy2(boot_backup, boot_archive)
        gpu_backup.unlink(missing_ok=True)
        boot_backup.unlink(missing_ok=True)

    subprocess.run([sys.executable, DEVICE / 'scripts/build_ios18_arm64e.py', 'prelink', '--output', out],
                   env=env, check=True)
    fileset = out / 'kernel.fileset.macho'
    manifest = {
        'kernel': str(fileset),
        'kernel_sha256': sha(fileset),
        'native_sha256': sha(out / 'kernel.native.macho'),
        'adreno740_upstream': 'fabdf173f4de125f4e5d09c961539658694e95f6',
        'baseline': 'rootstage-bluetooth-connection-timing',
    }
    (out / 'kernel-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
