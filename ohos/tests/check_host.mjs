import assert from 'node:assert/strict';
import { closeSync, existsSync, mkdirSync, openSync, readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { crc32 } from 'node:zlib';
import { checkLibrary } from '../../tools/ohos/tests/library.mjs';
import { checkNup } from '../../tools/ohos/tests/nup.mjs';

function load(file) {
  const module = { exports: {} };
  process.dlopen(module, resolve(file));
  return module.exports;
}

const host = load('libeglantine_host.so');
const surface = load('consumer.so');
assert.equal(host.hasCore, process.argv[3] === 'core');
assert.equal(host.hasDemo, existsSync('StarTide.nro'));
const expected = process.argv[2] === 'connected' ? 0 : -101;
const portState = value => expected === 0 ? value : -1;
const keyboard = host.createKeyboard();
const otherWindow = host.createKeyboard();
assert.equal(keyboard.keyEvent(2017, true), 0);
assert.equal(keyboard.pressedCount(), 0);
keyboard.setFocused(true);
for (const [first, last, scancode] of [[2017, 2042, 4], [2001, 2009, 30], [2000, 2000, 39],
  [2012, 2012, 82], [2013, 2013, 81], [2014, 2014, 80], [2015, 2015, 79],
  [2054, 2054, 40], [2050, 2050, 44], [2057, 2058, 45]]) {
  for (let code = first; code <= last; ++code) {
    assert.equal(keyboard.keyEvent(code, true), scancode + code - first);
    assert.equal(keyboard.keyEvent(code, true), scancode + code - first);
    assert.equal(keyboard.pressedCount(), 1);
    assert.equal(keyboard.readButton(code), portState(1));
    assert.equal(keyboard.keyEvent(code, false), scancode + code - first);
    keyboard.keyEvent(code, false);
    assert.equal(keyboard.pressedCount(), 0);
    assert.equal(keyboard.readButton(code), portState(0));
  }
}
for (const code of [-1, 0, 1, 2, 16, 18, 2016, 2049, 2070, 2147483647]) {
  assert.equal(keyboard.keyEvent(code, true), 0);
  assert.equal(keyboard.readButton(code), -1);
}
assert.equal(keyboard.pressedCount(), 0);
assert.equal(keyboard.keyEvent(2039, true), 26);
assert.equal(keyboard.keyEvent(2012, true), 82);
assert.equal(keyboard.pressedCount(), 2);
assert.equal(otherWindow.keyEvent(2039, true), 0);
assert.equal(otherWindow.pressedCount(), 0);
assert.equal(otherWindow.readButton(2039), portState(0));
assert.equal(keyboard.readButton(2039), portState(1));
for (const code of [NaN, Infinity, 2017.5, 2 ** 32 + 2017, '2017', null, 2017n]) {
  assert.throws(() => keyboard.keyEvent(code, true), TypeError);
  assert.throws(() => keyboard.readButton(code), TypeError);
}
assert.throws(() => keyboard.keyEvent(2012, 0), TypeError);
assert.throws(() => keyboard.keyEvent(2012), TypeError);
assert.throws(() => keyboard.setFocused(1), TypeError);
assert.throws(() => keyboard.pressedCount.call({}), TypeError);
assert.equal(keyboard.pressedCount(), 2);
keyboard.setFocused(false);
assert.equal(keyboard.pressedCount(), 0);
assert.equal(keyboard.readButton(2039), portState(0));
assert.equal(keyboard.readButton(2012), portState(0));
assert.equal(keyboard.keyEvent(2012, true), 0);
keyboard.setFocused(true);
assert.equal(keyboard.pressedCount(), 0);
keyboard.keyEvent(2012, true);
keyboard.keyEvent(2039, false);
assert.equal(keyboard.pressedCount(), 1);
keyboard.setFocused(false);
assert.equal(keyboard.pressedCount(), 0);
console.log('N-API keyboard: 44 scancodes, focus, release, repeats, chords, isolation and validation passed');
console.log(`InputCommon keyboard port 0: ${expected === 0 ? 'PASS' : 'unconnected'}`);

for (const extent of [0, -1, 8193, NaN, 0.1, 2 ** 32 + 1]) {
  assert.throws(() => host.present(surface.id, extent, 180), TypeError);
}
assert.equal(await host.present(0n, 320, 180), -103);
console.log('Invalid extent and unavailable surface checks passed');
for (let frame = 1; frame <= 2; ++frame) {
  const code = await host.present(surface.id, 320, 180);
  assert.equal(code, expected);
  console.log(`N-API consumer surface 320x180: attempt ${frame}, status ${code}`);
}

const files = resolve('app files');
const cache = resolve('app cache');
mkdirSync(files);
mkdirSync(cache);
for (const invalid of ['', 'relative', `${files}\0x`, files, 12]) {
  assert.throws(() => host.runClock(surface.id, 320, 180, files, invalid, keyboard), TypeError);
}
assert.throws(() => host.runClock(surface.id, 320, 180, files, cache, {}), TypeError);
assert.throws(() => keyboard.cancelClock.call({}), TypeError);
assert.throws(() => keyboard.setPaused(1), TypeError);
assert.throws(() => keyboard.gameState.call({}), TypeError);
assert.throws(() => keyboard.resize(1, 0), TypeError);
assert.throws(() => host.library(files, 'add', '', ['main'], []), TypeError);
assert.throws(() => host.library(files, 'list', '', [], [0]), TypeError);
assert.throws(() => host.library(files, 'add', '', ['no.nro'], [-1]), TypeError);
assert.throws(() => host.runGame(surface.id, 320, 180, files, cache, keyboard, 'demo', 101, false, false), TypeError);
assert.equal(keyboard.frameCount(), 0);
assert.equal(keyboard.gameState(), 0);
assert.equal(await host.runClock(0n, 320, 180, files, cache, keyboard), -103);
const runClock = () => host.runClock(surface.id, 320, 180, files, cache, keyboard);
if (host.hasCore) {
  const cancelled = runClock();
  keyboard.cancelClock();
  assert.equal(await cancelled, 7);
  keyboard.setFocused(true);
  keyboard.keyEvent(2024, true);
  keyboard.keyEvent(2012, true);
  assert.equal(await runClock(), 0);
  keyboard.setFocused(false);
  assert.equal(await runClock(), 0);
  assert.ok(readdirSync(files).includes('eglantine'));
  assert.ok(readdirSync(cache).includes('eglantine'));
  assert.ok(!readdirSync(cache).some(entry => entry.startsWith('eglantine-clock-')));
  console.log('NX2 clock boot: PASS cancellation, two runs and guest cleanup');
  const main = resolve('guest files', 'main');
  const metadata = resolve('guest files', 'main.npdm');
  const nro = resolve('guest.nro');
  const bytes = readFileSync(main).subarray(0x100);
  writeFileSync(nro, bytes);
  const submit = (fd, meta) => host.runHomebrew(surface.id, 320, 180, files, cache, keyboard, fd, meta);
  const launch = (program, npdm) => {
    const fd = openSync(program, 'r');
    const meta = npdm ? openSync(npdm, 'r') : -1;
    try {
      return submit(fd, meta);
    } finally {
      closeSync(fd);
      if (meta >= 0) closeSync(meta);
    }
  };
  const writable = openSync(nro, 'r+');
  try {
    for (const invalid of [-1, 0, writable, NaN, 5.75, 2 ** 32 + writable]) {
      assert.throws(() => submit(invalid, -1), TypeError);
    }
  } finally {
    closeSync(writable);
  }
  assert.equal(await launch(metadata), 14);
  assert.equal(await launch(nro), 0);
  assert.equal(await launch(main, metadata), 0);
  const loop = resolve('loop.nro');
  bytes.writeUInt32LE(0x14000000, 0x80);
  writeFileSync(loop, bytes);
  const ready = () => readdirSync(cache).some(entry => entry.startsWith('eglantine-guest-') &&
    existsSync(resolve(cache, entry, 'data', 'eglantine')));
  const stopAndRestart = async (probe, failure) => {
    const running = launch(loop);
    const deadline = Date.now() + 30000;
    try {
      while (!probe() && Date.now() < deadline) {
        await new Promise(resolve => setTimeout(resolve, 20));
      }
      assert.ok(probe(), failure);
      assert.equal(await launch(nro), 8);
    } finally {
      keyboard.cancelClock();
    }
    assert.equal(await running, 7);
    assert.equal(await launch(nro), 0);
    assert.ok(!readdirSync(cache).some(entry => entry.startsWith('eglantine-guest-')));
  };
  await stopAndRestart(ready, 'Guest did not finish input validation');
  const signal = readFileSync('cancel.bin');
  const marker = 'OHOS-ARM64-READY-TO-CANCEL';
  assert.ok(signal.includes(marker) && signal.length <= 0x1000 - 0x80);
  signal.copy(bytes, 0x80);
  writeFileSync(loop, bytes);
  const log = resolve(files, 'eglantine', 'log', 'eglantine_log.txt');
  const executed = () => readFileSync(log).includes(`OutputDebugString: ${marker}`);
  assert.equal(executed(), false);
  await stopAndRestart(executed, 'Guest did not call OutputDebugString');
  console.log('Running cancellation: PASS guest marker and restart');
  console.log('Homebrew handles: PASS NRO, ExeFS, read-only, busy, cancellation and cleanup');
  await checkLibrary(host, files, nro, main, metadata);
  const add = async (...paths) => {
    const fds = paths.map(p => openSync(p, 'r'));
    let response;
    try {
      response = host.library(files, 'add', '', paths.map(p => p.split('/').at(-1)), fds);
    } finally {
      fds.forEach(fd => closeSync(fd));
    }
    const item = JSON.parse(await response);
    assert.equal(item.code, 0, JSON.stringify(item));
    return item.id;
  };
  const remove = async id => JSON.parse(await host.library(files, 'remove', id, [], [])).code;
  const start = (id, volume = 65, docked = false, linear = false, ...options) =>
    host.runGame(surface.id, 320, 180, files, cache, keyboard, id, volume, docked, linear, ...options);
  const until = async (probe, reason, timeout = 35000) => {
    const deadline = Date.now() + timeout;
    while (!probe()) {
      if (Date.now() >= deadline || keyboard.gameState() === 0) {
        assert.fail(`${reason}: state=${keyboard.gameState()}, frames=${keyboard.frameCount()}`);
      }
      await delay(15);
    }
  };
  for (const options of [NaN, -1, 0.1, 24, 31, 56, 88, 152, 192, 255, 280, 704, 768, 783,
    1032, 2064, 5120, 7168, 8192, 2 ** 32, '1']) {
    assert.throws(() => start('demo', 0, false, false, options), TypeError);
  }
  assert.equal(keyboard.startupStage(), 0);
  assert.equal(keyboard.executionMode(), 0);
  assert.equal(await start('0'.repeat(32)), 15);
  assert.equal(keyboard.startupStage(), 0);
  const single = await add(nro);
  const pair = await add(main, metadata);
  assert.equal(await start(single, 0), 0);
  const data = id => resolve(files, 'profiles', id, 'eglantine');
  assert.ok(existsSync(data(single)));
  const markerFile = resolve(data(single), 'sdmc', 'session.txt');
  writeFileSync(markerFile, 'per-game storage', { flag: 'wx' });
  assert.equal(await start(pair, 85, true, true, 47), 0);
  assert.equal(await start(pair, 0, false, true, 103), 0);
  assert.equal(await start(pair, 0, false, true, 167), 0);
  assert.equal(await start(pair, 0, false, true, 39), 0);
  for (const flags of [256, 512, 1024, 2048 | 256 | 39, 3072 | 512 | 103, 4096 | 39]) {
    assert.equal(await start(pair, 0, false, true, flags), 0);
  }
  assert.ok(!existsSync(resolve(data(pair), 'sdmc', 'session.txt')));
  assert.equal(await remove(single), 0);
  assert.equal(await start(single), 15);
  assert.equal(await add(nro), single);
  assert.equal(await start(single), 0);
  assert.equal(readFileSync(markerFile, 'utf8'), 'per-game storage');
  const looping = await add(loop);
  const session = start(looping);
  try {
    assert.equal(keyboard.gameState(), 1);
    assert.ok([1, 2, 3, 4].includes(keyboard.startupStage()));
    assert.equal(await start(looping), 8);
    await until(() => keyboard.gameState() === 2, 'Library game never started');
    assert.equal(keyboard.executionMode(), 1);
    assert.equal(keyboard.startupStage(), 4);
    assert.equal(await remove(looping), 8);
    keyboard.setPaused(true);
    await until(() => keyboard.gameState() === 3, 'Pause not acknowledged');
    keyboard.resize(640, 360);
    keyboard.setPaused(false);
    await until(() => keyboard.gameState() === 2, 'Resume not acknowledged');
    keyboard.setPaused(true);
    await until(() => keyboard.gameState() === 3, 'Second pause not acknowledged');
  } finally {
    keyboard.cancelClock();
    assert.equal(await session, 7);
  }
  assert.equal(keyboard.gameState(), 0);
  assert.equal(keyboard.startupStage(), 0);
  assert.equal(keyboard.executionMode(), 0);
  assert.equal(await remove(looping), 0);
  assert.equal(await start(pair), 0);
  assert.equal(await remove(pair), 0);
  assert.equal(await remove(single), 0);
  await checkNup(host, files, main, metadata, start, remove);
  console.log('Game session: PASS persistent isolated data, launch, busy, pause, resize, resume, stop, restart');
  if (host.hasDemo) {
    const demo = await add(resolve('StarTide.nro'));
    for (const [id, flags, docked] of [['demo', 15, false], ['demo', 103 | 256, true],
      ['demo', 167 | 512, false], [demo, 16, false]]) {
      const observed = new Set();
      let samples = 0;
      const sample = () => {
        const pixels = surface.sample();
        if (pixels) {
          const bytes = new Uint8Array(pixels);
          assert.equal(bytes.length, 320 * 180 * 3);
          if (new Set(bytes).size > 8) {
            observed.add(crc32(bytes));
            ++samples;
          }
        }
      };
      keyboard.setFocused(true);
      const playing = start(id, 0, docked, true, flags);
      const drain = setInterval(sample, 10);
      try {
        await until(() => keyboard.frameCount() >= 3 && samples >= 2, 'No guest VI presentation');
        await until(() => keyboard.startupStage() === 5, 'Visible guest frames still covered by startup UI');
        const backend = keyboard.executionMode();
        assert.ok(backend >= 1 && backend <= 1 + ((flags >> 6) & 3));
        const limit = ((flags >> 8) & 3) * 30;
        console.log('Star Tide CPU:', flags & 255, 'active:', backend, 'limit:', limit, 'docked:', docked);
        if (limit) {
          const begin = performance.now();
          const first = keyboard.frameCount();
          await until(() => keyboard.frameCount() >= first + 12, 'Limited frames stalled');
          const frames = keyboard.frameCount() - first;
          const elapsed = performance.now() - begin;
          assert.ok(frames <= 2 + elapsed * limit / 1000, `${frames} frames in ${elapsed} ms at ${limit} FPS`);
        }
        assert.ok(keyboard.shaderDone() <= keyboard.shaderTotal());
        keyboard.keyEvent(2024, true);
        keyboard.keyEvent(2015, true);
        await until(() => observed.size >= 3 && samples >= 8, 'Guest frames are static');
        keyboard.setFocused(false);
        keyboard.setPaused(true);
        await until(() => keyboard.gameState() === 3, 'Game pause not acknowledged');
        await delay(350);
        const frozen = keyboard.frameCount();
        await delay(250);
        assert.equal(keyboard.frameCount(), frozen);
        keyboard.setPaused(false);
        await until(() => keyboard.frameCount() > frozen + 2, 'Frames did not resume');
        console.log('Star Tide frames:', id === 'demo' ? 'bundled' : 'imported', keyboard.frameCount(),
          'distinct samples:', observed.size);
      } finally {
        clearInterval(drain);
        keyboard.setFocused(false);
        keyboard.cancelClock();
        while (keyboard.gameState() !== 0) {
          assert.equal(surface.drain() ?? 0, 0, 'Unable to release the pending game frame');
          await delay(10);
        }
        assert.equal(await playing, 7);
        assert.equal(keyboard.startupStage(), 0);
        assert.equal(keyboard.executionMode(), 0);
      }
    }
    assert.equal(await remove(demo), 0);
    console.log('Star Tide: PASS real VI frames, embedded and imported, pause, resume, stop');
  }
} else {
  assert.equal(await runClock(), -105);
  assert.deepEqual(readdirSync(files), []);
  assert.deepEqual(readdirSync(cache), []);
  console.log('NX2 clock module: not packaged');
}
