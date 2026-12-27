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


HERE = Path(__file__).resolve().parent
VENDOR = HERE.parents[2] / 'tpr' / 'ohos' / 'cmake'
WORK = Path(os.environ['XDG_CACHE_HOME']) / 'eglantine-cmake'


def digest(path):
    with path.open('rb') as src:
        return hashlib.file_digest(src, 'sha256').hexdigest()


def run(*args, log):
    command = shlex.join(map(str, args))
    print('+', command, flush=True)
    print('+', command, file=log, flush=True)
    subprocess.run(args, cwd=WORK, stdout=log, stderr=subprocess.STDOUT, check=True)


def replace(path, before, after, count=1):
    text = path.read_text()
    if before not in text and text.count(after) >= count:
        return
    if text.count(before) != count:
        raise SystemExit(f'Unexpected CMake source in {path}: {before}')
    path.write_text(text.replace(before, after))


def prepare(spec):
    archive = VENDOR / spec['archive']
    if digest(archive) != spec['sha256']:
        raise SystemExit(f'Source integrity failure: {archive}')
    src = WORK / ('cmake-' + spec['version'])
    ready = WORK / (spec['archive'] + '.ready')
    if not ready.is_file() or ready.read_text() != spec['sha256']:
        with tarfile.open(archive, 'r:gz') as package:
            package.extractall(WORK, filter='data')
        ready.write_text(spec['sha256'])
    if digest(src / spec['notice']) != digest(VENDOR / spec['notice']):
        raise SystemExit('CMake copyright notice mismatch')
    module = HERE.parent / 'cmake' / 'Platform' / 'HarmonyOS.cmake'
    shutil.copyfile(module, src / 'Modules' / 'Platform' / module.name)
    replace(src / 'Modules/CMakeDetermineSystem.cmake',
            '"Linux|CYGWIN.*|MSYS.*|^GNU$|Android"',
            '"Linux|CYGWIN.*|MSYS.*|^GNU$|Android|^HarmonyOS$"')
    replace(src / 'Source/cmake.cxx',
            '(defined(__linux__) && !defined(__ANDROID__)) || defined(_WIN32)',
            '(defined(__linux__) && !defined(__ANDROID__) && !defined(__OHOS__)) || defined(_WIN32)', 2)
    replace(src / 'Source/cmAffinity.cxx',
            'pthread_getaffinity_np(pthread_self(), sizeof(cpuset), &cpuset)',
            'sched_getaffinity(0, sizeof(cpuset), &cpuset)')
    replace(src / 'Utilities/cmlibuv/CMakeLists.txt', 'if(CMAKE_SYSTEM_NAME STREQUAL "Linux")',
            'if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|HarmonyOS)$")')
    replace(src / 'Utilities/cmlibuv/src/unix/process.c',
            'r = -pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);',
            'r = sched_setaffinity(0, sizeof(cpuset), &cpuset) == 0 ? 0 : -errno;')
    replace(src / 'Utilities/cmlibarchive/CMakeLists.txt',
            'SET(CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/build/cmake")',
            'list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/build/cmake")')
    curl = src / 'Utilities/cmcurl/CMakeLists.txt'
    replace(curl, 'set(USE_NGHTTP2 ON)', 'set(USE_NGHTTP2 OFF)')
    replace(curl, 'check_include_file("linux/tcp.h"      HAVE_LINUX_TCP_H)',
            'check_include_files("sys/socket.h;linux/tcp.h" HAVE_LINUX_TCP_H)')
    for protocol in ('HTTP', 'FTP', 'SMB', 'PROXY'):
        replace(curl, f'set(CURL_DISABLE_{protocol} OFF', f'set(CURL_DISABLE_{protocol} ON')
    drivers = WORK / 'drivers'
    drivers.mkdir(exist_ok=True)
    for driver in ('clang', 'clang++'):
        wrapper = drivers / driver
        shutil.copyfile(HERE / 'compiler.sh', wrapper)
        wrapper.chmod(0o700)
    return src


