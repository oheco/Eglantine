#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import os
from pathlib import Path
import subprocess
import sys
import tempfile


def sign(output):
    if output.is_symlink() or not output.is_file():
        raise SystemExit(f'Unexpected linker output: {output}')
    with tempfile.TemporaryDirectory(prefix='ffsign-', dir=os.environ['TMPDIR']) as private:
        unsigned = Path(private) / 'unsigned'
        signed = Path(private) / 'signed'
        subprocess.run(['llvm-objcopy', '--remove-section=.codesign', output, unsigned], check=True)
        subprocess.run(['binary-sign-tool', 'sign', '-inFile', unsigned, '-outFile', signed,
                        '-selfSign', '1'], check=True, stdout=sys.stderr)
        subprocess.run(['binary-sign-tool', 'display-sign', '-inFile', signed], check=True,
                       stdout=sys.stderr)
        signed.chmod(0o700)
        signed.replace(output)


def main(args):
    if args[:1] == ['--run']:
        sign(Path(args[1]))
        os.execv(args[1], args[1:])
    if '-o' not in args or {'-c', '-E', '-S', '-fsyntax-only', '-M', '-MM', '-r'} & set(args):
        os.execvp('clang', ['clang', *args])
    output = Path(args[args.index('-o') + 1])
    status = subprocess.run(['clang', *args]).returncode
    if status:
        raise SystemExit(status)
    if output.is_file():
        with output.open('rb') as binary:
            if binary.read(4) == b'\x7fELF':
                sign(output)


if __name__ == '__main__':
    main(sys.argv[1:])
