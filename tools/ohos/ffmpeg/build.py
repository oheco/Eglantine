#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import tarfile
import tempfile
from time import time_ns


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
INPUT = ROOT / 'tpr' / 'ohos'
LIBS = ('avfilter', 'avcodec', 'swscale', 'avutil', 'dav1d')


def digest(path, algorithm='sha256'):
    with path.open('rb') as src:
        return hashlib.file_digest(src, algorithm).hexdigest()


def run(log, *args, **kwargs):
    command = shlex.join(map(str, args))
    print('+', command, flush=True)
    with log.open('a') as out:
        print('+', command, file=out, flush=True)
        subprocess.run(args, check=True, stdout=out, stderr=subprocess.STDOUT, **kwargs)


def unpack(work, group, name):
    source = INPUT / group
    entry = json.loads((source / 'sources.json').read_text())[name]
    archive = source / entry['archive']
    if digest(archive) != entry['sha256']:
        raise SystemExit(f'SHA256 mismatch: {archive}')
    if name == 'ffmpeg':
        upstream = json.loads((ROOT / 'cpmfile.json').read_text())[name]
        if digest(archive, 'sha512') != upstream['hash'] or entry['version'] != upstream['version']:
            raise SystemExit(f'SHA512 or version mismatch: {archive}')
    print('SHA256', entry['sha256'], archive, flush=True)
    if name == 'ffmpeg':
        run(work / 'tools.log', 'tar', 'xzf', archive, cwd=work)
        (ffmpeg,) = work.glob('FFmpeg-' + entry['version'] + '*')
        return ffmpeg
    with tarfile.open(archive, 'r|*') as tar:
        top = tar.next().name
        if name == 'meson':
            inputs = (file for file in tar if file.name.startswith(top + '/mesonbuild/')
                      or file.name in (entry['notice'], top + '/meson.py'))
            tar.extractall(work, members=inputs, filter='data')
        else:
            tar.extractall(work, filter='data')
    return work / top


def prepare_ffmpeg(source):
    configure = source / 'configure'
    text = configure.read_text()
    for old, new in (
        ('    linux)\n        enable section_data_rel_ro',
         '    ohos)\n        enable section_data_rel_ro\n        ;;\n'
         '    linux)\n        enable section_data_rel_ro'),
        ('require_pkg_config libdav1d "dav1d >= 1.0.0" "dav1d/dav1d.h" dav1d_version',
         'require libdav1d dav1d/dav1d.h dav1d_version -ldav1d'),
        ('enabled cross_compile || $TMPE >> $logfile',
         'enabled cross_compile || $target_exec $TMPE >> $logfile'),
    ):
        if text.count(old) != 1:
            raise SystemExit(f'Unexpected FFmpeg configure: {old}')
        text = text.replace(old, new)
    configure.write_text(text)


def build(work, prefix, make, jobs):
    ffmpeg = unpack(work, 'core', 'ffmpeg')
    dav1d = unpack(work, 'dav1d', 'dav1d')
    meson = unpack(work, 'dav1d', 'meson') / 'meson.py'
    prepare_ffmpeg(ffmpeg)
    wrapper = work / 'clang-sign'
    shutil.copyfile(HERE / 'clang-sign.py', wrapper)
    wrapper.chmod(0o700)
    env = dict(os.environ, CC=f'{wrapper} -D_GNU_SOURCE', AR='llvm-ar', STRIP='llvm-strip')
    dav_build = work / 'dav1d-build'
    run(work / 'dav1d.log', 'python3', '-B', meson, 'setup', dav_build, dav1d,
        '--prefix', prefix, '--libdir=lib', '--buildtype=release', '--wrap-mode=nodownload',
        '--default-library=static', '-Db_staticpic=true', '-Denable_tools=false',
        '-Denable_examples=false', '-Denable_tests=false', '-Denable_docs=false',
        '-Dxxhash_muxer=disabled', env=env, cwd=work)
    run(work / 'dav1d.log', 'ninja', '-C', dav_build, f'-j{jobs}', 'install', env=env, cwd=work)
    run(work / 'configure.log', 'sh', './configure', '--target-os=ohos', f'--prefix={prefix}',
        '--cc=clang', '--cxx=clang++', '--host-cc=clang', f'--host-ld={wrapper}',
        '--ld=clang', f'--target-exec={wrapper} --run', '--ar=llvm-ar', '--nm=llvm-nm', '--strip=llvm-strip',
        '--ranlib=llvm-ranlib', '--disable-autodetect', '--disable-debug', '--disable-shared',
        '--enable-static', '--enable-pic', '--enable-pthreads', '--disable-everything',
        '--disable-programs', '--disable-doc', '--disable-avdevice', '--disable-avformat',
        '--disable-network', '--disable-swresample', '--enable-libdav1d',
        '--enable-decoder=h264,vp8,vp9,libdav1d', '--enable-filter=yadif,scale',
        f'--extra-cflags=-D_GNU_SOURCE -fPIC -I{prefix}/include', f'--extra-ldflags=-L{prefix}/lib', cwd=ffmpeg)
    macros = (ffmpeg / 'config.h').read_text().splitlines()
    for flag in ('OS_NAME ohos', 'ARCH_AARCH64 1', 'CONFIG_PIC 1', 'CONFIG_STATIC 1',
                 'CONFIG_SHARED 0', 'CONFIG_NETWORK 0', 'HAVE_PTHREADS 1'):
        if '#define ' + flag not in macros:
            raise SystemExit(f'Expected native FFmpeg configuration: {flag}')
    run(work / 'build.log', make, f'-j{jobs}', 'V=1', f'INSTALL=sh {shlex.quote(str(HERE / "install.sh"))}',
        'install-libs', 'install-headers', cwd=ffmpeg)
    notices = prefix / 'share' / 'licenses'
    notices.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(ffmpeg / 'COPYING.LGPLv2.1', notices / 'FFmpeg-LGPL-2.1')
    shutil.copyfile(dav1d / 'COPYING', notices / 'dav1d-BSD-2-Clause')


