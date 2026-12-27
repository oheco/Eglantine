// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdbool.h>
#include "sea.h"

enum Mode { Title, Sailing, Lost, Won };
enum { Goal = 24, MaxStars = 5, Energy = 100, SailY = 145, StartX = 160 };

typedef struct {
    int x, y, speed;
} Drop;

typedef struct {
    enum Mode mode;
    unsigned tick, seed;
    int x, speed, lives, score, best, energy, next, prev;
    int flash, splash, flash_x;
    bool magnet, locked;
    Drop drops[MaxStars];
} Tide;

static int clamp(int x, int lo, int hi) {
    return x < lo ? lo : x > hi ? hi : x;
}

static void release_star(Tide* game) {
    for (int i = 0; i < MaxStars; ++i) {
        Drop* star = &game->drops[i];
        if (star->speed) continue;
        game->seed = game->seed * 1664525u + 1013904223u;
        int distance = 55 + (int)(game->seed % 50);
        if ((game->seed >> 30) & 1) distance = -distance;
        int x = game->prev + distance;
        if (x < 19 || x > 301) x = game->prev - distance;
        game->prev = x;
        *star = (Drop){x, 14 * 16, 20 + game->score};
        game->next = 48 - game->score;
        break;
    }
}

static void update(Tide* game, int direction, bool action, bool pressed) {
    ++game->tick;
    if (game->mode != Sailing) {
        if (!pressed && !(game->mode == Title && direction)) return;
        *game = (Tide){.mode = Sailing, .tick = game->tick, .seed = game->tick + 31,
                       .x = StartX * 4, .energy = Energy, .lives = 3, .best = game->best,
                       .next = 46, .prev = StartX, .drops = {{StartX, 36 * 16, 20}}};
    }
    int target = 20 * direction;
    game->speed += clamp(target - game->speed, -6, 6);
    game->x = clamp(game->x + game->speed, 17 * 4, 303 * 4);
    if (!action) game->locked = false;
    game->magnet = action && !game->locked;
    if (game->magnet) {
        game->energy = clamp(game->energy - 3, 0, Energy);
        if (game->energy == 0) game->locked = true;
    } else if (game->energy < Energy) {
        ++game->energy;
    }
    if (game->flash) --game->flash;
    if (game->splash) --game->splash;
    if (--game->next <= 0) release_star(game);
    for (int i = 0; i < MaxStars; ++i) {
        Drop* drop = &game->drops[i];
        if (!drop->speed) continue;
        drop->y += drop->speed;
        const int to_boat = game->x / 4 - drop->x;
        if (game->magnet && drop->y > 56 * 16 && to_boat >= -61 && to_boat <= 61)
            drop->x += clamp(to_boat, -4, 4);
        if (drop->y >= (SailY - 20) * 16 && to_boat >= -19 && to_boat <= 19) {
            drop->speed = 0;
            game->flash = 14;
            game->flash_x = drop->x;
            if (++game->score > game->best) game->best = game->score;
            if (game->score == Goal) {
                game->mode = Won;
                return;
            }
        } else if (drop->y >= (SailY + 6) * 16) {
            drop->speed = 0;
            game->splash = 12;
            game->flash_x = drop->x;
            if (--game->lives == 0) {
                game->mode = Lost;
                return;
            }
        }
    }
}

static void glyph(int x, int y, char ch, int unit, uint32_t color) {
    static const unsigned char rows[91][7] = {
        ['0'] = {14,17,19,21,25,17,14}, ['1'] = {4,12,4,4,4,4,14},
        ['2'] = {14,17,1,6,8,16,31}, ['3'] = {30,1,1,14,1,1,30},
        ['4'] = {2,6,10,18,31,2,2}, ['5'] = {31,16,16,30,1,1,30},
        ['6'] = {14,16,16,30,17,17,14}, ['7'] = {31,1,2,4,8,8,8},
        ['8'] = {14,17,17,14,17,17,14}, ['9'] = {14,17,17,15,1,1,14},
        ['A'] = {14,17,17,31,17,17,17}, ['B'] = {30,17,17,30,17,17,30},
        ['C'] = {15,16,16,16,16,16,15}, ['D'] = {30,17,17,17,17,17,30},
        ['E'] = {31,16,16,30,16,16,31}, ['F'] = {31,16,16,30,16,16,16},
        ['G'] = {15,16,16,23,17,17,15}, ['H'] = {17,17,17,31,17,17,17},
        ['I'] = {31,4,4,4,4,4,31}, ['J'] = {7,2,2,2,2,18,12},
        ['K'] = {17,18,20,24,20,18,17}, ['L'] = {16,16,16,16,16,16,31},
        ['M'] = {17,27,21,21,17,17,17}, ['N'] = {17,25,25,21,19,19,17},
        ['O'] = {14,17,17,17,17,17,14}, ['P'] = {30,17,17,30,16,16,16},
        ['Q'] = {14,17,17,17,21,18,13}, ['R'] = {30,17,17,30,20,18,17},
        ['S'] = {15,16,16,14,1,1,30}, ['T'] = {31,4,4,4,4,4,4},
        ['U'] = {17,17,17,17,17,17,14}, ['V'] = {17,17,17,17,17,10,4},
        ['W'] = {17,17,17,21,21,21,10}, ['X'] = {17,17,10,4,10,17,17},
        ['Y'] = {17,17,10,4,4,4,4}, ['Z'] = {31,1,2,4,8,16,31},
        ['/'] = {1,1,2,4,8,16,16}, ['+'] = {0,4,4,31,4,4,0},
    };
    for (int j = 0; j < 7; ++j) {
        for (int i = 0; i < 5; ++i) {
            if (rows[(unsigned char)ch][j] & (16 >> i))
                box(x + i * unit, y + j * unit, unit, unit, color);
        }
    }
}

