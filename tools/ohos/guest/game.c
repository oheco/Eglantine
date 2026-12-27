// SPDX-License-Identifier: GPL-3.0-or-later

#include "services/vi.h"
#include "display/framebuffer.h"
#include "runtime/pad.h"
#include "arm/counter.h"
#include "tide.h"

void tide_check(Result result);

void tide_main(void) {
    ViDisplay display;
    ViLayer layer;
    NWindow window;
    Framebuffer buffer;
    PadState pad;
    tide_check(hidInitialize());
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    tide_check(viInitialize(ViServiceType_Application));
    tide_check(viOpenDefaultDisplay(&display));
    tide_check(viCreateLayer(&display, &layer));
    tide_check(viSetLayerScalingMode(&layer, ViScalingMode_FitToLayer));
    tide_check(nwindowCreateFromLayer(&window, &layer));
    tide_check(framebufferCreate(&buffer, &window, Width, Height, PIXEL_FORMAT_RGBA_8888, 2));
    tide_check(framebufferMakeLinear(&buffer));
    Tide game = {0};
    const u64 step = armGetSystemTickFreq() / 30;
    u64 next = armGetSystemTick();
    bool pressed = false;
    for (;;) {
        padUpdate(&pad);
        const u64 down = padGetButtonsDown(&pad), held = padGetButtons(&pad);
        if (down & HidNpadButton_Plus) break;
        if (down & HidNpadButton_A) pressed = true;
        int direction = !!(held & HidNpadButton_AnyRight) - !!(held & HidNpadButton_AnyLeft);
        const u64 now = armGetSystemTick();
        if (now < next) {
            svcSleepThread(armTicksToNs(next - now));
            continue;
        }
        if (now - next > 3 * step) next = now;
        do {
            update(&game, direction, held & HidNpadButton_A, pressed);
            pressed = false;
            next += step;
        } while (next <= now);
        render(&game, framebufferBegin(&buffer, NULL));
        framebufferEnd(&buffer);
    }
    framebufferClose(&buffer);
    nwindowClose(&window);
    viCloseLayer(&layer);
    viCloseDisplay(&display);
    viExit();
    hidExit();
}
