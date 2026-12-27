#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import json
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import xml.etree.ElementTree as ET


BUILD_DIRECTORY = runpy.run_path(str(Path(__file__).with_name('run.py')))['build_directory']


def summarize_tests(report):
    root = ET.parse(report).getroot()
    for case in root.iter('TestCase'):
        result = case.find('OverallResult')
        if result is None or result.get('success') != 'true' or case.find('.//Skip') is not None:
            state = 'skipped' if case.find('.//Skip') is not None else 'failed'
            print('case', state, result.get('durationInSeconds') if result is not None else '-',
                  case.get('name'), flush=True)
    for label in ('OverallResultsCases', 'OverallResults'):
        totals = root.find(label)
        if totals is not None:
            print(label, json.dumps(totals.attrib, sort_keys=True), flush=True)


def run(build, target, args, timeout, require_gpu=False):
    binary = build / 'bin' / target
    print('Running', target, *args, flush=True)
    subprocess.run(['binary-sign-tool', 'display-sign', '-inFile', binary], check=True, timeout=120)
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine core ') as name:
        work = Path(name)
        env = dict(PATH=os.environ['PATH'], HOME=name, TMPDIR=name, XDG_CONFIG_HOME=name + '/config',
                   XDG_DATA_HOME=name + '/data', XDG_CACHE_HOME=name + '/cache', LANG='C.UTF-8')
        if require_gpu:
            env.update(EDEN_TEST_REQUIRE_GPU='1', EDEN_TEST_VK_REPORT=name + '/device.json')
        if target == 'ohos_boot_test':
            denied = subprocess.run([binary], cwd=work, env=dict(env, XDG_CACHE_HOME=name + '/other'),
                                    capture_output=True, timeout=30)
            if (denied.returncode != 1 or b'isolated profile' not in denied.stderr or any(work.iterdir())):
                raise SystemExit('Isolation guard did not reject an unexpected cache directory')
        try:
            result = subprocess.run([binary, *args], cwd=work, env=env, timeout=timeout,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        except subprocess.TimeoutExpired as error:
            print((error.stdout or b'').decode(errors='replace'), flush=True)
            raise SystemExit(f'{target} timed out after {timeout} seconds') from None
        print(result.stdout.decode(errors='replace').replace('\0', ''), flush=True)
        if target == 'tests' and (work / 'cases.xml').is_file():
            summarize_tests(work / 'cases.xml')
        if require_gpu and (work / 'device.json').is_file():
            device = json.loads((work / 'device.json').read_text())
            print('NVN Vulkan device:', json.dumps(device, sort_keys=True), flush=True)
        elif require_gpu and result.returncode == 0:
            raise SystemExit('The NVN tests did not produce the required GPU report')
        result.check_returncode()
        if target == 'ohos_boot_test':
            if '--cpu' in args:
                selected = args[args.index('--cpu') + 1]
                expected = {'nce': b'cpu_backend=nce memory=native',
                            'fastmem': b'cpu_backend=dynarmic memory=fastmem',
                            'pages': b'cpu_backend=dynarmic memory=pages'}[selected]
                if expected not in result.stdout.splitlines():
                    raise SystemExit(f'CPU path did not activate: {selected}')
            if '--missing-surface' in args:
                if b'clock_missing_surface=REJECTED' not in result.stdout.splitlines():
                    raise SystemExit('Missing Vulkan failure cleanup result')
                return
            renderer = 'vulkan' if '--vulkan' in args else 'null'
            mode = 'nx2=1 frequency=31250000' if '--nx2' in args else 'nx2=0 frequency=19200000'
            backing = (14 if '--nx2' in args else 4) << 30
            if b'clock_hid=PASS' not in result.stdout.splitlines():
                raise SystemExit('Missing emulated controller result')
            if f'clock_backing_bytes={backing}'.encode() not in result.stdout.splitlines():
                raise SystemExit('Incorrect physical backing size')
            if renderer == 'vulkan' and (b'clock_composite=PASS source=32x18' not in result.stdout.splitlines() or
                                         b'clock_pixels=57600 mismatches=0' not in result.stdout.splitlines()):
                raise SystemExit('Missing guest framebuffer or incorrect consumer pixels')
            if f'clock_boot=PASS renderer={renderer} {mode}'.encode() not in result.stdout.splitlines():
                raise SystemExit('Missing guest completion result')


def main():
    parser = argparse.ArgumentParser(description='Verify the native Eglantine core in fresh profiles')
    parser.add_argument('--build-name', type=BUILD_DIRECTORY, default='build', help='Select a build-NAME core build')
    parser.add_argument('--vulkan', action='store_true', help='Repeat on an offscreen OHOS Vulkan window')
    parser.add_argument('--cpu', choices=('nce', 'fastmem', 'pages'), action='append', default=[],
                        help='Also require this execution path on an NRO and NX2 ExeFS')
    parser.add_argument('--tests', action='store_true', help='Also run the full upstream test binary')
    parser.add_argument('--ampere', action='store_true', help='Only run the upstream Ampere lowering tests')
    parser.add_argument('--filter', help='Only run matching Catch2 cases, e.g. "[upscale]"')
    parser.add_argument('--require-gpu', action='store_true', help='Require a device report from the NVN tests')
    parser.add_argument('--seed', type=int, help='Replay a Catch2 run with its unsigned 32-bit RNG seed')
    args = parser.parse_args()
    build = args.build_name
    if not build.is_dir():
        parser.error('Expected an existing core build directory')
    if args.require_gpu and not (args.tests or args.filter):
        parser.error('--require-gpu needs --tests or --filter')
    reporters = ['--reporter', 'compact', '--reporter', 'XML::out=cases.xml', '--durations', 'yes']
    if args.seed is not None:
        if not (args.tests or args.filter or args.ampere) or not 0 <= args.seed < 1 << 32:
            parser.error('--seed needs a test selection and an unsigned 32-bit value')
        reporters.extend(['--rng-seed', str(args.seed)])
    if args.ampere or args.filter:
        if args.tests or args.vulkan or args.cpu:
            parser.error('--ampere and --filter are standalone test runs')
        if args.filter and (args.ampere or args.filter.startswith('-')):
            parser.error('Expected a single Catch2 filter')
        run(build, 'tests', [args.filter or '[ampere]', *reporters], 600, args.require_gpu)
        return
    run(build, 'ohos_metadata_test', [], 30)
    if 'nce' in args.cpu:
        run(build, 'ohos_mapping_test', [], 30)
        run(build, 'ohos_nce_test', [], 30)
    run(build, 'ohos_boot_test', [], 90)
    run(build, 'ohos_boot_test', ['--nx2'], 120)
    if args.vulkan:
        run(build, 'ohos_boot_test', ['--nx2', '--vulkan', '--missing-surface'], 120)
        run(build, 'ohos_boot_test', ['--vulkan'], 120)
        run(build, 'ohos_boot_test', ['--nx2', '--vulkan'], 120)
    for mode in args.cpu:
        for nx2 in ([], ['--nx2']):
            args_cpu = [*nx2, '--cpu', mode]
            run(build, 'ohos_boot_test', args_cpu, 120)
            if args.vulkan:
                run(build, 'ohos_boot_test', [*args_cpu, '--vulkan'], 120)
    if args.tests:
        run(build, 'tests', reporters, 1800, args.require_gpu)


if __name__ == '__main__':
    main()