def verify(work, prefix):
    libs = [prefix / 'lib' / f'lib{name}.a' for name in LIBS]
    log = work / 'verify.log'
    checksums = {lib.name: digest(lib) for lib in libs}
    (work / 'sha256.json').write_text(json.dumps(checksums, indent=2) + '\n')
    executable = work / 'ffmpeg-smoke'
    compiler = ('python3', '-I', HERE / 'clang-sign.py', '-std=c11', '-O2', '-Wall', '-Wextra',
                '-Werror', '-fPIC', '-I', prefix / 'include', HERE / 'smoke.c')
    hide = '-Wl,--exclude-libs=' + ':'.join(lib.name for lib in libs)
    run(log, *compiler, '-shared', '-Wl,-z,defs,-z,text', hide, '-o', work / 'libtest.so',
        '-Wl,--whole-archive', *libs, '-Wl,--no-whole-archive', '-lm', '-pthread', cwd=work)
    run(log, *compiler, '-o', executable, *libs, '-lm', '-pthread', cwd=work)
    run(log, 'llvm-readelf', '-d', executable, work / 'libtest.so', cwd=work)
    run(log, executable, cwd=work, timeout=60)
    run(log, 'python3', '-I', '-c',
        'import ctypes, sys; sys.exit(ctypes.CDLL(sys.argv[1]).main())', work / 'libtest.so',
        cwd=work, timeout=60)


def main():
    parser = argparse.ArgumentParser(description='Native offline FFmpeg and dav1d for HarmonyOS')
    parser.add_argument('--make', default=os.environ.get('MAKE', 'make'))
    parser.add_argument('-j', '--jobs', type=int, default=2, choices=(1, 2))
    parser.add_argument('--verify-only', action='store_true')
    args = parser.parse_args()
    if platform.system() not in ('HarmonyOS', 'OpenHarmony', 'OHOS') or platform.machine() != 'aarch64':
        parser.error('An ARM64 HarmonyOS host is required')
    tools = ['clang', 'llvm-objcopy', 'binary-sign-tool', 'llvm-readelf']
    if not args.verify_only:
        tools.extend(['clang++', 'llvm-ar', 'llvm-ranlib', 'llvm-strip', 'llvm-nm', 'ninja', 'tar', args.make])
    for tool in tools:
        if not shutil.which(tool):
            parser.error(f'Missing {tool}; check LLVM toolchain and native build tools in PATH')
    cache = Path(os.environ['XDG_CACHE_HOME']).resolve() / 'eglantine-ffmpeg'
    if cache.is_symlink():
        parser.error('Cache root must not be a symlink')
    work = cache / f'run-{time_ns()}'
    work.mkdir(parents=True, mode=0o700)
    published = cache / 'prefix'
    if published.is_symlink() and not published.resolve().is_relative_to(cache):
        parser.error('Unexpected link target for cache prefix')
    prefix = published.resolve(strict=True) if args.verify_only else work / 'prefix'
    print('Logs:', work, flush=True)
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-ffmpeg-') as tmp:
        os.environ.update(TMPDIR=tmp, LC_ALL='C', PYTHONDONTWRITEBYTECODE='1',
                          XDG_CACHE_HOME=str(work / 'cache'))
        for key in ('CFLAGS', 'CPPFLAGS', 'LDFLAGS', 'CXXFLAGS', 'MAKEFLAGS', 'MFLAGS'):
            os.environ.pop(key, None)
        run(work / 'tools.log', 'clang', '--version')
        if not args.verify_only:
            make = Path(shutil.which(args.make)).absolute()
            run(work / 'tools.log', make, '--version')
            build(work, prefix, make, args.jobs)
        verify(work, prefix)
        if not args.verify_only:
            link = Path(tmp) / 'prefix'
            link.symlink_to(prefix, target_is_directory=True)
            link.replace(published)
    print('Verified FFmpeg prefix:', published)


if __name__ == '__main__':
    main()
