// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdint.h>

enum { Width = 320, Height = 180, Water = 112 };

static uint32_t* canvas;

static uint32_t rgba(uint32_t rgb) {
    return 0xff000000u | (rgb >> 16) | (rgb & 0x00ff00u) | ((rgb & 255) << 16);
}

static void box(int x, int y, int w, int h, uint32_t rgb) {
    int right = x + w < Width ? x + w : Width;
    int bottom = y + h < Height ? y + h : Height;
    const uint32_t color = rgba(rgb);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    for (int j = y; j < bottom; ++j) {
        for (int i = x; i < right; ++i) canvas[j * Width + i] = color;
    }
}

static void pixel(int x, int y, uint32_t rgb) {
    if ((unsigned)x < Width && (unsigned)y < Height) canvas[y * Width + x] = rgba(rgb);
}

static int wave(unsigned frame, int amplitude) {
    int phase = frame % (4 * amplitude);
    return phase < 2 * amplitude ? phase - amplitude : 3 * amplitude - phase;
}

static unsigned noise(unsigned v) {
    v ^= v >> 13;
    v *= 0x85ebca77u;
    return v ^ (v >> 17);
}

static void glow(int x, int y, int size, uint32_t rgb) {
    box(x - size, y, 2 * size + 1, 1, rgb);
    box(x, y - size - 1, 1, 2 * size + 3, rgb);
}

static void star(int x, int y) {
    static const char shape[11][12] = {
        "     d     ", "    dwd    ", "    dwd    ", "ddddwwwdddd", "dowwwwwwwod",
        " doyyyyyod ", "  dyyyyyd  ", "  doyyyod  ", " doyodoyod ", " dodd d dod",
        " d       d ",
    };
    for (int j = 0; j < 11; ++j) {
        for (int i = 0; i < 11; ++i) {
            const char p = shape[j][i];
            if (p != ' ') pixel(x - 5 + i, y - 5 + j, p == 'w' ? 0xfffcbb :
                               p == 'd' ? 0x8e383d : p == 'o' ? 0xff992f : 0xffdb44);
        }
    }
}

static void cloud(int x, int y, int w, uint32_t low, uint32_t high) {
    box(x, y, w, 2, low);
    box(x + w / 6, y - 3, w * 2 / 3, 4, low);
    box(x + w / 4, y - 5, w / 3, 3, low);
    box(x + w / 3, y - 7, w / 6, 2, low);
    box(x + 2, y + 1, w - 3, 1, high);
    box(x + w / 3, y + 4, w / 2, 1, high);
    box(x - 7, y, 4, 1, high);
}

static void coast(int x, int y, int side, unsigned seed) {
    int rise = 0;
    for (int k = 0; k < 124; ++k) {
        if (k % 4 == 0) rise = noise(k + seed) % 4;
        const int h = (124 - k) * (y + rise * 2 + wave(k / 3, 5)) / 124;
        box(x + side * k, Water - h, 1, h, 0x91608a);
    }
    for (int k = 0; k < 95; ++k) {
        const int h = (95 - k) * (y + wave(k / 2, 6) + noise(k / 3 + seed) % 3) / 110;
        box(x + side * k, Water - h, 1, h, 0x503c72);
    }
}

static void lighthouse(unsigned tick) {
    for (int k = 0; k < 85; ++k) {
        const int h = k < 57 ? 11 + wave(k / 2, 3) : (85 - k) / 2;
        box(k, Water - h, 1, h + 1, 0x1e2850);
        if (k % 6 < 3) box(k, Water - h, 1, 1, 0xff9671);
    }
    for (int i = 0; i < 4; ++i) {
        int x = i * 7 + 4;
        for (int j = 0; j <= 4; ++j) {
            box(x - j, 93 + j * 2 - (i % 3) * 5, 1 + j * 2, 4, 0x1e2850);
        }
    }
    box(32, 92, 12, 9, 0x412b50);
    box(34, 96, 2, 3, 0xffc763);
    box(38, 96, 2, 3, 0xffc763);
    for (int i = 0; i < 6; ++i) {
        const int w = 3 + i / 2;
        int y = 72 + 5 * i;
        box(45 - w - 1, y, 2 * w + 3, 5, 0x30284c);
        box(45 - w, y, 2 * w + 1, 5, i % 2 ? 0xc0494e : 0xe7abb1);
        box(45, y, w + 1, 5, i % 2 ? 0xf66b47 : 0xffecc4);
    }
    box(44, 94, 3, 8, 0x30284c);
    box(39, 70, 13, 3, 0x30284c);
    box(41, 64, 9, 6, 0x372345);
    box(42, 65, 7, 5, 0xffb147);
    box(44, 65, 4, 5, 0xfff9bf);
    box(39, 63, 13, 1, 0x30284c);
    box(41, 61, 9, 2, 0xa13e41);
    box(43, 59, 5, 2, 0xda5450);
    box(45, 54, 1, 6, 0x30284c);
    if (tick % 90 < 42) glow(48, 67, 3, 0xffffce);
}

