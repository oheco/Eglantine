#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import hashlib
import json
import os
from pathlib import Path
import subprocess
import tarfile


ROOT = Path(__file__).resolve().parents[3]
INPUT = ROOT / 'tpr' / 'ohos'


def prepare(work):
    upstream = json.loads((ROOT / 'cpmfile.json').read_text())
    sources = {}
    for folder in (INPUT, INPUT / 'core'):
        for name, spec in json.loads((folder / 'sources.json').read_text()).items():
            pin = upstream[name]
            archive = folder / spec['archive']
            with archive.open('rb') as src:
                checksum = hashlib.file_digest(src, 'sha256')
                src.seek(0)
                if (checksum.hexdigest() != spec['sha256'] or
                        hashlib.file_digest(src, 'sha512').hexdigest() != pin['hash']):
                    raise SystemExit(f'Source integrity failure: {archive}')
            patches = [ROOT / '.patch' / name / p for p in spec.get('patches', [])]
            if 'patch' in spec:
                patches.append(folder / spec['patch'])
            for patch in patches:
                checksum.update(patch.read_bytes())
            cache = work / (name + '-' + checksum.hexdigest()[:16])
            stamp = cache / '.ready'
            if not stamp.exists():
                cache.mkdir(parents=True, exist_ok=True)
                print('Preparing', name, pin['version'], flush=True)
                with tarfile.open(archive, 'r|*') as tar:
                    tar.extractall(cache, filter='data')
                children = list(cache.iterdir())
                if len(children) != 1 or not children[0].is_dir():
                    raise SystemExit(f'Expected a single directory in {archive}')
                for patch in patches:
                    subprocess.run(['git', 'apply', '--whitespace=nowarn', str(patch)],
                                   check=True, cwd=children[0])
                stamp.write_text(children[0].name)
            source = cache / stamp.read_text()
            if not source.is_dir() or source.resolve().parent != cache.resolve():
                raise SystemExit(f'Invalid cache entry: {source}')
            sources[pin.get('package', name)] = source
    return sources


def configure_inputs(work):
    sources = prepare(work / 'sources')
    settings = {'CPM_SOURCE_CACHE': work / 'cpm', 'YUZU_TZDB_PATH': sources['nx_tzdb']}
    for package, path in sources.items():
        settings[f'{package}_CUSTOM_DIR'] = path
    config = work / 'inputs.cmake'
    with config.open('w') as stream:
        for name, path in settings.items():
            if ']==]' in str(path):
                raise ValueError(f'Unsupported CMake path: {path}')
            print(f'set({name} [==[{path}]==] CACHE PATH "" FORCE)', file=stream)
        for name in ('EGLANTINE_OFFLINE', 'CPMUTIL_FORCE_BUNDLED', 'FETCHCONTENT_FULLY_DISCONNECTED',
                     'DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT'):
            print(f'set({name} ON CACHE BOOL "" FORCE)', file=stream)
    return config


if __name__ == '__main__':
    print(configure_inputs(Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-1.1.0-core'))
