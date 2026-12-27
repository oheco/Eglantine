#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import os
from pathlib import Path
import subprocess
import tempfile


here = Path(__file__).resolve().parent
root = here.parents[2]
cache = Path(os.environ['XDG_CACHE_HOME'])
build = cache / 'eglantine-1.1.0-ohos/build'
compiler = cache / 'eglantine-stdlib/bin/clang++'
if not (build / 'libcommon.a').is_file() or not compiler.is_file():
    raise SystemExit('Run the native checks and the libc++20 build first')
deps = Path(next(line.split('=', 1)[1] for line in (build / 'CMakeCache.txt').read_text().splitlines()
                 if line.startswith('OHOS_DEPS:PATH=')))
boost = deps / 'boost-1.92.0/libs'
includes = [root / 'src', deps / 'fmt-12.1.0/include', *boost.glob('*/include'),
            *boost.glob('numeric/*/include')]
with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine paths ') as name:
    work = Path(name)
    env = dict(PATH=os.environ['PATH'], HOME=name, TMPDIR=name, XDG_DATA_HOME=name + '/data',
               XDG_CACHE_HOME=name + '/cache', XDG_CONFIG_HOME=name + '/config')
    subprocess.run([compiler, '-std=c++20', '-DARCHITECTURE_arm64=1', '-fno-exceptions',
                    '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                    *['-I' + str(d) for d in includes], here / 'main.cpp',
                    root / 'src/common/fs/path_util.cpp', root / 'src/common/fs/fs.cpp',
                    root / 'src/common/fs/fs_util.cpp', root / 'src/common/boost_throw_exception.cpp',
                    build / 'libcommon.a', build / 'fmt/libfmt.a', '-o', work / 'check'],
                   cwd=work, check=True, timeout=900)
    subprocess.run([work / 'check'], cwd=work, env=env, check=True, timeout=20)
