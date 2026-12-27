#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import runpy
import shutil
import subprocess
import tarfile
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CACHE = Path(os.environ['XDG_CACHE_HOME'])
BASE = 'eglantine-1.1.0-ohos.1'
RUNTIME = {'libc.so', 'libnative_image.so', 'libnative_buffer.so', 'libnative_window.so', 'libohaudio.so'}
RUNNER = runpy.run_path(str(HERE / 'core/run.py'))


def sha256(path):
    with path.open('rb') as binary:
        return hashlib.file_digest(binary, 'sha256').hexdigest()


def inspect(binary, dependencies=RUNTIME):
    elf = subprocess.check_output(['llvm-readelf', '-h', '-S', '-d', '--wide', binary], text=True)
    needed = set(re.findall(r'\(NEEDED\).*?\[([^]]+)\]', elf))
    if ('AArch64' not in elf or '.codesign' not in elf or needed != dependencies or
            any(entry in elf for entry in ('TEXTREL', 'RUNPATH', 'RPATH'))):
        raise SystemExit(f'Unexpected ELF or runtime dependencies: {binary}: {sorted(needed)}')
    subprocess.run(['binary-sign-tool', 'display-sign', '-inFile', binary], check=True, timeout=120)


def openssl_inputs(build, temp):
    pin = json.loads((ROOT / 'tpr/ohos/core/sources.json').read_text())['openssl']
    source = CACHE / 'eglantine-1.1.0-core' / ('ssl-' + pin['sha256'][:16])
    config = HERE / 'core/99-ohos.conf'
    installed = source / ('openssl-' + pin['version']) / 'Configurations' / config.name
    if sha256(installed) != sha256(config):
        raise SystemExit('OpenSSL target configuration mismatch')
    settings = (build / 'CMakeCache.txt').read_text().splitlines()
    libraries = {}
    for lib in ('ssl', 'crypto'):
        path = source / 'prefix/lib' / f'lib{lib}.a'
        if f'OPENSSL_{lib.upper()}_LIBRARY:FILEPATH={path}' not in settings:
            raise SystemExit(f'Unexpected OpenSSL archive path for {lib}')
        libraries[path.name] = sha256(path)
    inputs = {'archive': pin['archive'], 'sha256': pin['sha256'], 'patches': [],
              'target': 'ohos-aarch64', 'options': ['no-shared', 'no-tests', 'no-module'],
              'config_sha256': sha256(config), 'static_libraries_sha256': libraries}
    manifest = temp / 'openssl-native.json'
    manifest.write_text(json.dumps(inputs, indent=2, sort_keys=True) + '\n')
    return {'docs/openssl-native.json': manifest, 'docs/99-ohos.conf': config}


def notices(temp):
    locked = ROOT / 'tpr/ohos'
    pins = json.loads((ROOT / 'cpmfile.json').read_text())
    sources = runpy.run_path(str(HERE / 'core/prepare.py'))['prepare'](
        CACHE / 'eglantine-1.1.0-core/sources')
    result = {
        'licenses/NOTICE': locked / 'NOTICE',
        'licenses/libnx-core/LICENSE': locked / 'guest/libnx-LICENSE',
        'licenses/FidelityFX-FSR/license.txt': ROOT / 'externals/FidelityFX-FSR/license.txt',
        'licenses/nxformat/LICENSE': ROOT / 'externals/nxformat/LICENSE',
        'licenses/FidelityFX-SDK/LICENSE.txt': ROOT / 'externals/FidelityFX-SDK/LICENSE.txt',
        'licenses/libc++/LICENSE.TXT': CACHE / 'eglantine-stdlib/install/share/licenses/libc++/LICENSE.TXT',
    }
    for path in sorted((ROOT / 'LICENSES').glob('*.txt')):
        result['licenses/' + path.name] = path
    llvm = json.loads((locked / 'llvm/inputs.json').read_text())['llvm']
    if sha256(result['licenses/libc++/LICENSE.TXT']) != llvm['notice_sha256']:
        raise SystemExit('Installed libc++ license does not match the pinned source')
    for key in ('boost', 'fmt', 'oaknut', 'vulkan-headers', 'vulkan-utility-libraries',
                'vulkan-memory-allocator', 'enet', 'frozen', 'httplib', 'nlohmann', 'openssl',
                'opus', 'simpleini', 'sirit', 'spirv-headers', 'zbic', 'zlib', 'zstd', 'ffmpeg', 'lz4'):
        source = sources[pins[key].get('package', key)]
        if key == 'lz4':
            source = source / 'lib'
        files = [p for p in source.iterdir() if p.is_file() and
                 p.name.upper().startswith(('LICENSE', 'COPYING', 'NOTICE', 'COPYRIGHT'))]
        if not files and key == 'simpleini':
            files = [source / 'SimpleIni.h']
        if not files:
            raise SystemExit(f'Missing dependency notice for {key}')
        for path in files:
            result[f'licenses/{key}/{path.name}'] = path
    dav1d = json.loads((locked / 'dav1d/sources.json').read_text())['dav1d']
    archive = locked / 'dav1d' / dav1d['archive']
    if sha256(archive) != dav1d['sha256']:
        raise SystemExit('Unexpected dav1d archive')
    with tarfile.open(archive, 'r:xz') as package:
        with package.extractfile(dav1d['notice']) as notice:
            (temp / 'dav1d-notice').write_bytes(notice.read())
    result['licenses/dav1d/COPYING'] = temp / 'dav1d-notice'
    return result


