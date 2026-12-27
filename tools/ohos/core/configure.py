#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CACHE = Path(os.environ['XDG_CACHE_HOME'])
CORE = CACHE / 'eglantine-1.1.0-core'
BUILD_DIRECTORY = runpy.run_path(str(HERE / 'run.py'))['build_directory']


def build_targets(cmake, jobs, build, nce):
    probes = ('ohos_mapping_test', 'ohos_nce_test') if nce else ()
    for target in ('ohos_metadata_test', 'ohos_boot_test', 'eglantine_core', *probes, 'tests'):
        subprocess.run([cmake, '--build', build, '--target', target, '-j', str(jobs)], check=True)
        name = 'libeglantine_core.so' if target == 'eglantine_core' else target
        binary = build / 'bin' / name
        subprocess.run(['binary-sign-tool', 'display-sign', '-inFile', binary], check=True, timeout=120)
        elf = subprocess.check_output(['llvm-readelf', '-h', '-d', '-S', '--wide', binary], text=True)
        if 'AArch64' not in elf or '.codesign' not in elf or 'TEXTREL' in elf:
            raise SystemExit(f'Invalid native ELF: {binary}')
        for line in elf.splitlines():
            if '(NEEDED)' in line or '(RUNPATH)' in line or '(RPATH)' in line:
                print(line, flush=True)
                if str(CACHE) in line or str(ROOT) in line:
                    raise SystemExit(f'Build path leaked into runtime dependencies: {name}')
        with binary.open('rb') as stream:
            print('SHA256', hashlib.file_digest(stream, 'sha256').hexdigest(), binary, flush=True)


