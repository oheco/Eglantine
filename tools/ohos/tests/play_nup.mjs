// SPDX-License-Identifier: GPL-3.0-or-later

import assert from 'node:assert/strict';
import { closeSync, constants, existsSync, mkdirSync, openSync, readFileSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { basename, resolve } from 'node:path';
import { performance } from 'node:perf_hooks';
import { setTimeout as delay } from 'node:timers/promises';
import { crc32 } from 'node:zlib';

function load(file) {
  const module = { exports: {} };
  process.dlopen(module, resolve(file));
  return module.exports;
}

const [, , source, limit, mode, ...inputs] = process.argv;
const codes = { a: 2024, b: 2023, up: 2012, down: 2013, left: 2014, right: 2015 };
const keys = inputs.map(text => text.split(':')).sort(([a], [b]) => Number(a) - Number(b));
const width = 960;
const height = 540;
const host = load('libeglantine_host.so');
const surface = load('consumer.so');
const keyboard = host.createKeyboard();
const benchmark = process.env.OHOS_NUP_MENU === '1';
const repeat = process.env.OHOS_NUP_RUN === '1';
const options = process.env.OHOS_NUP_OPTIONS;
const docked = process.env.OHOS_NUP_DOCKED === '1';
const fpsLimit = 30 * ((Number(options) >> 8) & 3);
const target = [0, 720, 1080, 1440, 2160][(Number(options) >> 10) & 7];
const files = resolve('files');
const cache = resolve('guest-cache');
if (!repeat) {
  mkdirSync(files);
  mkdirSync(cache);
}
let pending;
const imported = Date.now();
if (repeat) {
  pending = host.library(files, 'list', '', [], []);
} else {
  const fd = openSync(source, constants.O_RDONLY | constants.O_NOFOLLOW);
  try {
    pending = host.library(files, 'add', '', [basename(source)], [fd]);
  } finally {
    closeSync(fd);
  }
}
const result = JSON.parse(await pending);
assert.equal(result.code, 0, result.message);
const [item] = result.games;
assert.equal(item.format, 'NUP');
assert.equal(item.size, statSync(source).size);
assert.deepEqual(JSON.parse(await host.library(files, 'list', '', [], [])).games, result.games);
console.log(`NUP ${repeat ? 'reopened' : 'imported'} in ${Date.now() - imported} ms, bytes=${item.size}, nx2=${item.nx2}, icon=${!!item.icon}`);
keyboard.setFocused(true);
const launch = performance.now();
const run = host.runGame(surface.id, width, height, files, cache, keyboard, item.id, 0, docked, true,
                         ...(options === undefined ? [] : [Number(options)]));
const sinceLaunch = () => (performance.now() - launch) / 1000;
let lastStage = 0;
function progress() {
  const stage = keyboard.startupStage?.();
  if (stage && lastStage !== stage) {
    lastStage = stage;
    console.log(`stage=${stage} time=${sinceLaunch().toFixed(3)} shaders=${keyboard.shaderDone()}/${keyboard.shaderTotal()}`);
  }
}
const samples = new Set();
const deadline = Date.now() + 120000;
let start = 0;
let next = 0;
let frames = 0;
let visible = 0;
let pressed;
let done = false;
let menuStart = 0;
let menuFrames = 0;
let menuEnd = 0;
let menuSamples = 0;
let fps = 0;
let firstVisible = 0;
let pendingFences = 0;
let retired = 0;
let missed = 0;
run.then(() => { done = true; });
function isLanguageMenu(bytes) {
  const pixel = (x, y) => 3 * (y * width + x);
  const yellow = pixel(302, 174);
  const sky = pixel(30, 310);
  const white = pixel(400, 460);
  const other = pixel(302, 234);
  return bytes[yellow] > 220 && bytes[yellow + 1] > 180 && bytes[yellow + 2] < 135 &&
    bytes[sky + 2] > 185 && bytes[sky + 2] > bytes[sky] + 45 && bytes[white] > 207 &&
    bytes[white + 2] > 207 && bytes[other + 2] > 200;
}
const consume = () => {
  if (benchmark && frames > 0 && (Date.now() - start) / 1000 < next) {
    const status = surface.drain();
    if (status === null) {
      ++retired;
      assert.ok(++missed < 10, 'Ten consecutive frames were retired');
      return;
    }
    if (status !== undefined) {
      assert.equal(status, 0);
      missed = 0;
      ++frames;
    }
    return;
  }
  const data = surface.sample();
  if (data === null || data === false) {
    if (data === null) ++retired;
    else ++pendingFences;
    assert.ok(++missed < 10, 'Ten consecutive samples were unavailable');
    menuSamples = 0;
    menuStart = 0;
    return;
  }
  if (!data) return;
  missed = 0;
  ++frames;
  const bytes = Buffer.from(data);
  const elapsed = (Date.now() - start) / 1000;
  if (frames === 1) console.log(`First consumer buffer: ${elapsed.toFixed(2)} s`);
  if (elapsed < next) return;
  const crc = crc32(bytes);
  const levels = new Set();
  for (let i = 0; i < bytes.length; i += 13) levels.add(bytes[i]);
  if (levels.size > 8) ++visible;
  if (!firstVisible && visible) {
    firstVisible = sinceLaunch();
    console.log('first_nonblack_s=' + firstVisible.toFixed(3));
  }
  if (benchmark && isLanguageMenu(bytes)) {
    if (!menuStart) {
      menuStart = sinceLaunch();
      menuFrames = keyboard.frameCount();
      console.log('menu_s=' + menuStart.toFixed(3));
    }
    ++menuSamples;
    if (sinceLaunch() - menuStart >= 20) {
      menuEnd = sinceLaunch();
      fps = (keyboard.frameCount() - menuFrames) / (menuEnd - menuStart);
    }
  } else if (benchmark && menuStart) {
    menuStart = 0;
    menuSamples = 0;
  }
  if (!benchmark || menuStart || frames < 10 || Math.floor(elapsed) % 10 === 0) {
    console.log(`seconds=${elapsed.toFixed(2)} displayed=${keyboard.frameCount()} acquired=${frames} levels=${levels.size} crc=${crc.toString(16)}`);
  }
  next = elapsed + (benchmark ? 0.75 : visible ? 5 : 1);
  if (mode === 'capture' && !samples.has(crc) && levels.size > 8 &&
      (benchmark ? menuSamples === 1 || menuEnd : samples.size < 65)) {
    const rgba = Buffer.alloc(width * height * 4, 255);
    for (let i = 0; i < width * height; ++i) {
      rgba.writeUIntBE(bytes.readUIntBE(i * 3, 3), i * 4, 3);
    }
    writeFileSync(`frame-${repeat ? 'warm-' : ''}${String(frames).padStart(6, '0')}.rgba`, rgba, {flag: 'wx'});
  }
  samples.add(crc);
};
try {
  while (keyboard.gameState() === 1 && Date.now() < deadline) {
    progress();
    await delay(25);
  }
  assert.equal(keyboard.gameState(), 2, 'Guest never reached the running state');
  if (keyboard.executionMode) {
    const active = keyboard.executionMode();
    const requested = options === undefined ? 1 : 1 + ((Number(options) >> 6) & 3);
    assert.ok(active >= 1 && active <= 3);
    console.log(`execution_mode=${active} requested=${requested} fallback=${active !== requested}`);
    if (benchmark && options !== undefined) assert.equal(active, requested, 'Benchmark CPU path fell back');
  } else if (benchmark && (Number(options) & 192)) {
    assert.fail('Benchmark host does not report the active CPU path');
  }
  console.log('ready_s=' + sinceLaunch().toFixed(3));
  start = Date.now();
  while (!done && !menuEnd && Date.now() - start < Number(limit) * 1000) {
    progress();
    consume();
    if (pressed && (frames >= pressed.until || Date.now() >= pressed.expire)) {
      keyboard.keyEvent(codes[pressed.name], false);
      pressed = undefined;
      next = (Date.now() - start) / 1000 + 1;
    } else if (!pressed && keys.length && frames >= Number(keys[0][0])) {
      const [, name] = keys.shift();
      keyboard.keyEvent(codes[name], true);
      pressed = {name, until: frames + 3, expire: Date.now() + 400};
      console.log(`Controller ${name} at frame ${frames}`);
    }
    await delay(8);
  }
} finally {
  keyboard.setFocused(false);
  if (!done) keyboard.cancelClock();
  let releaseError = 0;
  while (!done) {
    const status = surface.drain();
    if (status) releaseError = status;
    await delay(10);
  }
  const code = await run;
  console.log(`Exit: ${code}, frames=${frames}, distinct samples=${samples.size}, nonuniform samples=${visible}, pending_fences=${pendingFences}, retired=${retired}`);
  const shaderDir = resolve(cache, 'profiles', item.id, 'eglantine', 'shader');
  if (existsSync(shaderDir)) {
    for (const name of readdirSync(shaderDir, {recursive: true})) {
      if (/^[0-9a-f]{16}\/(vulkan(_pipelines|_used)?|layouts)\.mythos\.bin$/.test(name)) {
        console.log('shader_cache', basename(name), statSync(resolve(shaderDir, name)).size);
      }
    }
  }
  const log = resolve(files, 'profiles', item.id, 'eglantine', 'log', 'eglantine_log.txt');
  if (existsSync(log)) {
    const lines = readFileSync(log, 'utf8').split('\n');
    for (const match of [/Pipeline disk replay:/, /Native graphics pipelines translate on/,
      /Async translation in the last/, /Driver pipeline builds in the last/, /nx2:vi2 last 600 presents:/,
      /NCE unmapped or protected data/, /OHOS native execution stopped/, /Fastmem .*failed:/,
      /OHOS NCE fault:/, /OHOS NCE interrupt delivery failed/, /nx2:vi2 composite image/,
      /no device mapping/, /OHOS display source:/,
      /OperationMode:/, /PerformanceMode:/, /SetSupportedNpadStyleSet:/, /OS::Fatal/, /VK_ERROR_/,
      /SetSupportedNpadIdType:/, /SetNpadJoyAssignmentMode/, /Applet.*[Cc]ontroller/, /\bBreak: /,
      /NCE cannot register/, /Cannot reserve .*fastmem/, /graphics path: emulated GPU/,
      /nx2 timeline \(/, /GPU pass timing:/, /GPU thread split:/, /OHOS present timings:/]) {
      const line = lines.findLast(value => match.test(value));
      if (line) console.log(line);
    }
  }
  assert.ok([0, 7].includes(code));
  if (process.env.OHOS_NUP_KEEP !== '1') {
    assert.equal(JSON.parse(await host.library(files, 'remove', item.id, [], [])).code, 0);
  }
  if (keyboard.startupStage) {
    assert.equal(keyboard.startupStage(), 0);
  }
  if (keyboard.executionMode) assert.equal(keyboard.executionMode(), 0);
  assert.equal(releaseError, 0, 'Unable to release a pending frame during shutdown');
}
assert.ok(frames >= 2 && visible >= 1, 'No visible guest frame was verified');
assert.equal(keys.length, 0, 'Guest did not reach all scheduled controller inputs');
if (benchmark) {
  assert.ok(menuEnd && fps > 0 && menuSamples >= 10, 'Not enough frames in the language menu');
  if (fpsLimit) assert.ok(fps <= fpsLimit + 0.3, `Exceeded requested ${fpsLimit} FPS cap: ${fps}`);
  if (keyboard.startupStage) assert.equal(lastStage, 5, 'Startup cover did not clear');
  console.log(`menu_benchmark=${repeat ? 'warm' : 'cold'} first_visible_s=${firstVisible.toFixed(2)} menu_s=${menuStart.toFixed(2)} duration_s=${(menuEnd - menuStart).toFixed(2)} fps=${fps.toFixed(2)} docked=${Number(docked)} limit=${fpsLimit} target=${target}`);
}
