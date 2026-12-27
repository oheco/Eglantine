#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def build_directory(name):
    cache = os.environ.get('XDG_CACHE_HOME')
    if not cache or not Path(cache).is_absolute():
        raise argparse.ArgumentTypeError('Set XDG_CACHE_HOME to the absolute native build cache')
    if name != 'build' and (not name.startswith('build-') or len(name) <= 6 or Path(name).name != name):
        raise argparse.ArgumentTypeError('Expected build or a single build-NAME directory')
    directory = Path(cache) / 'eglantine-1.1.0-core' / name
    if directory.is_symlink():
        raise argparse.ArgumentTypeError('The selected build directory must not be a symlink')
    return directory


def profile(name):
    return dict(PATH=os.environ['PATH'], HOME=name, TMPDIR=name, XDG_CONFIG_HOME=name + '/config',
                XDG_DATA_HOME=name + '/data', XDG_CACHE_HOME=name + '/cache', LANG='C.UTF-8')


def execute(binary, source, exefs, vulkan, seconds, capture=None, nup=False, inspect=False, cpu='pages'):
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine guest ') as name:
        args = [binary]
        if source is None:
            args.append('--nx2')
        else:
            mode = '--inspect-nup' if inspect else '--nup' if nup else '--exefs' if exefs else '--nro'
            args.extend([mode, source.absolute(), '--max-seconds', str(seconds)])
        if vulkan:
            args.append('--vulkan')
        if cpu != 'pages':
            args.extend(['--cpu', cpu])
        if capture:
            args.append('--capture')
        status = subprocess.run(args, cwd=name, env=profile(name), timeout=seconds + 90).returncode
        if capture and status in (0, 124):
            frame = Path(name) / 'frame.png'
            if status == 124 and not frame.exists():
                return status
            if frame.is_symlink() or not frame.is_file() or frame.stat().st_size > 1 << 20:
                raise OSError('Missing or invalid frame')
            data = frame.read_bytes()
            if (not data.startswith(b'\x89PNG\r\n\x1a\n') or
                    not data.endswith(b'IEND\xaeB`\x82')):
                raise OSError('Incomplete PNG')
            with capture.open('xb') as output:
                output.write(data)
            print('Captured frame:', capture)
        return status


def main():
    directory = Path(__file__).resolve().parent
    packaged = directory.name == 'libexec'
    parser = argparse.ArgumentParser(prog='eglantine' if packaged else None, allow_abbrev=False,
                                     description='Run a trusted local ARM64 program in a disposable profile')
    parser.add_argument('--version', action='version', version='Eglantine 1.1.0-ohos.1 (HarmonyOS ARM64)')
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument('--self-test', action='store_true', help='Run the bundled NX2 diagnostics')
    inputs.add_argument('--nro', type=Path, help='Single plain NRO file')
    inputs.add_argument('--exefs', type=Path, help='Directory with uncompressed main and main.npdm only')
    inputs.add_argument('--nup', type=Path, help='Open a local Eglantine NUP archive read-only')
    inputs.add_argument('--inspect-nup', type=Path, help='Validate a NUP catalog and report its launch program')
    parser.add_argument('--null', action='store_true', help='Use the null renderer instead of offscreen Vulkan')
    parser.add_argument('--cpu', choices=('pages', 'fastmem', 'nce'), default='pages',
                        help='CPU and memory path; native execution is experimental, trusted programs only')
    parser.add_argument('--capture', type=Path, help='Save the first displayed frame to a new PNG file')
    parser.add_argument('--max-seconds', type=int, default=30, help='Guest runtime limit, 1 to 300 seconds')
    if not packaged:
        parser.add_argument('--build-name', type=build_directory, default='build', help='Select a core build')
    args = parser.parse_args()
    if not 1 <= args.max_seconds <= 300:
        parser.error('--max-seconds must be between 1 and 300')
    if args.inspect_nup and args.cpu != 'pages':
        parser.error('Inspection does not start the CPU')
    if args.capture and (args.null or args.inspect_nup or args.capture.suffix.lower() != '.png' or
                         args.capture.exists() or args.capture.is_symlink() or not args.capture.parent.is_dir()):
        parser.error('--capture requires Vulkan and a new .png path in an existing directory')
    if not os.environ.get('TMPDIR') or not Path(os.environ['TMPDIR']).is_absolute():
        parser.error('Set TMPDIR to an absolute, application-private temporary directory')
    binary = directory / 'eglantine-core' if packaged else args.build_name / 'bin/ohos_boot_test'
    if binary.is_symlink() or not binary.is_file() or not os.access(binary, os.X_OK):
        parser.error('Missing executable core in the package' if packaged else
                     'Build the native runner with tools/ohos/core/configure.py --build first')
    try:
        return execute(binary, args.exefs or args.nro or args.nup or args.inspect_nup,
                       args.exefs is not None, not args.null, args.max_seconds, args.capture,
                       args.nup is not None, args.inspect_nup is not None, args.cpu)
    except subprocess.TimeoutExpired:
        parser.exit(124, 'Native runner exceeded its startup and shutdown allowance\n')
    except OSError as error:
        parser.exit(15, f'Native run or frame capture failed: {error}\n')


if __name__ == '__main__':
    raise SystemExit(main())
