import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import secrets
import shutil
import subprocess
import tempfile
import zipfile


SOURCE = Path(__file__).resolve().parents[2] / 'ohos'
PRESENTER = 'libeglantine_presenter.so'
CORE = 'libeglantine_core.so'
ABI = 'libs/arm64-v8a/'
DEMO = 'entry/src/main/cpp/StarTide.nro'
PROJECT_FILES = (
    'AppScope/app.json5', 'AppScope/resources/base/element/string.json',
    'AppScope/resources/base/media/eglantine.png', 'hvigor/hvigor-config.json5',
    'build-profile.json5', 'hvigorfile.ts', 'oh-package.json5',
    'entry/build-profile.json5', 'entry/hvigorfile.ts', 'entry/oh-package.json5',
    'entry/src/main/module.json5', 'entry/src/main/resources/base/element/color.json',
    'entry/src/main/resources/base/media/star_tide.png', 'entry/src/main/cpp/demo.S.in',
    'entry/src/main/resources/base/profile/main_pages.json',
    'entry/src/main/ets/entryability/EntryAbility.ets', 'entry/src/main/ets/pages/Index.ets',
    'entry/src/main/cpp/CMakeLists.txt', 'entry/src/main/cpp/host.cpp', 'entry/src/main/cpp/core_api.h',
    'entry/src/main/cpp/keyboard.h', 'entry/src/main/cpp/keyboard_port.h',
    'entry/src/main/cpp/window_frame.h', 'entry/src/main/cpp/types/libeglantine_host/Index.d.ts',
    'entry/src/main/cpp/types/libeglantine_host/oh-package.json5',
)


def command_line_tools():
    launcher = shutil.which('hvigorw')
    if not launcher:
        raise SystemExit('Install command-line-tools with oo and put hvigorw on PATH.')
    root = Path(launcher).resolve().parents[1]
    if not (root / 'hvigor/hvigor/bin/hvigor.js').is_file():
        raise SystemExit(f'Expected the oo command-line-tools package at {root}')
    return root


def check_library(elf, name, reader):
    output = subprocess.check_output(
        [reader, '--file-header', '--dyn-syms', '--section-headers', '--wide', '-'], input=elf
    ).decode()
    if not re.search(r'Machine:\s+AArch64', output) or not re.search(r'Type:\s+DYN', output):
        raise SystemExit(f'{name} must be an AArch64 shared library')
    if name in (PRESENTER, CORE):
        if re.search(r'\]\s+\.codesign\s+', output):
            raise SystemExit(f'Unexpected terminal signature in packaged {name}')
        symbols = (('eglantine_present', 'eglantine_keyboard_v1') if name == PRESENTER else
                   ('eglantine_boot_clock_v1', 'eglantine_run_homebrew_v1',
                     'eglantine_run_game_v3', 'eglantine_library_v1'))
        for symbol in symbols:
            if not re.search(rf'FUNC\s+GLOBAL\s+DEFAULT\s+\d+\s+{symbol}$', output, re.M):
                raise SystemExit(f'{name} does not export {symbol}')
    else:
        for symbol in ('napi_module_register', 'napi_queue_async_work', 'dlopen', 'dlsym',
                       'OH_NativeWindow_CreateNativeWindowFromSurfaceId',
                       'OH_NativeWindow_DestroyNativeWindow'):
            if not re.search(rf'\bUND\s+{symbol}\b', output):
                raise SystemExit(f'{name} does not reference {symbol}')


def library_digest(elf, reader):
    code = subprocess.check_output([reader.with_name('llvm-objcopy'), '-O', 'binary',
                                    '--only-section=.text', '--only-section=.rodata', '-', '-'], input=elf)
    if not code:
        raise SystemExit('Empty native code')
    return hashlib.sha256(code).hexdigest()


