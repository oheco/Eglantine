#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import ctypes as c
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
from time import monotonic


BUNDLE = 'org.oheco.eglantine'
PATTERNS = {'bars': ('测试色条', 'ARM64 执行通过'), 'nx2': ('测试 NX2', 'NX2 启动通过 · 31.25 MHz')}


def command(*args):
    return subprocess.check_output(args, timeout=20, text=True, stderr=subprocess.PIPE).strip()


def window(device):
    shell = ['hdc', '-t', device, 'shell']
    pid = command(*shell, 'pidof', BUNDLE)
    report = command(*shell, 'hidumper', '-s', 'WindowManagerService', '-a', '-a')
    focus = re.search(r'^Focus window:\s*(\d+)', report, re.M)
    for line in report.splitlines():
        parts = line.split()
        if (len(parts) < 10 or not focus or parts[1:4] != ['0', pid, focus[1]] or
                not re.fullmatch('eglantine[0-9]+', parts[0])):
            continue
        rect = re.search(r'\[\s*(-?\d+)\s+(-?\d+)\s+(\d+)\s+(\d+)\s*\]', line)
        if rect:
            x, y, w, h = map(int, rect.groups())
            return focus[1], (x, y, x + w, y + h)
    raise SystemExit('Focus Eglantine on the main display before testing')


def elements(nodes):
    for node in nodes:
        yield node
        yield from elements(node.get('children', []))


def launch(device):
    result = command('hdc', '-t', device, 'shell', 'aa', 'start', '-a', 'EntryAbility', '-b', BUNDLE)
    if 'start ability successfully' not in result:
        raise SystemExit(result)
    deadline = monotonic() + 12
    while monotonic() < deadline:
        try:
            target = window(device)
        except SystemExit:
            continue
        nodes = layout(device, target)
        if '测试帧' in text(nodes) or any(n.get('id') == 'library-diagnostics' for n in nodes):
            return target, nodes
    raise SystemExit('Eglantine did not become the focused application')


def layout(device, target):
    report = command('devecocli', 'ui', 'layout', '--device', device, '--window', target[0],
                     '--format', 'json', '--mode', 'simplified')
    nodes = list(elements(json.loads(report)))
    if window(device) != target:
        raise SystemExit('Window moved or lost focus during the test')
    if not any(n.get('text') == 'Eglantine' for n in nodes):
        raise SystemExit('Eglantine window unavailable or obscured')
    return nodes


def text(nodes):
    return ' | '.join(n['text'] for n in nodes if n.get('type') == 'Text' and n.get('text'))


