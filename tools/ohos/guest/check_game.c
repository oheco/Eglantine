// SPDX-License-Identifier: GPL-3.0-or-later

#include <assert.h>
#include <stdio.h>
#include "tide.h"

static uint32_t picture[Width * Height];

int main(void) {
    Tide world = {0};
    update(&world, 0, false, false);
    assert(world.mode == Title);
    render(&world, picture);
    assert(picture[0] == rgba(0x192956));
    assert(picture[46 + Width * 66] == rgba(0xfff9bf));
    assert(picture[224 + Width * 100] == rgba(0xffef99));
    assert(picture[159 + Width * 146] == rgba(0xef5255));
    update(&world, 0, true, true);
    assert(world.mode == Sailing && world.magnet);
    for (int i = 0; i < 80; ++i) update(&world, 0, true, false);
    assert(world.score == 1 && world.locked && !world.magnet);
    for (int i = 0; i < 60; ++i) update(&world, 1, false, false);
    assert(world.x == 303 * 4 && !world.locked && world.energy == Energy);
    for (int i = 0; i < 80; ++i) update(&world, -1, false, false);
    assert(world.x == 17 * 4);
    for (int i = 0; i < 480; ++i) update(&world, 0, false, false);
    assert(world.mode == Lost && world.lives == 0 && world.best >= 1);
    update(&world, 0, true, true);
    assert(world.lives == 3 && world.best >= 1 && world.score == 0);
    for (int i = 0; i < 2000 && world.mode == Sailing; ++i) {
        int x = 0, max_y = 0;
        for (int j = 0; j < MaxStars; ++j) {
            Drop d = world.drops[j];
            if (d.speed && d.y > max_y) {
                max_y = d.y;
                x = d.x;
            }
        }
        int dx = x - world.x / 4;
        int input = max_y ? (dx > 5) - (dx < -5) : 0;
        update(&world, input, max_y > 100 * 16 && (dx > 9 || dx < -9), false);
        render(&world, picture);
    }
    assert(world.mode == Won && world.score == Goal && world.best == Goal);
    printf("Star Tide logic: PASS title, 4 colors, movement, pull, misses, replay, %d stars\n", Goal);
}