static void label(int center, int y, const char* text, int scale, uint32_t color) {
    int length = 0;
    while (text[length]) ++length;
    int x = center - (6 * length - 1) * scale / 2;
    for (int i = 0; i < length; ++i) {
        glyph(x, y, text[i], scale, color);
        x += 6 * scale;
    }
}

static void number(int x, int y, int value, uint32_t color) {
    glyph(x, y, '0' + value / 10, 1, color);
    glyph(x + 6, y, '0' + value % 10, 1, color);
}

static void headline(const char* name, int y, int scale) {
    label(162, y + 4, name, scale, 0x251d47);
    label(158, y, name, scale, 0x251d47);
    label(162, y, name, scale, 0x251d47);
    label(160, y - 2, name, scale, 0x251d47);
    label(160, y + 2, name, scale, 0xdc694e);
    label(160, y, name, scale, 0xfff2be);
}

static void heart(int x, int y, bool filled) {
    static const unsigned char shape[7] = {54,127,127,127,62,28,8};
    for (int j = 0; j < 7; ++j) {
        for (int i = 0; i < 7; ++i) {
            if (shape[j] & (1 << i)) pixel(x + i, y + j, filled ? 0xff6264 : 0x674267);
        }
    }
    if (filled) box(x + 1, y + 1, 2, 1, 0xffcdc2);
}

static void controls(bool retry) {
    box(119, 65, 83, 17, 0x2a2049);
    box(117, 67, 87, 13, 0x2a2049);
    box(120, 65, 81, 1, 0xffdb9b);
    box(127, 68, 7, 11, 0xfed681);
    box(125, 70, 11, 7, 0xfed681);
    glyph(128, 70, 'A', 1, 0x271f42);
    label(167, 70, retry ? "AGAIN" : "SET SAIL", 1, 0xfff0cf);
}

static void render(Tide* game, uint32_t* frame) {
    canvas = frame;
    const unsigned tick = game->tick;
    sky(tick);
    sea(tick);
    if (game->mode == Title) {
        headline("STAR TIDE", 21 + wave(tick / 9, 1), 4);
        star(30, 27 + wave(tick / 4, 3));
        star(285, 32 + wave(tick / 5, 3));
        star(88, 59 + wave(tick / 3, 2));
        star(245, 65 + wave(tick / 3, 2));
        star(160, 104 + wave(tick / 4, 3));
        glow(160, 37, 3, 0xffd26e);
        controls(false);
        boat(StartX + wave(tick / 3 + 6, 6), SailY, 0, tick);
        label(160, 165, "CATCH 24 STARS", 1, 0xc3eeed);
        return;
    }
    const int x = game->x / 4;
    if (game->mode == Sailing) {
        for (int i = 0; i < MaxStars; ++i) {
            const Drop* d = &game->drops[i];
            if (!d->speed) continue;
            const int y = d->y / 16;
            box(d->x, y - 11, 1, 5, 0xffdfa0);
            box(d->x - 3, y - 9, 1, 2, 0xffcb71);
            star(d->x, y);
        }
        if (game->magnet) {
            for (int i = 0; i < 11; ++i) {
                int dx = (i - 5) * 8;
                int dy = ((int)tick * 2 + i * 19) % 46;
                glow(x + dx * (dy + 20) / 58, SailY - 10 - dy, 1, 0xadffef);
            }
        }
        if (game->flash) {
            const int t = 14 - game->flash;
            for (int i = 0; i < 5; ++i)
                glow(game->flash_x + (i - 2) * t, SailY - 23 - t - i % 2 * t, 1, 0xffee8e);
        }
        if (game->splash) {
            const int t = 12 - game->splash;
            for (int i = 0; i < 4; ++i)
                box(game->flash_x + (i * 2 - 3) * t / 2, SailY + 5 - t * (12 - t) / 3, 2, 2, 0xafeced);
        }
    } else {
        headline(game->mode == Won ? "FULL HAUL" : "TIDE OUT", 23, 3);
        label(144, 52, "BEST", 1, 0xfff2be);
        number(166, 52, game->best, 0xfff2be);
        controls(true);
    }
    boat(x, SailY, game->speed / 4, tick);
    box(0, 0, Width, 16, 0x101e43);
    star(13, 8);
    number(24, 5, game->score, 0xffedb2);
    glyph(38, 5, '/', 1, 0x9392b7);
    number(47, 5, Goal, 0xffedb2);
    for (int i = 0; i < 3; ++i) heart(279 + 12 * i, 5, i < game->lives);
    label(134, 5, "PULL", 1, 0x9fe5dc);
    box(152, 5, 44, 7, 0x42517d);
    box(153, 6, game->energy * 42 / Energy, 5, game->locked ? 0xff896b : 0x75edcd);
    label(160, 165, "A  MAGNET      +  EXIT", 1, 0xbfeaed);
}
