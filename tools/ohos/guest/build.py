#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tarfile
import tempfile
from concurrent.futures import ThreadPoolExecutor


HERE = Path(__file__).resolve().parent
TPR = HERE.parents[2] / 'tpr/ohos/guest'
LIBNX = '29f6f4fa7a1a884adce5f7115b66e97baa6661d0'
DIGEST = 'a9551bca284638e4cd0296fea805772387d8d55017e7247e77c8f13476a689dc'
UNITS = '''
arm/cache.s kernel/svc.s kernel/mutex.c kernel/tmem.c kernel/shmem.c
kernel/event.c kernel/wait.c kernel/virtmem.c services/sm.c services/vi.c
services/hid.c services/nv.c display/parcel.c display/buffer_producer.c
display/native_window.c display/binder.c display/framebuffer.c nvidia/map.c
nvidia/ioctl/nvmap.c nvidia/ioctl/nvhost-ctrl.c nvidia/fence.c runtime/hosversion.c runtime/pad.c
'''.split()


def build(work):
    archive = TPR / 'libnx-4.9.0.tar.gz'
    if hashlib.sha256(archive.read_bytes()).hexdigest() != DIGEST:
        raise SystemExit('libnx source archive does not match v4.9.0')
    with tarfile.open(archive, 'r:gz') as tar:
        tar.extractall(work, filter='data')
    root = work / ('libnx-' + LIBNX)
    if (TPR / 'libnx-LICENSE').read_bytes() != (root / 'LICENSE.md').read_bytes():
        raise SystemExit('libnx LICENSE mismatch')
    patch = TPR / 'buffer-clang.patch'
    subprocess.run(['git', 'apply', '--no-index', '--unidiff-zero', patch], cwd=root, check=True, timeout=30)
    nx = root / 'nx'
    output = Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-game'
    output.mkdir(exist_ok=True)
    common = ['-ffreestanding', '-fPIE', '-fno-stack-protector', '-fno-unwind-tables',
              '-fvisibility=hidden', '-ffunction-sections', '-fdata-sections', '-mno-outline-atomics',
              '-std=gnu11', '-O1', '-Wno-c2x-extensions']
    fingerprint = hashlib.sha256((DIGEST + ' '.join(common)).encode())
    fingerprint.update(patch.read_bytes())
    fingerprint.update(subprocess.check_output(['clang', '--version']))
    for header in sorted((HERE / 'include').rglob('*.h')):
        fingerprint.update(header.read_bytes())
    cache = output / ('objects-' + fingerprint.hexdigest()[:16])
    cache.mkdir(exist_ok=True)

    def compile_source(source):
        dep = source.is_relative_to(nx)
        name = source.name + '.o'
        obj = work / name
        if dep and (cache / name).is_file():
            return cache / name
        print('Compiling', source.name, flush=True)
        flags = ['-I', TPR]
        if source.suffix == '.c':
            flags = [*common, '-I', HERE / 'include',
                     '-I', nx / 'include/switch', '-I', nx / 'include', '-I', nx / 'source']
            if source.parent == HERE:
                flags += ['-O2', '-Wall', '-Wextra', '-Werror']
        subprocess.run(['clang', *flags, '-c', source, '-o', obj], cwd=work, check=True, timeout=1200)
        if dep:
            obj.replace(cache / name)
            return cache / name
        return obj

    sources = [*(nx / 'source' / f for f in UNITS), HERE / 'start.S', HERE / 'runtime.c', HERE / 'game.c']
    with ThreadPoolExecutor(max_workers=2) as pool:
        objects = list(pool.map(compile_source, sources))
    elf = work / 'StarTide.elf'
    nro = work / 'StarTide.nro'
    subprocess.run(['ld.lld', '-static', '--gc-sections', '-T', HERE / 'guest.ld', *objects, '-o', elf],
                   check=True, cwd=work, timeout=100)
    subprocess.run(['llvm-objcopy', '-O', 'binary', elf, nro], check=True, cwd=work, timeout=100)
    data = nro.read_bytes()
    if data[8:20] != b'HOMEBREWNRO0' or struct.unpack_from('<I', data, 24)[0] != len(data):
        raise SystemExit('Invalid NRO header or size')
    for path in (elf, nro):
        path.replace(output / path.name)
    print(hashlib.sha256(data).hexdigest(), output / nro.name)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='star-tide-') as name:
        build(Path(name))