static void sky(unsigned tick) {
    static const uint32_t bands[] = {
        0x192956, 0x222e66, 0x2d3778, 0x3c418a, 0x514b97, 0x6755a3, 0x825ca3,
        0x9e629e, 0xba6a98, 0xd5738c, 0xed7d82, 0xfb957c, 0xffad81, 0xffcc8f,
    };
    for (int i = 0; i < 14; ++i) box(0, i * 8, Width, 8, bands[i]);
    for (int i = 1; i < 90; ++i) {
        unsigned value = noise(i + 500);
        int x = value % Width, y = value / 8192 % 71;
        if ((i + tick / 7) % 17 == 0) glow(x, y, 1, 0xfffdd4);
        else pixel(x, y, i % 3 ? 0xaba8ea : 0xffe6bf);
    }
    for (int j = 0; j <= 23; ++j) {
        int k = 23 - j;
        int extent = 0;
        while (extent * extent + k * k < 529) ++extent;
        if (j != 18 && j != 21) box(224 - extent, 89 + j, 2 * extent + 1, 1, j > 14 ? 0xffda73 : 0xffef99);
    }
    const int drift = wave(tick / 25, 4);
    cloud(4 + drift, 46, 44, 0x9a6aaf, 0xff9696);
    cloud(276 + drift, 52, 48, 0xad6ca4, 0xff9f90);
    cloud(67 - drift, 83, 48, 0xff9f83, 0xffcd94);
    cloud(246 - drift, 88, 55, 0xff977e, 0xffd291);
    cloud(145 + drift, 97, 34, 0xffb17d, 0xffd197);
    coast(0, 29, 1, 731);
    coast(319, 26, -1, 28);
    for (int i = 0; i < 3; ++i) {
        int x = 112 + 11 * i + wave(tick / 8, 12);
        int y = 94 - 4 * (i % 2);
        box(x, y, 2, 1, 0x513161);
        box(x + 2, y + 1, 2, 1, 0x513161);
        box(x + 4, y, 2, 1, 0x513161);
    }
}

static void sea(unsigned tick) {
    static const uint32_t sea_bands[] = {0x4ea2b1, 0x2884a2, 0x196990, 0x195480,
                                          0x1a436e, 0x16385f, 0x102c59};
    for (int i = 0; i < 7; ++i) box(0, Water + i * 10, Width, 10, sea_bands[i]);
    box(0, Water, Width, 1, 0xfdda99);
    for (int i = 1; i < 175; ++i) {
        const unsigned p = noise(i * 47);
        const int x = (int)(p % 323) - 6 + wave(tick / 4 + i, 5);
        const int y = (p >> 12) % 67;
        box(x, Water + 1 + y, 3 + i % 12, 1, y < 22 ? 0x72c3c4 : y < 45 ? 0x347e9f : 0x1d527a);
    }
    for (int i = 1; i < 39; ++i) {
        const unsigned p = noise(i + tick / 9);
        const int x = 211 + (int)(p % 19) + wave(tick / 7 + i, 5);
        box(x, Water + i, 7 + i % 10, 1, i < 9 ? 0xffef99 : i < 20 ? 0xf9aa77 : 0x976989);
    }
    lighthouse(tick);
}

static void boat(int x, int y, int speed, unsigned tick) {
    y += wave(tick / 4, 1);
    box(x - 12, y + 9, 26, 2, 0x0b2548);
    for (int j = 0; j < 7; ++j) {
        const int w = 17 - j;
        box(x - w, y + j, w * 2, 1, 0x151d3e);
        if (j && j < 6) box(x - w + 1, y + j, 2 * w - 2, 1, j < 4 ? 0xef5255 : 0xa3364e);
    }
    box(x - 14, y + 1, 27, 1, 0xffc086);
    box(x - 2, y - 23, 2, 23, 0x161b3a);
    for (int j = 0; j < 15; ++j) {
        const int w = 1 + j * 4 / 5;
        box(x, y - 18 + j, w + 1, 1, 0x263152);
        box(x, y - 17 + j, w, 1, j < 12 ? 0xfff4d0 : 0xf6997a);
        box(x - 3 - w / 2, y - 17 + j, w / 2 + 1, 1, j < 10 ? 0xfcc69d : 0xfff6d5);
    }
    for (int i = 0; i < 8; ++i) box(x - 3 - i, y - 23 + i / 4, 1, 5 - i / 2, 0xff5152);
    box(x - 14, y + 7, 29, 1, 0x52bad1);
    for (int i = 0; i < 6; ++i) {
        int dir = (i % 2 ? 1 : -1);
        int foam = 11 + ((tick / 2 + i * 7) % 9) - dir * speed / 2;
        box(x + dir * foam - 2, y + 4 + i % 5, 2 + i % 3, 1, 0xb5eee6);
    }
}
