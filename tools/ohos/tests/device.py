#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile
from time import gmtime, strftime


HERE = Path(__file__).resolve().parent
CATALOG = runpy.run_path(str(HERE / 'check_catalog.py'))
HAP = runpy.run_path(str(HERE.parent / 'hap.py'))
BUNDLE = 'org.oheco.eglantine'


def local_target(device):
    return bool(re.fullmatch(r'127\.0\.0\.1:[1-9][0-9]{0,4}', device)) and int(device.split(':')[1]) <= 65535


def preflight(device, update_from=None):
    def hdc(*args):
        return subprocess.check_output(['hdc', *args], text=True, timeout=20).strip()

    if not local_target(device) or hdc('list', 'targets').splitlines().count(device) != 1:
        raise SystemExit('The selected local HDC target must be connected exactly once')
    if hdc('-t', device, 'shell', 'param', 'get', 'const.product.devicetype') != '2in1':
        raise SystemExit('Expected a 2in1 device')
    api = hdc('-t', device, 'shell', 'param', 'get', 'const.ohos.apiversion')
    if not api.isdigit() or int(api) < 26:
        raise SystemExit('Expected an SDK 26 or newer device')
    packages = hdc('-t', device, 'shell', 'bm', 'dump', '-a')
    if len(packages.splitlines()) < 2 or 'error:' in packages.lower():
        raise SystemExit('Cannot inspect installed bundles; no change made')
    if update_from is None:
        if BUNDLE in packages:
            raise SystemExit('Existing installation detected; no change made')
    else:
        if BUNDLE not in packages:
            raise SystemExit('The selected development build is not installed')
        dump = hdc('-t', device, 'shell', 'bm', 'dump', '-n', BUNDLE)
        installed = json.loads(dump[dump.index('{'):dump.rindex('}') + 1])
        app = installed.get('applicationInfo', {})
        if (app.get('bundleName') != BUNDLE or app.get('debug') is not True or
                installed.get('versionCode') != update_from or installed.get('versionName') != '1.1.0'):
            raise SystemExit('Unexpected installed application or version; no change made')
        print('Updating the specified debug build:', update_from, flush=True)
    print('Local 2in1 target ready, API', api, flush=True)


def install(work, project, digest, device, update_from):
    tools = HAP['command_line_tools']()
    client = shutil.which('oo')
    cli = shutil.which('devecocli')
    if not client or not cli or not shutil.which('node'):
        raise SystemExit('Install oo 0.13 or newer, Node.js and the official DevEco CLI first')
    env = dict(os.environ, OHECO_ROOT=str(work / 'oo'), OHECO_NO_AUTO_UPDATE='1',
               COMMAND_LINE_TOOL_PATH=str(tools), OHECO_DEVECOCLI=cli,
               HTTP_PROXY='socks5://127.0.0.1:10808', HTTPS_PROXY='socks5://127.0.0.1:10808',
               NO_PROXY='localhost,127.0.0.1')
    with CATALOG['serve']({'/app.zip': project}) as files:
        package = {
            'schema_version': 4, 'name': 'eglantine', 'description': 'Local device acceptance',
            'upstream': 'https://github.com/Eglantine-Community/Eglantine',
            'repository': 'https://github.com/oheco/Eglantine', 'license': 'GPL-3.0-or-later',
            'maintainers': [{'github': 'kdada'}], 'latest': {'ohos-arm64': CATALOG['VERSION']},
            'versions': [{'version': CATALOG['VERSION'], 'upstream_version': '1.1.0', 'projects': {
                'app': {'url': files + '/app.zip', 'sha256': digest, 'size': project.stat().st_size,
                        'format': 'zip', 'strip_components': 1}}}]}
        index = work / 'index.json'
        index.write_text(json.dumps({'schema_version': 6, 'packages': [package],
                                     'generated_at': strftime('%Y-%m-%dT%H:%M:%SZ', gmtime())}))
        with CATALOG['serve']({'/index.json': index}) as registry:
            env['OHECO_INDEX_URL'] = registry + '/index.json'
            subprocess.run([client, 'update'], cwd=work, env=env, check=True, timeout=30)
            preflight(device, update_from)
            subprocess.run([client, 'export', 'eglantine', 'app', '--output', work / 'app',
                            '--install', '--device', device, '--product', 'default', '-y'],
                           cwd=work, env=env, check=True, timeout=1800)
    print('Local HDC installation PASS:', BUNDLE)


def main():
    parser = argparse.ArgumentParser(description='Sign and install a trusted Eglantine project on this computer')
    parser.add_argument('project', type=Path)
    parser.add_argument('--sha256', required=True, help='Previously verified project ZIP digest')
    parser.add_argument('--device', required=True, help='Explicit authorized loopback target, 127.0.0.1:PORT')
    parser.add_argument('--install', action='store_true', help='Use official developer signing and install')
    parser.add_argument('--update-from', type=int, help='Permit an update of this exact installed debug versionCode')
    args = parser.parse_args()
    if not local_target(args.device):
        parser.error('Expected an explicit local HDC target')
    project = args.project.resolve(strict=True)
    if CATALOG['verified_digest'](project) != args.sha256:
        parser.error('Unexpected project digest')
    if not args.install:
        preflight(args.device, args.update_from)
        return
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-device-') as name:
        install(Path(name), project, args.sha256, args.device, args.update_from)


if __name__ == '__main__':
    main()