def link_tools(project, tools):
    modules = project / 'node_modules/@ohos'
    modules.mkdir(parents=True)
    for package in ('hvigor', 'hvigor-ohos-plugin'):
        (modules / package).symlink_to(tools / 'hvigor' / package, target_is_directory=True)
    local = project / 'entry/oh_modules'
    local.mkdir()
    (local / 'libeglantine_host.so').symlink_to('../src/main/cpp/types/libeglantine_host',
                                                target_is_directory=True)


def stage(project, tools, modules_to_pack, reader, with_game=False):
    for member in PROJECT_FILES:
        source = SOURCE / member
        if not source.resolve(strict=True).is_relative_to(SOURCE.parent):
            raise SystemExit(f'Unexpected project source path: {member}')
        target = project / member
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    link_tools(project, tools)
    for name, source in modules_to_pack.items():
        lib = project / 'entry' / ABI / name
        lib.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([reader.with_name('llvm-objcopy'), '--remove-section=.codesign', source, lib],
                       check=True)
        check_library(lib.read_bytes(), lib.name, reader)
    notices = {}
    if CORE in modules_to_pack:
        packaging = runpy.run_path(str(Path(__file__).with_name('stage.py')))
        if with_game:
            guest = Path(__file__).parent / 'guest/build.py'
            subprocess.run(['python3', '-I', guest], check=True, timeout=600)
            image = Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-game/StarTide.nro'
            if image.is_symlink() or not 128 < image.stat().st_size <= 64 * 1024 * 1024:
                raise SystemExit('Unexpected demo image')
            shutil.copyfile(image, project / DEMO)
        with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-licenses-') as name:
            sources = packaging['notices'](Path(name))
            sources.update({
                'docs/HarmonyOS.mdx': SOURCE.parent / 'docs/build/HarmonyOS.mdx',
                'docs/HarmonyOS-guest.mdx': SOURCE.parent / 'docs/build/HarmonyOS-guest.mdx',
                'docs/inputs.json': SOURCE.parent / 'tpr/ohos/sources.json',
                'docs/core-inputs.json': SOURCE.parent / 'tpr/ohos/core/sources.json',
                'docs/dav1d-inputs.json': SOURCE.parent / 'tpr/ohos/dav1d/sources.json',
                'docs/llvm-inputs.json': SOURCE.parent / 'tpr/ohos/llvm/inputs.json',
            })
            if with_game:
                sources['licenses/libnx/LICENSE'] = SOURCE.parent / 'tpr/ohos/guest/libnx-LICENSE'
            sources['LICENSE.txt'] = SOURCE.parent / 'LICENSE.txt'
            sources['vtx-hle/NOTICE'] = SOURCE.parent / 'vtx-hle/NOTICE'
            for path, source in sources.items():
                member = 'resources/rawfile/' + path
                target = project / 'entry/src/main' / member
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, target)
                notices[member] = packaging['sha256'](source)
    return notices


def export_project(project, notices, scratch, release_dir=None):
    members = [*PROJECT_FILES, 'entry/' + ABI + PRESENTER, 'entry/' + ABI + CORE]
    if (project / DEMO).is_file():
        members.append(DEMO)
    members.extend('entry/src/main/' + name for name in notices)
    archive = scratch / 'eglantine-app.zip'
    with zipfile.ZipFile(archive, 'x', compression=zipfile.ZIP_DEFLATED) as package:
        for member in sorted(members):
            path = project / member
            if path.resolve(strict=True) != path or not path.is_file():
                raise SystemExit(f'Expected a regular staged project file: {member}')
            data = path.read_bytes()
            if member in PROJECT_FILES and path.suffix != '.png':
                if re.search(rb'signingConfig|storePassword|keyPassword|BEGIN .*PRIVATE KEY|'
                             rb'/storage/Users/|/data/storage/|[A-Za-z]:[\\/].*sdk', data, re.I):
                    raise SystemExit(f'Local signing or SDK settings found in {member}')
            info = zipfile.ZipInfo('Eglantine/' + member)
            info.external_attr = 0o100644 << 16
            package.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=5)
    with zipfile.ZipFile(archive) as package:
        if package.testzip() or len({name.casefold() for name in package.namelist()}) != len(members):
            raise SystemExit('Invalid or ambiguous project archive')
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    root = release_dir or Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-local'
    root.mkdir(parents=True, exist_ok=True)
    result = root / ('eglantine-app-1.1.0-ohos.1.zip' if release_dir else
                     f'eglantine-app-1.1.0-ohos-dev-{digest[:16]}.zip')
    if result.exists():
        if result.is_symlink() or hashlib.sha256(result.read_bytes()).hexdigest() != digest:
            raise SystemExit('Conflicting project archive')
    else:
        with result.open('xb') as dest, archive.open('rb') as src:
            shutil.copyfileobj(src, dest)
    checksum = result.with_suffix('.zip.sha256')
    line = f'{digest}  {result.name}\n'
    if checksum.exists():
        if checksum.is_symlink() or checksum.read_text() != line:
            raise SystemExit('Conflicting project checksum')
    else:
        with checksum.open('x') as out:
            out.write(line)
    print('DevEco project:', result)
    print('Project SHA-256:', digest)