def configure(src, log):
    run('cmake', '-S', src, '-B', WORK / 'build', '-G', 'Ninja',
        '-UHAVE_LINUX_TCP_H',
        '-DCMAKE_MODULE_PATH=' + str(HERE.parent / 'cmake'),
        '-DCMAKE_C_COMPILER=' + str(WORK / 'drivers/clang'),
        '-DCMAKE_CXX_COMPILER=' + str(WORK / 'drivers/clang++'),
        '-DCMAKE_AR=' + shutil.which('llvm-ar'),
        '-DCMAKE_RANLIB=' + shutil.which('llvm-ranlib'),
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_C_FLAGS_RELEASE=-O0 -DNDEBUG',
        '-DCMAKE_CXX_FLAGS_RELEASE=-O0 -DNDEBUG', '-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++',
        '-DCMAKE_USE_SYSTEM_LIBRARIES=OFF', '-DCMAKE_USE_OPENSSL=OFF',
        '-DCMake_ENABLE_DEBUGGER=OFF', '-DCMake_BUILD_PCH=ON', '-DBUILD_TESTING=OFF',
        '-DCMake_INSTALL_COMPONENTS=ON', '-DBUILD_CursesDialog=OFF', '-DBUILD_QtDialog=OFF', log=log)
    config = (WORK / 'build/Utilities/cmcurl/lib/curl_config.h').read_text().splitlines()
    for name in ('HTTP', 'FTP', 'SMB', 'PROXY'):
        if f'#define CURL_DISABLE_{name} 1' not in config:
            raise SystemExit(f'Expected disabled curl {name} support')
    if '#define USE_NGHTTP2 1' in config or '#define CURL_DISABLE_FILE 1' in config:
        raise SystemExit('Expected local-only curl support')


def install(log):
    for component in ('Unspecified', 'cmake'):
        run('cmake', '--install', WORK / 'build', '--prefix', WORK, '--component', component, log=log)
    binary = WORK / 'bin/cmake'
    if digest(WORK / 'build/bin/cmake') != digest(binary):
        raise SystemExit('Installed CMake differs from signed build output')
    run('binary-sign-tool', 'display-sign', '-inFile', binary, log=log)
    run(binary, '--version', log=log)
    return binary


def smoke(binary, log):
    with tempfile.TemporaryDirectory(prefix='cmake native ', dir=os.environ['TMPDIR']) as private:
        build = Path(private) / 'smoke build'
        run(binary, '-S', HERE / 'smoke', '-B', build, '-G', 'Ninja',
            '-DCMAKE_CXX_COMPILER=' + str(WORK / 'drivers/clang++'),
            '-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++', log=log)
        run(binary, '--build', build, '-j', '1', log=log)
        run('binary-sign-tool', 'display-sign', '-inFile', build / 'smoke', log=log)
        run(build / 'smoke', log=log)


def main():
    parser = argparse.ArgumentParser(description='Build a native offline CMake on HarmonyOS')
    parser.add_argument('-j', '--jobs', type=int, default=2, choices=(1, 2))
    args = parser.parse_args()
    if platform.system() != 'HarmonyOS' or platform.machine() != 'aarch64':
        parser.error('Run on ARM64 HarmonyOS')
    for tool in ('cmake', 'ninja', 'clang', 'clang++', 'llvm-ar', 'llvm-ranlib',
                 'llvm-objcopy', 'binary-sign-tool', 'mktemp'):
        if not shutil.which(tool):
            parser.error(f'Missing {tool}; check SDK tool directories in PATH')
    WORK.mkdir(exist_ok=True, parents=True)
    spec = json.loads((VENDOR / 'source.json').read_text())
    src = prepare(spec)
    with (WORK / 'build.log').open('a') as log:
        configure(src, log)
        run('ninja', '-C', WORK / 'build', '-j', str(args.jobs), 'cmake', log=log)
        binary = install(log)
        smoke(binary, log)
        print('SHA256', digest(binary), binary)


if __name__ == '__main__':
    main()
