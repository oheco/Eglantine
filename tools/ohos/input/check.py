# SPDX-License-Identifier: GPL-3.0-or-later

import os
from pathlib import Path
import subprocess
import tempfile


here = Path(__file__).resolve().parent
root = here.parents[2]
build = Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-1.1.0-ohos/build'
cache = build / 'CMakeCache.txt'
if not cache.is_file():
    raise SystemExit('Run python3 -I tools/ohos/build.py first')
deps = Path(next(line.split('=', 1)[1] for line in cache.read_text().splitlines()
                 if line.startswith('OHOS_DEPS:PATH=')))
boost = deps / 'boost-1.92.0/libs'
includes = [root / 'src', root / 'ohos/entry/src/main/cpp', deps / 'fmt-12.1.0/include',
            *sorted(boost.glob('*/include')), *sorted(boost.glob('numeric/*/include'))]
sources = ['src/input_common/drivers/keyboard.cpp', 'src/input_common/input_engine.cpp',
           'src/common/param_package.cpp', 'src/common/uuid.cpp']
with tempfile.TemporaryDirectory(prefix='eglantine-input-', dir=os.environ['TMPDIR']) as scratch:
    def run(*args):
        timeout = 900 if args[0] == 'clang++' else 30
        try:
            subprocess.run(args, cwd=scratch, env=dict(os.environ, TMPDIR=scratch),
                           check=True, timeout=timeout)
        except subprocess.CalledProcessError as error:
            raise SystemExit(f'{args[0]} failed: {error.returncode}') from None
        except subprocess.TimeoutExpired:
            raise SystemExit(f'{args[0]} timed out after {timeout} seconds') from None

    run('clang++', '-std=c++20', '-fexperimental-library', '-DARCHITECTURE_arm64=1',
        '-fno-exceptions', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
        *['-I' + str(path) for path in includes], here / 'keyboard.cpp',
        *[root / source for source in sources], build / 'libcommon.a', build / 'fmt/libfmt.a',
        '-o', 'input.linked')
    run('llvm-objcopy', '--remove-section=.codesign', 'input.linked', 'input.unsigned')
    run('binary-sign-tool', 'sign', '-selfSign', '1', '-inFile', 'input.unsigned', '-outFile', 'input')
    (Path(scratch) / 'input').chmod(0o700)
    run('./input')