def verify(archive, temporary, hashes, keep):
    work = temporary / 'isolated install'
    work.mkdir()
    with tarfile.open(archive, 'r:gz') as package:
        package.extractall(work, filter='data')
    installed = work / BASE
    if json.loads((installed / 'sha256.json').read_text()) != hashes:
        raise SystemExit('Archive manifest mismatch')
    for path, digest in hashes.items():
        if sha256(installed / path) != digest:
            raise SystemExit(f'Changed archive member: {path}')
    inspect(installed / 'libexec/eglantine-core')
    alias = temporary / 'eglantine'
    alias.symlink_to(installed / 'bin/eglantine')
    private = temporary / 'empty home'
    private.mkdir()
    env = dict(PATH=os.environ['PATH'], HOME=str(private), TMPDIR=str(temporary), LANG='C.UTF-8')

    def run(command, *args):
        return subprocess.check_output([command, *args], env=env, cwd=private, timeout=130,
                                       stderr=subprocess.STDOUT, text=True, errors='replace')

    for command in (alias, installed / 'bin' / BASE):
        if 'Eglantine 1.1.0' not in run(command, '--version'):
            raise SystemExit('Version check failed')
    frame = temporary / 'first frame.png'
    diagnostic = run(alias, '--self-test', '--capture', frame)
    print(diagnostic, flush=True)
    if ('clock_pixels=57600 mismatches=0' not in diagnostic or
            'clock_boot=PASS renderer=vulkan nx2=1 frequency=31250000' not in diagnostic):
        raise SystemExit('Relocated NX2 core test failed')
    for mode, name, platform_id in (('--nro', 'clock.nro', 0), ('--exefs', 'nx2', 1)):
        normal = run(installed / 'bin' / BASE, mode, installed / 'samples' / name)
        print(normal, flush=True)
        if (f'homebrew_load=PASS nx2={platform_id} renderer=vulkan' not in normal or
                'homebrew_exit=normal' not in normal or any(private.iterdir())):
            raise SystemExit('Relocated homebrew run or directory isolation failed')
    if keep:
        shutil.copytree(installed, keep, symlinks=True)
        for path, digest in hashes.items():
            if sha256(keep / path) != digest:
                raise SystemExit(f'Changed unpacked file: {path}')
        live_frame = temporary / 'relocated frame.png'
        result = run(keep / 'bin' / BASE, '--self-test', '--capture', live_frame)
        if ('clock_pixels=57600 mismatches=0' not in result or sha256(frame) != sha256(live_frame) or
                any(private.iterdir())):
            raise SystemExit('The unpacked core did not reproduce the original frame')
        print('Local command:', keep / 'bin/eglantine')
        print('Consumer PNG SHA256', sha256(live_frame))


def archive_info(member):
    member.uid = member.gid = member.mtime = 0
    member.uname = member.gname = ''
    member.pax_headers.clear()
    return member


