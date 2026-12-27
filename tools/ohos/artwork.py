#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import math
from pathlib import Path
import random
import struct
import zlib


W, H, SCALE = 384, 216, 3
R = random.Random(1994)
rgb = bytes.fromhex
canvas = [[rgb('151944')] * W for _ in range(H)]


def mix(a, b, ratio):
    t = min(1., max(0., ratio))
    return bytes(round(x * (1 - t) + y * t) for x, y in zip(a, b))


def rect(x, y, w, h, color):
    lo, hi = max(0, x), min(W, x + w)
    if hi <= lo:
        return
    for row in range(max(y, 0), min(H, y + h)):
        canvas[row][lo:hi] = [rgb(color)] * (hi - lo)


def poly(color, *pts):
    for y in range(min(p[1] for p in pts), max(p[1] for p in pts)):
        xs = sorted(round(x1 + (y - y1) * (x2 - x1) / (y2 - y1))
                    for (x1, y1), (x2, y2) in zip(pts, pts[1:] + pts[:1])
                    if min(y1, y2) <= y < max(y1, y2))
        for a, b in zip(xs[::2], xs[1::2]):
            rect(a, y, b - a + 1, 1, color)


def disk(x, y, radius, color):
    for i in range(-radius, radius + 1):
        d = math.isqrt(radius * radius - i * i)
        rect(x - d, y + i, 2 * d + 1, 1, color)