def main():
    parser = argparse.ArgumentParser(description='Configure the Eglantine ARM64 core offline')
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--check', action='store_true', help='Check inputs only')
    action.add_argument('--build', action='store_true', help='Build and inspect native targets')
    parser.add_argument('-j', '--jobs', type=int, default=2, choices=range(1, 9))
    parser.add_argument('--no-pch', action='store_true', help='Disable target precompiled headers')
    parser.add_argument('--nce', action='store_true', help='Build the optional ARM64 native execution backend')
    parser.add_argument('--build-name', type=BUILD_DIRECTORY, default='build', help='Use a separate build-NAME directory')
    parser.add_argument('--cmake', type=Path, default=CACHE / 'eglantine-cmake/bin/cmake')
    parser.add_argument('--compiler-dir', type=Path, default=CACHE / 'eglantine-stdlib/bin')
    parser.add_argument('--ffmpeg', type=Path, default=CACHE / 'eglantine-ffmpeg/prefix')
    args = parser.parse_args()
    build = args.build_name
    if platform.system() != 'HarmonyOS' or platform.machine() != 'aarch64':
        parser.error('Expected native ARM64 HarmonyOS')
    pin = json.loads((ROOT / 'tpr/ohos/core/sources.json').read_text())['openssl']
    ssl = CORE / ('ssl-' + pin['sha256'][:16]) / 'prefix'
    validator = CACHE / 'eglantine-shaders/tool/StandAlone/glslangValidator'
    tools = [args.cmake, args.compiler_dir / 'clang', args.compiler_dir / 'clang++', validator]
    files = [ssl / 'include/openssl/ssl.h', ssl / 'lib/libssl.a', ssl / 'lib/libcrypto.a',
             args.ffmpeg / 'include/libavcodec/avcodec.h']
    if args.compiler_dir == CACHE / 'eglantine-stdlib/bin':
        files.extend(CACHE / 'eglantine-stdlib/install/lib' / lib
                     for lib in ('libc++.a', 'libc++experimental.a'))
    files.extend(args.ffmpeg / 'lib' / f'lib{lib}.a' for lib in
                 ('avcodec', 'avfilter', 'avutil', 'swscale', 'dav1d'))
    missing = [str(p) for p in tools if not p.is_file() or not os.access(p, os.X_OK)]
    missing.extend(str(p) for p in files if not p.is_file())
    missing.extend(name for name in ('llvm-ar', 'llvm-ranlib', 'ninja', 'llvm-readelf', 'llvm-objcopy',
                                      'binary-sign-tool') if not shutil.which(name))
    if missing:
        raise SystemExit('Missing native inputs:\n' + '\n'.join(missing))
    version = subprocess.check_output([args.cmake, '--version'], text=True).splitlines()[0]
    if tuple(map(int, version.split()[2].split('.')[:2])) < (3, 31):
        raise SystemExit(f'Expected native CMake 3.31 or newer, found {version}')
    if args.check:
        print(version, 'and native library inputs located')
        return
    inputs = runpy.run_path(str(HERE / 'prepare.py'))['configure_inputs'](CORE)
    settings = {
        'CMAKE_BUILD_TYPE': 'Release',
        'CMAKE_C_FLAGS:STRING': os.environ.get('CFLAGS', ''),
        'CMAKE_C_FLAGS_RELEASE': '-O1 -DNDEBUG', 'CMAKE_CXX_FLAGS_RELEASE': '-O1 -DNDEBUG',
        'CMAKE_EXPORT_COMPILE_COMMANDS': 'ON',
        'CMAKE_CXX_SCAN_FOR_MODULES': 'OFF', 'GLSLANGVALIDATOR': validator,
        'CMAKE_C_COMPILER': tools[1], 'CMAKE_CXX_COMPILER': tools[2], 'CMAKE_ASM_COMPILER': tools[1],
        'CMAKE_AR': shutil.which('llvm-ar'), 'CMAKE_RANLIB': shutil.which('llvm-ranlib'),
        'CMAKE_POSITION_INDEPENDENT_CODE': 'ON', 'FFMPEG_DIR': args.ffmpeg,
        'OpenSSL_FORCE_SYSTEM': 'ON', 'OPENSSL_ROOT_DIR': ssl, 'OPENSSL_USE_STATIC_LIBS': 'ON',
        'OPENSSL_INCLUDE_DIR': ssl / 'include', 'OPENSSL_SSL_LIBRARY': ssl / 'lib/libssl.a',
        'OPENSSL_CRYPTO_LIBRARY': ssl / 'lib/libcrypto.a', 'YUZU_TESTS': 'ON',
        'BUILD_TESTING': 'ON', 'EGLANTINE_USE_SDL3': 'OFF',
        'EGLANTINE_OHOS_NCE': 'ON' if args.nce else 'OFF',
        'EGLANTINE_OHOS_PCH': 'OFF' if args.no_pch else 'ON',
        'OPUS_MAY_HAVE_NEON': 'OFF', 'OPUS_PRESUME_NEON': 'ON',
    }
    for option in ('ENABLE_QT', 'YUZU_CMD', 'YUZU_ROOM', 'ENABLE_MCP_SERVER', 'ENABLE_CUBEB',
                   'ENABLE_LIBUSB', 'ENABLE_WEB_SERVICE', 'ENABLE_OPENGL', 'ENABLE_RESHADE',
                   'ENABLE_UPDATE_CHECKER', 'ENABLE_RENHDRUM', 'ENABLE_SCARLETNX', 'DYNARMIC_TESTS',
                   'ENABLE_LTO', 'YUZU_CRASH_DUMPS', 'YUZU_USE_BUNDLED_SDL3',
                   'YUZU_USE_BUNDLED_SIRIT', 'YUZU_USE_BUNDLED_OPENSSL',
                   'YUZU_USE_EXTERNAL_FFMPEG', 'YUZU_USE_BUNDLED_FFMPEG'):
        settings[option] = 'OFF'
    subprocess.run([args.cmake, '-C', inputs, '-S', ROOT, '-B', build, '-G', 'Ninja',
                    *[f'-D{k}={v}' for k, v in settings.items()]], check=True)
    if args.build:
        build_targets(args.cmake, args.jobs, build, args.nce)


if __name__ == '__main__':
    main()
