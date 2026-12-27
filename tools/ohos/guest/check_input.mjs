// SPDX-License-Identifier: GPL-3.0-or-later

import assert from 'node:assert/strict';
import { closeSync, mkdirSync, openSync } from 'node:fs';
import { resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';

function load(name) {
  const module = { exports: {} };
  process.dlopen(module, resolve(name));
  return module.exports;
}

const host = load('libeglantine_host.so');
const surface = load('consumer.so');
const keyboard = host.createKeyboard();
const files = resolve('files');
const cache = resolve('cache');
mkdirSync(files);
mkdirSync(cache);
const fd = openSync(process.argv[2], 'r');
const session = host.runHomebrew(surface.id, 320, 180, files, cache, keyboard, fd, -1);
closeSync(fd);
let finished = false;
session.then(() => { finished = true; });
const deadline = Date.now() + 45000;

async function until(test, description) {
  while (Date.now() < deadline && !finished) {
    const data = surface.sample();
    if (data) {
      const pixels = Buffer.from(data);
      const rgb = (x, y) => pixels.readUIntBE(3 * (y * 320 + x), 3);
      let total = 0;
      let count = 0;
      for (let y = 144; y <= 150; ++y) {
        for (let x = 0; x < 320; ++x) {
          if (rgb(x, y) === 0xef5255) {
            total += x;
            ++count;
          }
        }
      }
      const center = Math.round(total / count);
      if (count > 20 && test(rgb, center)) {
        console.log(`${description}: hull x=${center}`);
        return;
      }
    }
    await delay(8);
  }
  assert.fail(`Guest did not reach ${description}`);
}

try {
  keyboard.setFocused(true);
  await until(rgb => rgb(0, 0) === 0x192956, 'title');
  keyboard.keyEvent(2024, true);
  await until(rgb => rgb(0, 0) === 0x101e43 && rgb(279, 7) === 0xff6264, 'A started a round');
  keyboard.keyEvent(2024, false);
  keyboard.keyEvent(2015, true);
  await until((_, center) => center > 210, 'right');
  keyboard.keyEvent(2015, false);
  keyboard.keyEvent(2014, true);
  await until((_, center) => center < 120, 'left');
  keyboard.keyEvent(2014, false);
  keyboard.keyEvent(2058, true);
  while (!finished && Date.now() < deadline) {
    surface.sample();
    await delay(8);
  }
  assert.ok(finished, 'No exit after Plus');
  assert.equal(await session, 0);
  console.log('Star Tide HID: PASS A, right, left, Plus and normal guest exit');
} finally {
  keyboard.setFocused(false);
  if (!finished) {
    keyboard.cancelClock();
    await session;
  }
}