def main():
    parser = argparse.ArgumentParser(description='Verify and stage a native HarmonyOS archive')
    parser.add_argument('--build-name', type=RUNNER['build_directory'], default='build')
    parser.add_argument('--components', default='eglantine-1.1.0-ohos')
    parser.add_argument('--release-dir', type=Path, help='Store the versioned release package in this directory')
    parser.add_argument('--keep-unpacked', action='store_true',
                        help='Keep an executable copy in the application cache')
    args = parser.parse_args()
    if not args.components.startswith('eglantine-') or Path(args.components).name != args.components:
        parser.error('Expected an eglantine-NAME component cache directory')
    if platform.system() != 'HarmonyOS' or platform.machine() != 'aarch64':
        raise SystemExit('This target is for native HarmonyOS ARM64 only')
    binaries = args.build_name / 'bin'
    sources = {
        'bin/eglantine': HERE / 'core/eglantine',
        'libexec/run.py': HERE / 'core/run.py',
        'libexec/eglantine-core': binaries / 'ohos_boot_test',
        'samples/clock.nro': CACHE / args.components / 'bin/clock.nro',
        'samples/clock.S': HERE / 'tests/clock.S',
        'LICENSE.txt': ROOT / 'LICENSE.txt',
        'vtx-hle/NOTICE': ROOT / 'vtx-hle/NOTICE',
        'docs/HarmonyOS.mdx': ROOT / 'docs/build/HarmonyOS.mdx',
        'docs/HarmonyOS-guest.mdx': ROOT / 'docs/build/HarmonyOS-guest.mdx',
        'docs/inputs.json': ROOT / 'tpr/ohos/sources.json',
        'docs/core-inputs.json': ROOT / 'tpr/ohos/core/sources.json',
        'docs/dav1d-inputs.json': ROOT / 'tpr/ohos/dav1d/sources.json',
        'docs/llvm-inputs.json': ROOT / 'tpr/ohos/llvm/inputs.json',
    }
    inspect(sources['libexec/eglantine-core'])
    fixture = binaries / 'ohos_metadata_test'
    inspect(fixture, {'libc.so'})
    output = args.release_dir or CACHE / 'eglantine-local'
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine stage ') as name:
        temp = Path(name)
        guest = temp / 'NX2 sample'
        guest.mkdir()
        subprocess.run([fixture], cwd=guest, env=RUNNER['profile'](str(guest)), check=True, timeout=60)
        if (guest / 'main').read_bytes()[0x100:] != sources['samples/clock.nro'].read_bytes():
            raise SystemExit('Core and component sample programs differ')
        for filename in ('main', 'main.npdm'):
            sources[f'samples/nx2/{filename}'] = guest / filename
        sources.update(notices(temp))
        sources.update(openssl_inputs(args.build_name, temp))
        hashes = {path: sha256(source) for path, source in sources.items()}
        package = temp / BASE
        for path, source in sources.items():
            target = package / path
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            target.chmod(0o755 if path in ('bin/eglantine', 'libexec/eglantine-core') else 0o644)
        (package / 'bin' / BASE).symlink_to('eglantine')
        (package / 'sha256.json').write_text(json.dumps(hashes, indent=2, sort_keys=True) + '\n')
        archive = temp / (BASE + '.tar.gz')
        with archive.open('xb') as raw, gzip.GzipFile(filename='', mode='wb', fileobj=raw,
                                                    compresslevel=5, mtime=0) as compressed:
            with tarfile.open(fileobj=compressed, mode='w') as tar:
                tar.add(package, arcname=BASE, filter=archive_info)
        digest = sha256(archive)
        package_name = f'{BASE}-ohos-arm64' if args.release_dir else f'{BASE}-{digest[:16]}'
        verify(archive, temp, hashes, output / package_name if args.keep_unpacked else None)
        target = output / f'{package_name}.tar.gz'
        with target.open('xb') as dest, archive.open('rb') as src:
            shutil.copyfileobj(src, dest)
        if sha256(target) != digest:
            raise SystemExit('Stored archive digest mismatch')
        with output.joinpath(target.name + '.sha256').open('x') as checksum:
            print(digest, target.name, sep='  ', file=checksum)
        print('Verified archive:', target)
        print('SHA256', digest)


if __name__ == '__main__':
    main()
