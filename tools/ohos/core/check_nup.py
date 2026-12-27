#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile


HERE = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description='Test a trusted local NUP with the HAP libraries')
    parser.add_argument('source', type=Path)
    parser.add_argument('--trusted-hap', type=Path, required=True)
    parser.add_argument('--seconds', type=int, default=90)
    parser.add_argument('--capture-dir', type=Path)
    parser.add_argument('--benchmark-menu', action='store_true', help='Measure the Pokopia language menu for 20 seconds')
    parser.add_argument('--timings', action='store_true', help='Collect upstream NX2 CPU and Vulkan pass timings')
    parser.add_argument('--repeat', action='store_true', help='Relaunch in a fresh process with the same temporary profile')
    parser.add_argument('--docked', action='store_true', help='Run in docked console mode')
    parser.add_argument('--fps-limit', type=int, choices=(0, 30, 60), help='Set the version 9 frame limit (0: no added limit)')
    targets = (720, 1080, 1440, 2160)
    parser.add_argument('--target', type=int, choices=targets, help='Override the NX2 render target height')
    parser.add_argument('--options', type=int, help='Override the performance options on the current host')
    parser.add_argument('--key', action='append', default=[], metavar='FRAME:KEY',
                        help='Tap a, b, up, down, left or right at an acquired frame number; repeatable')
    options = parser.parse_args()
    if not 5 <= options.seconds <= 420 or (options.options is not None and
            (not 0 <= (options.options & ~8160) <= 23 or options.options & 192 == 192 or
             options.options & 768 == 768 or options.options >> 10 > len(targets) or
             (options.options >> 10 and options.options & 24))):
        parser.error('Choose a 5 to 420 second run and a valid host option mask')
    if options.fps_limit is not None:
        flags = options.options if options.options is not None else 15
        options.options = (flags & ~768) | ((options.fps_limit // 30) << 8)
    if options.target is not None:
        flags = options.options if options.options is not None else 15
        options.options = (flags & ~(7168 | 24)) | ((targets.index(options.target) + 1) << 10)
    if options.benchmark_menu and options.key:
        parser.error('Menu measurement requires an idle controller')
    if any(not re.fullmatch(r'[1-9][0-9]{0,5}:(a|b|up|down|left|right)', key) for key in options.key):
        parser.error('Expected --key FRAME:KEY, for example --key 2020:down')
    if options.capture_dir:
        options.capture_dir.mkdir(exist_ok=False)
    source = options.source.absolute()
    if source.resolve(strict=True) != source or not source.is_file() or source.suffix.lower() != '.nup':
        parser.error('Expected a regular NUP without symbolic links')
    before = source.stat()
    if shutil.disk_usage(os.environ['TMPDIR']).free < before.st_size + (4 << 30):
        parser.error('Not enough temporary storage to import the archive')
    native = runpy.run_path(str(HERE / 'guest/check.py'))['native_environment']
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-play-') as name:
        work = Path(name)
        env = native(options.trusted_hap.resolve(strict=True), work, hd=True)
        if options.timings:
            env.update(EDEN_NX2_TIMELINE='1', EDEN_NX2_GPU_PASS_TIMING='1')
        try:
            for attempt in range(1 + options.repeat):
                settings = dict(env, OHOS_NUP_RUN=str(attempt), OHOS_NUP_KEEP=str(int(options.repeat and not attempt)),
                                OHOS_NUP_MENU=str(int(options.benchmark_menu)), OHOS_NUP_DOCKED=str(int(options.docked)))
                if options.options is not None:
                    settings['OHOS_NUP_OPTIONS'] = str(options.options)
                subprocess.run(['node', HERE / 'tests/play_nup.mjs', source, str(options.seconds),
                                'capture' if options.capture_dir else 'no-capture', *options.key],
                               cwd=work, env=settings, check=True, timeout=options.seconds + 300)
        finally:
            if options.capture_dir:
                save = runpy.run_path(str(HERE / 'tests/check_window.py'))['save']
                for sample in sorted(work.glob('frame-*.rgba')):
                    if sample.is_symlink() or sample.stat().st_size != 960 * 540 * 4:
                        raise SystemExit('Invalid application frame')
                    save(options.capture_dir / (sample.stem + '.png'), sample.read_bytes(), 960, 540)
            after = source.stat()
            if (before.st_size, before.st_mtime_ns, before.st_ino) != (after.st_size, after.st_mtime_ns, after.st_ino):
                raise SystemExit('Input changed during the test')


if __name__ == '__main__':
    main()