def assemble(project, tools, scratch):
    node = tools / 'node/bin'
    sdk = tools / 'sdk/default/openharmony'
    paths = [node, sdk / 'native/llvm/bin', sdk / 'native/build-tools/cmake/bin',
             sdk / 'toolchains', sdk / 'toolchains/lib', '/usr/bin', '/bin']
    home = scratch / 'home'
    home.mkdir()
    env = dict(PATH=os.pathsep.join(map(str, paths)), HOME=str(home), TMPDIR=str(scratch),
               NODE_HOME=str(node), NODE_PATH=str(project / 'node_modules'), LANG='en_US.UTF-8',
               DEVECO_SDK_HOME=str(tools / 'sdk'), HVIGOR_USER_HOME=str(home / '.hvigor'),
               OHPM_USER_HOME=str(home / '.ohpm'), npm_config_offline='true',
               HTTP_PROXY='socks5h://127.0.0.1:10808', HTTPS_PROXY='socks5h://127.0.0.1:10808')
    command = [node / 'node', tools / 'hvigor/hvigor/bin/hvigor.js', '--mode', 'module',
               '-p', 'module=entry@default', '-p', 'product=default', '-p', 'buildMode=debug',
               'assembleHap', '--no-daemon', '--no-incremental', '--stacktrace']
    log = project / 'hvigor.log'
    print(f'Build log: {log}', flush=True)
    with log.open('wb') as stream:
        result = subprocess.run(command, cwd=project, env=env, stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        raise SystemExit(f'Hvigor failed ({result.returncode}): {log}')
    return project / 'entry/build/default/outputs/default/entry-default-unsigned.hap'


def verify(hap, modules, reader, notices):
    with zipfile.ZipFile(hap) as package:
        module = json.loads(package.read('module.json'))
        if module['app']['bundleName'] != 'org.oheco.eglantine' or not package.read('ets/modules.abc'):
            raise SystemExit('Bad bundle or empty ArkTS bytecode')
        permissions = [item['name'] for item in module['module'].get('requestPermissions', [])]
        if sorted(permissions) != ['ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY',
                                   'ohos.permission.kernel.EXEMPT_ANONYMOUS_EXECUTABLE_MEMORY']:
            raise SystemExit('Unexpected permissions in the 2in1 Dynarmic development build')
        if not package.getinfo(ABI + 'libc++_shared.so').file_size:
            raise SystemExit('Missing C++ runtime')
        for member, digest in notices.items():
            if hashlib.sha256(package.read(member)).hexdigest() != digest:
                raise SystemExit(f'Packaged license differs from the original: {member}')
        if notices:
            print('Verified license and attribution files:', len(notices))
        host = 'libeglantine_host.so'
        check_library(package.read(ABI + host), host, reader)
        if 'resources/rawfile/licenses/libnx/LICENSE' in notices:
            demo = hap.parents[5] / DEMO
            data = demo.read_bytes()
            if data[8:20] != b'HOMEBREWNRO0' or data not in package.read(ABI + host):
                raise SystemExit('Missing or changed demo in the packaged host')
            print('Embedded Star Tide:', hashlib.sha256(data).hexdigest())
        for name in (PRESENTER, CORE):
            if (ABI + name in package.namelist()) != (name in modules):
                raise SystemExit(f'Packaged {name} does not match the requested build')
        for name, source in modules.items():
            library = package.read(ABI + name)
            check_library(library, name, reader)
            actual = library_digest(library, reader)
            if actual != library_digest(source.read_bytes(), reader):
                raise SystemExit(f'Packaged {name} code and read-only data differ from the input')
            print(name, 'code and read-only data SHA-256:', actual)
        if package.testzip():
            raise SystemExit('HAP CRC mismatch')
    print('Modules:', ', '.join(modules) or 'not connected')
    print('Unsigned HAP:', hap)
    print('SHA-256:', hashlib.sha256(hap.read_bytes()).hexdigest())


def check_native(hap, modules, scratch, log, fixture=None):
    tests = SOURCE / 'tests'
    libraries = ['libc++_shared.so', 'libeglantine_host.so', *modules]
    with zipfile.ZipFile(hap) as package:
        for name in libraries:
            (scratch / (name + '.input')).write_bytes(package.read(ABI + name))
    subprocess.run(['clang++', '-std=c++17', '-fPIC', '-shared', tests / 'consumer.cpp',
                    '-lace_napi.z', '-lnative_image', '-lnative_buffer', '-lnative_window',
                    '-o', 'consumer.so.linked'],
                   cwd=scratch, check=True)
    subprocess.run(['llvm-objcopy', '--remove-section=.codesign', 'consumer.so.linked',
                    'consumer.so.input'], cwd=scratch, check=True)
    for name in [*libraries, 'consumer.so']:
        subprocess.run(['binary-sign-tool', 'sign', '-selfSign', '1', '-inFile', name + '.input',
                        '-outFile', name], cwd=scratch, check=True)
    env = dict(PATH=os.environ['PATH'], HOME=str(scratch), TMPDIR=str(scratch),
               LD_LIBRARY_PATH=str(scratch))
    command = ['node', tests / 'check_host.mjs', 'connected' if PRESENTER in modules else 'unconnected']
    if CORE in modules:
        with zipfile.ZipFile(hap) as package:
            if 'resources/rawfile/licenses/libnx/LICENSE' in package.namelist():
                shutil.copyfile(hap.parents[5] / DEMO, scratch / 'StarTide.nro')
        guest_dir = scratch / 'guest files'
        guest_dir.mkdir()
        fixture = fixture or modules[CORE].with_name('ohos_metadata_test')
        subprocess.run([fixture], cwd=guest_dir, check=True, timeout=30,
                       env=dict(PATH=os.environ['PATH'], HOME=str(scratch), TMPDIR=str(scratch)))
        subprocess.run(['clang', '-c', Path(__file__).resolve().parent / 'tests/cancel.S',
                        '-o', 'cancel.o'], cwd=scratch, check=True, timeout=30)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=.text', 'cancel.o',
                        'cancel.bin'], cwd=scratch, check=True, timeout=30)
        command.append('core')
    print(f'Native test log: {log}', flush=True)
    with log.open('wb') as stream:
        subprocess.run(command, cwd=scratch, env=env, check=True, timeout=480 if CORE in modules else 30,
                       stdout=stream, stderr=subprocess.STDOUT)
    lines = log.read_text(errors='replace').splitlines()
    if CORE in modules:
        if lines.count('clock_boot=PASS renderer=vulkan nx2=1 frequency=31250000') != 2:
            raise SystemExit(f'Missing NX2 guest results: {log}')
        if lines.count('clock_composite=PASS source=32x18') != 2:
            raise SystemExit(f'Missing guest framebuffer submissions: {log}')
        if (not any(line.startswith('Homebrew handles: PASS ') for line in lines) or
                not any(line.startswith('homebrew_load=PASS nx2=0 renderer=vulkan ') for line in lines) or
                not any(line.startswith('homebrew_load=PASS nx2=1 renderer=vulkan ') for line in lines) or
                'Running cancellation: PASS guest marker and restart' not in lines or
                'guest_cancel=running' not in lines or lines.count('homebrew_exit=normal frames=0') != 4):
            raise SystemExit(f'Missing homebrew run results: {log}')
        if [line for line in lines if line.startswith('clock_hid_window ')] != [
                'clock_hid_window a=1 up=1', 'clock_hid_window a=0 up=0']:
            raise SystemExit(f'Window keys did not reach the emulated controller: {log}')
        streams = [int(match[1]) for line in lines
                   if (match := re.fullmatch(r'clock_audio device_frames=(\d+) played=960', line))]
        if len(streams) != 2 or min(streams) < 960:
            raise SystemExit(f'Missing OHAudio callback frames: {log}')
        if not any(line.startswith('Game library: PASS') for line in lines) or not any(
                line.startswith('Game session: PASS') for line in lines):
            raise SystemExit(f'Missing game library and session tests: {log}')
        if (scratch / 'StarTide.nro').exists() and not any(line.startswith('Star Tide: PASS') for line in lines):
            raise SystemExit(f'Missing guest presentation test: {log}')
    if PRESENTER in modules:
        if ('InputCommon keyboard port 0: PASS' not in lines or
                any('GetButton: Invalid' in line for line in lines)):
            raise SystemExit(f'Keyboard port validation failed: {log}')
        if (lines.count('dynarmic_guest=PASS gray_steps=12') != 2 or
                sum(line.startswith('ohos_surface=PASS size=320x180 ') for line in lines) != 2):
            raise SystemExit(f'Expected two guest computations and two Vulkan submissions: {log}')
    print('N-API consumer surface checks passed')


