#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def expand(args, depth=0):
    if depth > 8:
        raise SystemExit('Too many nested compiler response files')
    for arg in args:
        if arg.startswith('@') and Path(arg[1:]).is_file():
            yield from expand(shlex.split(Path(arg[1:]).read_text()), depth + 1)
        else:
            yield arg


def sign(output):
    env = os.environ.copy()
    env.pop('LD_LIBRARY_PATH', None)
    env.pop('LD_PRELOAD', None)
    with tempfile.TemporaryDirectory(dir=env['TMPDIR'], prefix='eglantine-sign-') as tmp:
        unsigned = Path(tmp) / 'unsigned'
        subprocess.run(['llvm-objcopy', '--remove-section=.codesign', output, unsigned],
                       env=env, check=True)
        signed = Path(tmp) / 'signed'
        cmd = ['binary-sign-tool', 'sign', '-inFile', unsigned, '-outFile', signed, '-selfSign', '1']
        result = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if result.returncode or not signed.is_file():
            sys.stderr.buffer.write(result.stdout)
            raise SystemExit(f'Signing failed: {output}')
        sections = subprocess.check_output(['llvm-readelf', '-S', signed], env=env)
        if b'.codesign' not in sections:
            raise SystemExit(f'Missing signature: {output}')
        signed.chmod(output.stat().st_mode & 0o777)
        signed.replace(output)


def main():
    script, host, sdk = map(Path, sys.argv[1:4])
    work = script.parent.parent
    cxx = script.name == 'clang++'
    bootstrap = script.parent.name == 'bootstrap'
    args = sys.argv[4:]
    flags = list(expand(args))
    nonlink = {'-c', '-S', '-E', '-M', '-MM', '-fsyntax-only', '--help', '--version', '-r', '-cc1'}
    link = nonlink.isdisjoint(flags) and not any(
        arg.startswith(('-print', '--print', '-dump')) for arg in flags)
    command = [host / 'bin' / script.name, '--sysroot=' + str(sdk / 'sysroot'),
               '-resource-dir=' + str(work / 'resource'), '-fno-emulated-tls']
    if cxx and '-nostdinc++' not in flags and '-nostdinc' not in flags:
        include = (sdk / 'llvm/include/libcxx-ohos/include/c++/v1' if bootstrap
                   else work / 'install/include/c++/v1')
        command.extend(['-nostdinc++', '-isystem', include])
    if link:
        command.extend(['-fuse-ld=lld', '-Wl,--threads=1'])
        if cxx and '-nostdlib++' not in flags and '-nostdlib' not in flags:
            if not bootstrap:
                lib = work / 'install/lib'
                if not (lib / 'libc++.a').is_file():
                    raise SystemExit('Build the OHOS standard library before linking')
                command.append('-L' + str(lib))
            command.append('-static-libstdc++')
        command.append('-L' + str(sdk / 'llvm/lib/aarch64-linux-ohos'))
    output = Path('a.out')
    for index, arg in enumerate(flags):
        if arg == '-o' and index + 1 < len(flags):
            output = Path(flags[index + 1])
        elif arg.startswith('-o') and len(arg) > 2:
            output = Path(arg[2:])
    before = output.stat().st_mtime_ns if output.is_file() else None
    result = subprocess.run(command + args)
    if result.returncode:
        raise SystemExit(result.returncode)
    if link and output.is_file() and before != output.stat().st_mtime_ns:
        with output.open('rb') as binary:
            if binary.read(4) == b'\x7fELF':
                sign(output)


if __name__ == '__main__':
    main()
