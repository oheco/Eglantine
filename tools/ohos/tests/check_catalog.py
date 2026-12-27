#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
from contextlib import contextmanager
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess
import tempfile
from threading import Thread
import zipfile


WORKSPACE = Path(__file__).resolve().parents[4]
VERSION = '1.1.0-ohos.1'
PLATFORM = 'ohos-arm64'


def sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


@contextmanager
def serve(routes):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            path = routes.get(self.path)
            if not path:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Length', str(path.stat().st_size))
            self.end_headers()
            with path.open('rb') as source:
                shutil.copyfileobj(source, self.wfile)

    with ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        thread = Thread(target=server.serve_forever)
        thread.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}'
        finally:
            server.shutdown()
            thread.join()


def verified_digest(archive):
    digest = sha256(archive)
    if archive.with_name(archive.name + '.sha256').read_text().split() != [digest, archive.name]:
        raise SystemExit('The developer archive does not match its checksum')
    return digest


def descriptor(archive, base, project):
    digest = verified_digest(archive)
    package = {
        'schema_version': 5, 'name': 'eglantine',
        'description': 'Eglantine 模拟器命令行开发预览，支持在 ARM64 上运行可信自制程序并导出离屏画面。',
        'notes': '用 eglantine --self-test 验证 NX2，或传入 --nro 文件、--exefs 目录。仅支持明文自制程序，'
                 '使用 Vulkan 离屏窗口和临时存档，退出后不保留配置。依赖 Python 3 和可执行的私有临时目录。',
        'upstream': 'https://github.com/Eglantine-Community/Eglantine',
        'repository': 'https://github.com/oheco/Eglantine', 'license': 'GPL-3.0-or-later',
        'maintainers': [{'github': 'kdada', 'name': 'Guo Wei'}], 'latest': {PLATFORM: VERSION},
        'versions': [{'version': VERSION, 'upstream_version': '1.1.0',
                      'dependencies': [{'name': 'python3', 'version_basis': 'upstream',
                                        'constraint': '>=3.12, <4', 'platforms': [PLATFORM]}],
                      'artifacts': {PLATFORM: {'url': base + '/eglantine.tar.gz', 'sha256': digest,
                                               'size': archive.stat().st_size, 'format': 'tar.gz',
                                               'strip_components': 1, 'binaries': {'eglantine': 'bin/eglantine'}}}}]}
    if project:
        package['versions'][0]['projects'] = {'app': {
            'description': 'Eglantine 鸿蒙图形应用工程，含 ARM64 模拟器核心，供本机开发签名。',
            'url': base + '/app.zip', 'sha256': verified_digest(project), 'size': project.stat().st_size,
            'format': 'zip', 'strip_components': 1}}
    return package


def verify_export(project, directory, build_name, work):
    here = Path(__file__).resolve().parents[1]
    app = runpy.run_path(str(here / 'hap.py'))
    core = runpy.run_path(str(here / 'core/run.py'))['build_directory'](build_name)
    fixture = core / 'bin/ohos_metadata_test'
    modules = {name: directory / 'entry' / app['ABI'] / name for name in (app['CORE'], app['PRESENTER'])}
    notices = {}
    with zipfile.ZipFile(project) as archive:
        for member in archive.namelist():
            relative = member.removeprefix('Eglantine/')
            path = directory / relative
            if (relative == member or not path.resolve().is_relative_to(directory) or path.is_symlink() or
                    not path.is_file() or sha256(path) != hashlib.sha256(archive.read(member)).hexdigest()):
                raise SystemExit(f'Exported file differs from the original: {relative}')
            if relative.startswith('entry/src/main/resources/rawfile/'):
                notices[relative.removeprefix('entry/src/main/')] = sha256(path)
    for member in app['PROJECT_FILES']:
        if sha256(directory / member) != sha256(app['SOURCE'] / member):
            raise SystemExit(f'Exported host source differs from the checkout: {member}')
    if 'resources/rawfile/vtx-hle/NOTICE' not in notices or 'resources/rawfile/LICENSE.txt' not in notices:
        raise SystemExit('Export is missing the project licenses')
    if (directory / app['DEMO']).is_file() != ('resources/rawfile/licenses/libnx/LICENSE' in notices):
        raise SystemExit('The guest image and libnx license must be exported together')
    tools = app['command_line_tools']()
    reader = tools / 'sdk/default/openharmony/native/llvm/bin/llvm-readelf'
    app['link_tools'](directory, tools)
    scratch = work / 'rebuild'
    scratch.mkdir()
    hap = app['assemble'](directory, tools, scratch)
    app['verify'](hap, modules, reader, notices)
    app['check_native'](hap, modules, scratch, work / 'native-test.log', fixture)
    print('DevEco export PASS: sources, ARM64 modules, offline build and N-API', flush=True)