def click(device, target, nodes, label):
    items = [n for n in nodes if label in (n.get('id'), n.get('text')) and
             n.get('clickable') and n['type'] == 'Button']
    if len(items) != 1:
        raise SystemExit(f'Expected one enabled {label} button')
    left, top, right, bottom = items[0]['bounds']
    x, y, end_x, end_y = target[1]
    if not (x < left < right < end_x and y < top < bottom < end_y and window(device) == target):
        raise SystemExit('Button not inside the focused application')
    command('hdc', '-t', device, 'shell', 'uitest', 'uiInput', 'click', str((left + right) // 2),
            str((top + bottom) // 2))


class Image(c.Structure):
    _fields_ = [('opaque', c.c_void_p), ('version', c.c_uint32), ('width', c.c_uint32),
                ('height', c.c_uint32), ('format', c.c_uint32), ('flags', c.c_uint32),
                ('entries', c.c_uint32), ('error', c.c_uint32), ('message', c.c_char * 64)]


def pixels(data, bounds):
    lib = c.CDLL('libpng.z.so')
    image = Image(version=1)
    if not lib.png_image_begin_read_from_memory(c.byref(image), data, c.c_size_t(len(data))):
        raise SystemExit('Expected PNG output from DevEco CLI')
    try:
        x, y, right, bottom = bounds
        if not (0 <= x < right <= image.width and 0 <= y < bottom <= image.height and
                image.width * image.height <= 64 * 1024 * 1024):
            raise SystemExit('Application window is outside the captured display')
        image.format = 3
        rgba = c.create_string_buffer(4 * image.width * image.height)
        if not lib.png_image_finish_read(c.byref(image), None, rgba, 0, None):
            raise SystemExit('Could not decode the display pixels')
        return b''.join(rgba[4 * (i * image.width + x):4 * (i * image.width + right)]
                        for i in range(y, bottom))
    finally:
        lib.png_image_free(c.byref(image))


def save(path, data, width, height):
    lib = c.CDLL('libpng.z.so')
    image = Image(version=1, width=width, height=height, format=3)
    size = c.c_size_t()
    for buffer in (None, True):
        output = c.create_string_buffer(size.value) if buffer else None
        if not lib.png_image_write_to_memory(c.byref(image), output, c.byref(size), 0, data, 0, None):
            raise SystemExit('Could not encode the window crop')
    with path.open('xb') as stream:
        stream.write(output[:size.value])


def window_image(device, target, nodes):
    body, = [node['bounds'] for node in nodes if node.get('id') == 'ContainerModalStack']
    x, y, right, bottom = body
    if ((x, right, bottom) != (target[1][0], target[1][2], target[1][3]) or
            y < target[1][1] or window(device) != target):
        raise SystemExit('Expected an unobscured, unscaled application surface')
    with tempfile.TemporaryDirectory(dir=os.environ['TMPDIR'], prefix='eglantine-window-') as name:
        shot = Path(name) / 'display.png'
        command('devecocli', 'ui', 'screenshot', '--device', device, '--path', str(shot))
        if window(device) != target:
            raise SystemExit('Window moved or lost focus during capture')
        return body, pixels(shot.read_bytes(), body)


def capture(device, target, nodes, pattern, path):
    surface, = [node['bounds'] for node in nodes if node.get('id') == 'guest-window']
    (x, y, right, bottom), rgba = window_image(device, target, nodes)
    width, height = right - x, bottom - y
    left, top, end_x, end_y = surface
    if left != x or end_x != right or not y < top < end_y <= bottom:
        raise SystemExit('Unexpected surface bounds')

    def swatches(count, pos, inset):
        result = []
        for i in range(count):
            column = inset + (2 * i + 1) * (width - 2 * inset) // (count * 2)
            start = 4 * (pos * width + column)
            result.append(rgba[start:start + 3].hex())
        return result

    center = (top + end_y) // 2 - y
    margin = min(width, end_y - top) // 12
    if pattern == 'bars':
        samples = swatches(6, center, margin) + swatches(12, end_y - y - margin - (end_y - top) // 14, margin)
        expected = ['f35b79', 'ff946e', 'ffd58b', '70d8bc', '62b6f3', 'a58bf5']
        expected += [f'{255 * i // 11:02x}' * 3 for i in range(12)]
    elif pattern == 'game':
        scale = min(width / 320, (end_y - top) / 180)
        expected = ['192956', 'ffef99', 'ef5255']

        def color(u, v):
            row = int(center + (v + .5 - 90) * scale)
            column = int(width / 2 + (u + .5 - 160) * scale)
            start = 4 * (row * width + column)
            return rgba[start:start + 3].hex()

        hull = next((v for v in range(146, 149) if all(color(u, r) == 'ef5255'
                     for u in range(155, 166) for r in (v, v + 1))), None)
        samples = [color(2, 1), color(224, 100), color(159, hull) if hull else 'missing hull']
    else:
        samples = swatches(2, center, width // 4)
        expected = ['ff0000', '00ff00']
    print(pattern, 'samples:', ' '.join(samples))
    if samples != expected:
        raise SystemExit('Unexpected on-screen colors')
    save(path, rgba, width, height)
    print('Verified window crop:', path, width, height)


def performance_settings(device, target, nodes, path):
    click(device, target, nodes, 'library-settings')
    controls = {'cpu-multicore', 'shader-cache', 'shader-async', 'nx2-parallel',
                'cpu-mode-0', 'cpu-mode-1', 'cpu-mode-2',
                'frame-limit-0', 'frame-limit-1', 'frame-limit-2',
                'resolution-0', 'resolution-1', 'resolution-2',
                'resolution-3', 'resolution-4', 'resolution-5', 'resolution-6'}
    deadline = monotonic() + 15
    while monotonic() < deadline:
        nodes = layout(device, target)
        found = {n.get('id') for n in nodes} & controls
        if found == controls:
            break
    else:
        raise SystemExit(f'Missing performance controls: {sorted(controls - found)}')
    if path:
        (x, y, right, bottom), rgba = window_image(device, target, nodes)
        save(path, rgba, right - x, bottom - y)
    click(device, target, nodes, 'return-library')
    if not any(n.get('id') == 'library-settings' for n in layout(device, target)):
        raise SystemExit('Settings did not return to the library')
    print('Performance controls: PASS 3 CPU modes, disk replay, async shaders, NX2 graphics, '
          '3 scales, 4 NS2 render targets, 3 frame limits and return')


def bindings(device, target, nodes, path):
    shell = ['hdc', '-t', device, 'shell']
    left, top, right, bottom = target[1]

    def button(items, index):
        return next((n for n in items if n.get('id') == f'key-bind-{index}'), None)

    def keys(items):
        return tuple((button(items, index) or {}).get('text') for index in range(2))

    def send(code):
        if window(device) != target:
            raise SystemExit('Focus changed during key capture')
        command(*shell, 'uinput', '-K', '-d', str(code), '-u', str(code))
        return layout(device, target)

    def open_editor(items):
        if any(n.get('id') == 'library-settings' for n in items):
            click(device, target, items, 'library-settings')
        for attempt in range(5):
            view = layout(device, target)
            first = button(view, 0)
            if first and top + 150 < first['bounds'][1] < first['bounds'][3] < bottom:
                return view
            if attempt == 4 or not any(n.get('id') == 'return-library' for n in view):
                break
            x = str(left + (right - left) // 3)
            command(*shell, 'uitest', 'uiInput', 'swipe', x, str(bottom - 158), x,
                    str(top + min(300, (bottom - top) // 3)), '950')
        raise SystemExit('Keyboard settings are not visible')

    def bind(items, code):
        click(device, target, items, 'key-bind-0')
        if not any(n.get('id') == 'key-cancel' for n in layout(device, target)):
            raise SystemExit('Keyboard did not start listening')
        return send(code)

    view = open_editor(nodes)
    original = keys(view)
    if original != ('W', 'A'):
        raise SystemExit('Expected default W and A; leaving existing keys untouched')
    if path:
        (x, y, end_x, end_y), rgba = window_image(device, target, view)
        save(path, rgba, end_x - x, end_y - y)
    view = bind(view, 2070)
    if keys(view) != original or any(n.get('id') == 'key-cancel' for n in view):
        raise SystemExit('Escape did not cancel capture')
    try:
        view = bind(view, 2017)
        if keys(view) != original[::-1]:
            raise SystemExit('Keyboard conflict did not swap W and A')
        click(device, target, view, 'return-library')
        view = open_editor(layout(device, target))
        if keys(view) != original[::-1]:
            raise SystemExit('Keyboard swap did not survive re-opening settings')
    finally:
        view = layout(device, target)
        if any(n.get('id') == 'library-settings' for n in view):
            view = open_editor(view)
        if keys(view) == original[::-1]:
            view = bind(view, 2039)
        if keys(view) != original:
            raise SystemExit('Verify the W and A bindings manually')
        click(device, target, view, 'return-library')
    print('Keyboard settings: PASS cancel, W/A swap, re-open and restore')


def game(device, target, nodes, path):
    def wait_for(probe, reason, seconds=40):
        deadline = monotonic() + seconds
        while monotonic() < deadline:
            current = layout(device, target)
            if probe(current):
                return current
        raise SystemExit(reason)

    def running(items):
        return (not any(n.get('id') == 'game-startup' for n in items) and
                any(n.get('id') == 'game-fps' and re.fullmatch(r'\d+\.\d FPS', n.get('text', '')) and
                    float(n['text'].split()[0]) > 0 for n in items))

    if path:
        (x, y, right, bottom), rgba = window_image(device, target, nodes)
        save(path.with_name(path.stem + '-library.png'), rgba, right - x, bottom - y)
    click(device, target, nodes, 'game-demo')
    try:
        nodes = wait_for(running, 'No guest frames', 65)
        print('Running:', text(nodes), flush=True)
        if path:
            capture(device, target, nodes, 'game', path)
        click(device, target, nodes, 'game-pause')
        nodes = wait_for(lambda items: '已暂停' in text(items), 'Pause was not acknowledged')
        click(device, target, nodes, 'game-pause')
        nodes = wait_for(running, 'Frames did not resume')
        print('Resumed:', text(nodes), flush=True)
    finally:
        nodes = layout(device, target)
        if any(n.get('id') == 'game-stop' for n in nodes):
            click(device, target, nodes, 'game-stop')
    wait_for(lambda items: any(n.get('id') == 'game-demo' for n in items), 'Did not return to library')
    print('Star Tide window: PASS start, pause, resume, stop, library')


def keyboard(device, target, nodes):
    shell = ['hdc', '-t', device, 'shell']

    def report(mode):
        return command(*shell, f"hidumper -s WindowManagerService -a '-w {target[0]} -{mode}'")

    def count():
        match = re.search(r'测试帧 \d+ · 按键 (\d+)', report('inspector'))
        return int(match[1]) if match else -1

    def focused():
        return 'XComponent(Node*)' in report('focus') and window(device) == target

    left, top, right, bottom = next(node['bounds'] for node in nodes if node.get('id') == 'guest-window')
    if (left != target[1][0] or right != target[1][2] or not target[1][1] < top < bottom < target[1][3]
            or count() != 0 or window(device) != target):
        raise SystemExit('Expected an idle, unobscured surface')
    command(*shell, 'uitest', 'uiInput', 'click', str((left + right) // 2), str((top + bottom) // 2))
    if not focused():
        raise SystemExit('Could not focus the guest surface')
    with subprocess.Popen([*shell, 'uinput', '-K', '-d', '2017', '-d', '2012', '-i', '7000',
                           '-u', '2012', '-u', '2017'], stdout=subprocess.PIPE, text=True) as chord:
        deadline = monotonic() + 3
        while count() != 2:
            if monotonic() >= deadline:
                raise SystemExit('A and Up did not both reach the guest surface')
        if not focused():
            raise SystemExit('Keyboard focus changed before Tab')
        command(*shell, 'uinput', '-K', '-d', '2049', '-u', '2049')
        if count() != 0 or focused() or chord.poll() is not None or window(device) != target:
            raise SystemExit('Expected the held chord to clear on surface blur')
        chord.communicate(timeout=14)
    if chord.returncode or count() != 0:
        raise SystemExit('Unexpected key state after release')
    print('PASS: A + Up, surface blur before key-up, release; held count 0 -> 2 -> 0 -> 0')


def main():
    parser = argparse.ArgumentParser(description='Verify the focused local Eglantine window')
    parser.add_argument('--device', required=True)
    parser.add_argument('--launch', action='store_true', help='Start EntryAbility before checking the window')
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--pattern', choices=PATTERNS)
    action.add_argument('--game', action='store_true', help='Exercise the bundled game in the focused window')
    action.add_argument('--settings', action='store_true', help='Inspect the performance settings without changing them')
    action.add_argument('--bindings', action='store_true', help='Temporarily swap default W and A, then restore them')
    action.add_argument('--keyboard', action='store_true', help='Exercise A + Up and Tab on an idle surface')
    parser.add_argument('--capture', type=Path)
    args = parser.parse_args()
    if not re.fullmatch(r'127\.0\.0\.1:[1-9][0-9]{0,4}', args.device):
        parser.error('Expected an explicit local HDC target')
    if args.capture and (not (args.pattern or args.game or args.settings or args.bindings) or args.capture.suffix != '.png' or
                         os.path.lexists(args.capture)):
        parser.error('Choose a pattern and a new PNG output path')
    if args.launch:
        target, nodes = launch(args.device)
    else:
        target = window(args.device)
        nodes = layout(args.device, target)
    if args.settings:
        performance_settings(args.device, target, nodes, args.capture)
        return
    if args.bindings:
        bindings(args.device, target, nodes, args.capture)
        return
    if args.game:
        game(args.device, target, nodes, args.capture)
        return
    if (args.pattern or args.keyboard) and any(n.get('id') == 'library-diagnostics' for n in nodes):
        click(args.device, target, nodes, 'library-diagnostics')
        nodes = layout(args.device, target)
    status = text(nodes)
    print('Window', target, status, flush=True)
    if args.keyboard:
        keyboard(args.device, target, nodes)
    if not args.pattern:
        return
    label, wanted = PATTERNS[args.pattern]
    count = re.search(r'测试帧 (\d+)', status)
    if not count:
        raise SystemExit('No frame counter on screen')
    click(args.device, target, nodes, label)
    deadline = monotonic() + 55
    while monotonic() < deadline:
        nodes = layout(args.device, target)
        status = text(nodes)
        latest = re.search(r'测试帧 (\d+)', status)
        if wanted in status and latest and int(latest[1]) > int(count[1]):
            print('PASS:', status)
            if args.capture:
                capture(args.device, target, nodes, args.pattern, args.capture)
            return
        if any(s in status for s in ('失败', '无效', '超时', '不符', '异常', '无法', '不支持', '取消')):
            break
    raise SystemExit('Frame not confirmed: ' + status)


if __name__ == '__main__':
    main()