def spark(x, y, r):
    for i in range(-r, r + 1):
        d = int((1 - abs(i) / r) ** 3 * r * .8)
        rect(x - d, y + i, d * 2 + 1, 1, 'ffdc82')
    rect(x, y - r // 2, 1, r + 1, 'fffcd6')
    rect(x - r // 2, y, r, 1, 'ffffff')


for y in range(133):
    colors = ('151952', '3b3688', '9055ac', 'ef748e', 'ffa16f', 'ffdc86')
    k = y // 27
    for x in range(W):
        base = mix(rgb(colors[k]), rgb(colors[k + 1]), (y % 27) / 27)
        glow = max(0., 1 - math.hypot((x - 277) / 142, (y - 123) / 95))
        canvas[y][x] = mix(base, rgb('ffd569'), glow ** 1.65)
for i in range(220):
    x, y = R.randrange(W), R.randrange(103)
    rect(x, y, R.choice([1, 1, 1, 2]), 1, R.choice(['fdd8c3', 'c5adf3', '8493db', 'fff9de']))
for x, y, r in [(96, 29, 4), (214, 36, 4), (320, 13, 3), (277, 59, 2), (36, 31, 3), (367, 61, 4)]:
    spark(x, y, r)
disk(277, 124, 38, 'ffdb75')
disk(277, 124, 35, 'fff39b')
for x, y, w, h in [(0, 60, 53, 14), (92, 82, 64, 12), (338, 74, 62, 18),
                   (25, 100, 103, 14), (354, 101, 105, 11), (174, 114, 68, 6)]:
    for j in range(16):
        dx = R.randint(-w, w)
        r = 2 + int(h * R.uniform(.5, 1.45) * (1 - abs(dx) / w))
        disk(x + dx, y, r, 'd96a97' if y < 80 else 'ff977f')
    for j in range(12):
        rect(x + R.randint(-w, w) - 25, y + R.randint(0, 9), R.randint(12, 72), R.choice([1, 2, 3]),
             R.choice(['ffaf80', 'ffbd83', 'fb8889', 'f69395']))
for x, y, size in [(153, 55, 14), (239, 76, 8), (92, 98, 6), (311, 54, 6)]:
    for i in range(3):
        a = x + i * 4
        poly(['b77dde', 'ffbc94', 'ffeb98'][i], (a, y), (a + 67 - i * 13, y - 51 + i * 10), (a + 3, y + 3))
    for radius, color in [(size + 2, 'ef824f'), (size, 'ffd154'), (size - 3, 'fffaab')]:
        poly(color, *[(round(x + math.sin(i * math.pi / 5) * radius * (1 if i % 2 == 0 else .52)),
                       round(y - math.cos(i * math.pi / 5) * radius * (1 if i % 2 == 0 else .52))) for i in range(10)])
    spark(x - size, y - size // 2, 3)
for x in range(W):
    y = int(124 + math.sin(x * .042) * 4 + math.sin(x * .09) * 2 + R.random() * 2)
    if abs(x - 277) > 40:
        rect(x, y, 1, 134 - y, '9c6298')
poly('483e79', (302, 134), (337, 123), (349, 124), (365, 117), (384, 117), (384, 135))
poly('292755', (0, 135), (0, 100), (19, 110), (33, 113), (45, 99), (65, 103), (82, 119), (116, 133))
poly('433269', (30, 120), (50, 102), (62, 103), (73, 121), (57, 113))
for x in range(0, 31, 4):
    poly('17234e', (x - 6, 116), (x, R.randint(83, 106)), (x + 5, 117))
poly('271e50', (47, 105), (51, 56), (64, 56), (69, 105))
poly('c1747b', (50, 102), (53, 59), (62, 59), (66, 104))
poly('ffe1b3', (57, 102), (57, 59), (62, 59), (66, 104))
for y in (67, 87):
    rect(53 - (y - 67) // 10, y, 11 + (y - 67) // 5, 8, 'cb3d5a')
    rect(58, y, 6 + (y - 67) // 10, 8, 'fa624b')
    rect(59, y + 10, 2, 4, '332653')
poly('282050', (45, 47), (57, 37), (69, 47))
rect(48, 47, 19, 11, '372858')
rect(51, 48, 13, 8, 'ffbc5c')
rect(46, 56, 23, 3, '22234c')
rect(57, 34, 1, 6, '38274e')
for x in range(61, 126):
    for y in range(52 - (x - 55) // 6, 53 + (x - 55) // 6):
        canvas[y][x] = mix(canvas[y][x], rgb('ffffad'), (126 - x) / 95)
spark(59, 51, 7)
for y in range(133, H):
    color = mix(rgb('339eb0'), rgb('102353'), ((y - 133) / 83) ** .68)
    canvas[y] = [color] * W
    for j in range(26):
        x = R.randrange(W)
        color = R.choice(['1e5485', '317e9f', '3a92b1', '194274', '5db5bb'])
        if abs(x - 277) < R.randint(8, 28 + (y - 130) // 2):
            color = R.choice(['fffaad', 'ffbf72', 'f08b7b', 'ffdb88'])
        rect(x, y, R.randint(2, 22), 1, color)
for x, y in [(120, 146), (237, 199), (311, 156), (261, 176), (51, 182), (350, 187)]:
    spark(x, y, 3)
poly('1b234c', (133, 188), (120, 196), (205, 196), (223, 188))
rect(177, 80, 3, 92, '402452')
poly('d63950', (179, 80), (154, 84), (143, 82), (147, 89), (141, 93), (160, 94), (179, 89))
poly('ff7350', (177, 80), (144, 84), (156, 89), (177, 86))
poly('653a78', (175, 95), (133, 148), (126, 158), (175, 159))
poly('ffce96', (174, 95), (151, 114), (132, 141), (124, 156), (174, 156))
poly('fff3ca', (174, 95), (156, 124), (145, 153), (174, 149))
poly('ffe7b9', (183, 96), (224, 152), (182, 152), (187, 131))
poly('ffffff', (183, 96), (217, 139), (194, 133))
poly('e77360', (183, 145), (221, 145), (224, 150), (182, 150))
rect(150, 161, 52, 7, '562c50')
rect(153, 160, 20, 6, 'ffb759')
poly('241e42', (115, 165), (190, 166), (236, 158), (221, 180), (211, 186), (134, 186))
poly('c62b4e', (121, 168), (191, 168), (231, 162), (215, 180), (138, 182))
poly('ff654c', (130, 170), (193, 169), (231, 162), (222, 172), (192, 176), (137, 176))
for x in (154, 167, 180):
    disk(x, 173, 2, 'ffe494')
for j in range(45):
    rect(R.randint(86, 214), R.randint(182, 189), R.randint(3, 19), 1, R.choice(['fff1cc', '80dcdd', '3e94ad']))
for x, y in [(129, 175), (224, 176), (233, 172), (95, 181), (110, 178)]:
    rect(x, y, 3, 2, 'fff8e4')


def chunk(name, data):
    return struct.pack('>I', len(data)) + name + data + struct.pack('>I', zlib.crc32(name + data))


header = struct.pack('>2I5B', W * SCALE, H * SCALE, 8, 2, 0, 0, 0)
rows = b''.join((b'\0' + b''.join(p * SCALE for p in row)) * SCALE for row in canvas)
path = Path(__file__).resolve().parents[2] / 'ohos/entry/src/main/resources/base/media/star_tide.png'
path.parent.mkdir(exist_ok=True)
with path.open('xb') as stream:
    stream.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'IDAT', zlib.compress(rows, 9)) +
                 chunk(b'IEND', b''))