def main():
    parser = argparse.ArgumentParser(description='Build an unsigned Eglantine HAP offline.')
    parser.add_argument('--presenter', type=Path, help=f'absolute path to {PRESENTER}')
    parser.add_argument('--core', type=Path, help=f'absolute path to {CORE}')
    parser.add_argument('--check-native', action='store_true',
                        help='Self-sign temporary ELF copies for a local Node N-API smoke test')
    parser.add_argument('--export-project', action='store_true',
                        help='Also create a relocatable DevEco project with the two ARM64 libraries')
    parser.add_argument('--release-dir', type=Path, help='Store the versioned project ZIP in this directory')
    parser.add_argument('--with-game', action='store_true', help='Build and embed the playable Star Tide NRO')
    args = parser.parse_args()
    if args.core and not args.presenter:
        parser.error('--core also requires --presenter')
    if args.export_project and not args.core:
        parser.error('--export-project requires both --core and --presenter')
    if args.release_dir and not (args.export_project and args.with_game and args.check_native):
        parser.error('--release-dir requires --export-project, --check-native and --with-game')
    if args.with_game and not args.core:
        parser.error('--with-game requires both --core and --presenter')
    modules = {}
    for key, name in (('presenter', PRESENTER), ('core', CORE)):
        path = getattr(args, key)
        if path:
            if not path.is_absolute() or path.name != name or not path.is_file():
                parser.error(f'--{key} requires an existing absolute path to {name}')
            modules[name] = path
    if args.check_native and args.core and not args.core.with_name('ohos_metadata_test').is_file():
        parser.error('Build ohos_metadata_test next to the selected core for --check-native')
    tools = command_line_tools()
    reader = tools / 'sdk/default/openharmony/native/llvm/bin/llvm-readelf'
    root = Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-hap'
    project = root / ('build-' + secrets.token_hex(5))
    project.mkdir(parents=True)
    notices = stage(project, tools, modules, reader, args.with_game)
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-hap-') as temp:
        hap = assemble(project, tools, Path(temp))
        verify(hap, modules, reader, notices)
        if args.check_native:
            check_native(hap, modules, Path(temp), project / 'native-test.log')
        if args.export_project:
            export_project(project, notices, Path(temp), args.release_dir)


if __name__ == '__main__':
    main()
