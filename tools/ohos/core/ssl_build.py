#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CACHE = Path(os.environ['XDG_CACHE_HOME'])


def main():
    args = argparse.ArgumentParser(description='Build Eglantine OpenSSL libraries on HarmonyOS')
    args.add_argument('--perl', required=True, type=Path)
    args.add_argument('--make', required=True, type=Path)
    args.add_argument('-j', type=int, default=2, choices=range(1, 9))
    options = args.parse_args()
    if platform.system() != 'HarmonyOS' or platform.machine() != 'aarch64':
        args.error('Native HarmonyOS ARM64 host required')
    perl, make = (program.resolve(strict=True) for program in (options.perl, options.make))
    modules = perl.parents[1] / 'lib/5.44.0'
    env = os.environ.copy()
    env.update(PERL5LIB=os.pathsep.join(map(str, (modules, modules / 'aarch64-linux'))),
               PATH=os.pathsep.join([str(perl.parent), str(make.parent), env['PATH']]),
               CC='clang', CXX='clang++', AR='llvm-ar', RANLIB='llvm-ranlib', NM='llvm-nm',
               CFLAGS='-O2 -fPIC', CXXFLAGS='-O2 -fPIC', SHELL='/usr/bin/sh')
    if subprocess.check_output([perl, '-MConfig', '-e', 'print $^V'], env=env) != b'v5.44.0':
        args.error('Expected native Perl 5.44.0')
    if b'GNU Make 4.4.1' not in subprocess.check_output([make, '--version'], env=env):
        args.error('Expected native GNU Make 4.4.1')
    base = CACHE / 'eglantine-1.1.0-core'
    inputs = ROOT / 'tpr/ohos/core'
    pin = json.loads((inputs / 'sources.json').read_text())['openssl']
    archive = inputs / pin['archive']
    with archive.open('rb') as f:
        if hashlib.file_digest(f, 'sha256').hexdigest() != pin['sha256']:
            raise SystemExit('OpenSSL source integrity failure')
    upstream = json.loads((ROOT / 'cpmfile.json').read_text())['openssl']
    with archive.open('rb') as f:
        if hashlib.file_digest(f, 'sha512').hexdigest() != upstream['hash']:
            raise SystemExit('OpenSSL upstream checksum mismatch')
    build = base / ('ssl-' + pin['sha256'][:16])
    prefix = build / 'prefix'
    build.mkdir(parents=True, exist_ok=True)
    source = build / ('openssl-' + upstream['version'])
    if not (source / 'Configure').exists():
        subprocess.run(['cmake', '-E', 'tar', 'xf', archive], check=True, cwd=build)
    shutil.copyfile(HERE / '99-ohos.conf', source / 'Configurations/99-ohos.conf')
    with (build / 'build.log').open('w') as log:
        def run(*cmd):
            print(*cmd, flush=True)
            subprocess.run(cmd, check=True, env=env, cwd=source, stdout=log, stderr=subprocess.STDOUT)
        if not (source / 'Makefile').exists():
            run(perl, 'Configure', 'ohos-aarch64', 'no-shared', 'no-tests', 'no-module',
                '--prefix=' + str(prefix), '--openssldir=/etc/ssl', '--libdir=lib')
        run(make, '-j' + str(options.j), 'SHELL=/usr/bin/sh', 'build_libs')
        run(make, 'SHELL=/usr/bin/sh', 'install_dev')
        with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-ssl-') as name:
            work = Path(name)
            run('clang', HERE / 'ssl_probe.c', '-I' + str(prefix / 'include'),
                prefix / 'lib/libssl.a', prefix / 'lib/libcrypto.a', '-ldl', '-o', work / 'linked')
            run('llvm-objcopy', '--remove-section=.codesign', work / 'linked', work / 'unsigned')
            run('binary-sign-tool', 'sign', '-selfSign', '1', '-inFile', work / 'unsigned',
                '-outFile', work / 'probe')
            (work / 'probe').chmod(0o700)
            run(work / 'probe')
    print('OPENSSL_ROOT_DIR=' + str(prefix))


if __name__ == '__main__':
    main()