def check(work, archive, packages, manager, project, build_name):
    client = shutil.which('oo')
    if not client or not shutil.which('go'):
        raise SystemExit('Native oo and Go are required')
    catalog = work / 'catalog'
    for folder in ('packages', 'scripts', 'site', 'schema'):
        shutil.copytree(packages / folder, catalog / folder)
    root = work / 'oo root'
    env = dict(PATH=os.environ['PATH'], HOME=str(work), TMPDIR=str(work), LANG='C.UTF-8',
               XDG_CACHE_HOME=str(work / 'cache'), XDG_CONFIG_HOME=str(work / 'config'),
               XDG_DATA_HOME=str(work / 'data'), OHECO_ROOT=str(root), OHECO_NO_AUTO_UPDATE='1',
               OHECO_SOURCE=str(manager), GOPROXY='off', GOTOOLCHAIN='local',
               CGO_ENABLED='0', GOMAXPROCS='2',
               GOCACHE=str(Path(os.environ['XDG_CACHE_HOME']) / 'go-build'),
               HTTP_PROXY='socks5://127.0.0.1:10808', HTTPS_PROXY='socks5://127.0.0.1:10808',
               NO_PROXY='localhost,127.0.0.1')

    def run(*cmd, cwd=work, settings=env, timeout=180):
        result = subprocess.run(cmd, env=settings, cwd=cwd, timeout=timeout, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        print(result.stdout[-1600:], flush=True)
        result.check_returncode()
        return result.stdout

    def require(condition, reason):
        if not condition:
            raise SystemExit(reason)

    exported = work / 'Eglantine App'
    routes = {'/eglantine.tar.gz': archive}
    if project:
        routes['/app.zip'] = project
    with serve(routes) as files:
        package = descriptor(archive, files, project)
        entry = catalog / 'packages/eglantine.json'
        if entry.is_file():
            existing = json.loads(entry.read_text())
            release = next(v for v in existing['versions'] if v['version'] == VERSION)
            if project and 'app' not in release.get('projects', {}):
                raise SystemExit('Missing app project in catalog')
            artifacts = [(release['artifacts'][PLATFORM], archive, '/eglantine.tar.gz')]
            if project:
                artifacts.append((release['projects']['app'], project, '/app.zip'))
            for record, path, endpoint in artifacts:
                if record['sha256'] != verified_digest(path) or record['size'] != path.stat().st_size:
                    raise SystemExit('The release archive differs from the catalog')
                record['url'] = files + endpoint
            package = existing
        with entry.open('w') as out:
            json.dump(package, out)
        run('sh', 'scripts/build.sh', cwd=catalog, timeout=360)
        run('node', 'scripts/test-site.cjs', cwd=catalog)
        index = catalog / 'public/index/v6/index.json'
        with serve({'/index.json': index}) as registry:
            env['OHECO_INDEX_URL'] = registry + '/index.json'
            run(client, 'update')
            require('eglantine' in run(client, 'search', 'eglantine'), 'Missing development entry')
            plan = run(client, 'install', 'eglantine', '--dry-run')
            require('python3@' in plan and not (root / 'packages/eglantine').exists(), 'Bad dry run')
            if project:
                export = [client, 'export', 'eglantine@' + VERSION, 'app', '--output', exported]
                plan = run(*export, '--install', '--dry-run')
                require('Dry run:' in plan and not exported.exists(), 'Export dry run changed the project')
                run(*export)
            run(client, 'install', 'eglantine', '-y', timeout=960)
    run(client, 'switch', 'eglantine', VERSION)
    installed = root / 'packages/eglantine' / VERSION
    launcher = root / 'bin/eglantine'
    versioned = root / 'bin' / ('eglantine@' + VERSION)
    runtime = dict(env, PATH=os.pathsep.join([str(root / 'bin'), '/usr/bin', '/bin']))
    require(shutil.which('python3', path=runtime['PATH']) == str(root / 'bin/python3'),
            'Missing Python dependency')
    require('Eglantine 1.1.0' in run(versioned, '--version', settings=runtime), 'Wrong version')
    frame = work / 'window.png'
    text = run(launcher, '--self-test', '--capture', frame, settings=runtime)
    require('clock_pixels=57600 mismatches=0' in text and 'nx2=1 frequency=31250000' in text,
            'NX2 display or clock mismatch')
    print('Consumer PNG SHA256', sha256(frame), flush=True)
    for mode, name, nx2 in (('--exefs', 'nx2', 1), ('--nro', 'clock.nro', 0)):
        text = run(versioned, mode, installed / 'samples' / name, settings=runtime)
        require(f'homebrew_load=PASS nx2={nx2}' in text and 'homebrew_exit=normal' in text,
                'Installed guest failed')
    run(client, 'remove', 'eglantine', '--autoremove', '-y')
    require(not any(os.path.lexists(p) for p in (launcher, versioned, installed, root / 'bin/python3')),
            'Installation residue after removal')
    print('Local catalog PASS: isolated install, dependency, offline switch, two entries and removal')
    if project:
        verify_export(project, exported, build_name, work)


def main():
    parser = argparse.ArgumentParser(description='Rehearse oo installation using a temporary local index')
    parser.add_argument('archive', type=Path)
    parser.add_argument('--packages', type=Path, default=WORKSPACE / 'oheco-packages')
    parser.add_argument('--manager', type=Path, default=WORKSPACE / 'oheco')
    parser.add_argument('--project', type=Path, help='Rebuild a trusted ZIP created by hap.py --export-project')
    parser.add_argument('--build-name', default='build', help='Select the metadata generator for the project test')
    options = parser.parse_args()
    if platform.system() != 'HarmonyOS' or platform.machine() != 'aarch64':
        parser.error('Native HarmonyOS ARM64 required')
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine oo ') as temp:
        check(Path(temp), options.archive.resolve(strict=True), options.packages.resolve(strict=True),
              options.manager.resolve(strict=True), options.project.resolve(strict=True) if options.project else None,
              options.build_name)


if __name__ == '__main__':
    main()
