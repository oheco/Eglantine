// SPDX-License-Identifier: GPL-3.0-or-later

import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { chmodSync, closeSync, existsSync, lstatSync, openSync, readFileSync, realpathSync,
  renameSync, statSync, symlinkSync, unlinkSync, utimesSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';

const digest = data => createHash('sha256').update(data).digest();

function fixture(main, metadata) {
  const strings = Buffer.from('exefsmainmain.npdm');
  const pool = 48 + 64 + 2 * 24 + 2 * 80 + 3 * 4;
  const toc = Buffer.alloc(pool + strings.length);
  toc.set([84, 79, 67, 1]);
  toc.writeUInt32LE(1, 4);
  toc.writeBigUInt64LE(2n, 8);
  toc.writeBigUInt64LE(2n, 16);
  toc.writeBigUInt64LE(BigInt(pool), 24);
  toc.writeBigUInt64LE(BigInt(strings.length), 32);
  toc.writeBigUInt64LE(metadata.readBigUInt64LE(0x90), 48);
  toc.writeUInt32LE(1, 48 + 12);
  toc.writeUInt32LE(0xffffffff, 48 + 16);
  toc.writeUInt32LE(1, 112 + 12);
  toc.writeUInt32LE(5, 136 + 4);
  toc.writeUInt32LE(1, 136 + 8);
  toc.writeUInt32LE(2, 136 + 12);
  for (let i = 0; i < 3; ++i) toc.writeUInt32LE(i + 1, pool - 12 + i * 4);
  strings.copy(toc, pool);
  const blob = (128 + toc.length + 15) & ~15;
  const image = Buffer.alloc(blob + main.length + metadata.length + 4 * 1024 * 1024);
  for (const [pos, name, offset, data] of [[160, 'main', blob, main], [240, 'main.npdm', blob + main.length, metadata]]) {
    toc.writeUInt32LE(strings.indexOf(name), pos);
    toc.writeUInt32LE(name.length, pos + 4);
    toc.writeBigUInt64LE(BigInt(data.length), pos + 8);
    toc.writeBigUInt64LE(BigInt(offset), pos + 16);
    toc.writeBigUInt64LE(BigInt(data.length), pos + 24);
    digest(data).copy(toc, pos + 32);
    data.copy(image, offset);
  }
  image.set([78, 85, 80, 1, 128, 0, 1, 0]);
  image.writeBigUInt64LE(128n, 8);
  image.writeBigUInt64LE(BigInt(toc.length), 16);
  digest(toc).copy(image, 24);
  image.writeBigUInt64LE(BigInt(blob), 56);
  image.writeBigUInt64LE(BigInt(image.length), 64);
  image.writeUInt32LE(1, 72);
  toc.copy(image, 128);
  return image;
}

export async function checkNup(host, files, main, npdm, start, remove) {
  const submit = async (name, data) => {
    writeFileSync(name, data, {flag: 'wx'});
    const fd = openSync(name, 'r');
    let response;
    try {
      response = host.library(files, 'add', '', [name], [fd]);
    } finally {
      closeSync(fd);
    }
    return JSON.parse(await response);
  };
  const raw = readFileSync(main);
  const metadata = readFileSync(npdm);
  const image = fixture(raw, metadata);
  const item = await submit('Test title.NUP', image);
  assert.equal(item.code, 0);
  assert.deepEqual(item.games, [{id: item.id, title: 'Test title', format: 'NUP', nx2: true,
                                size: image.length, icon: ''}]);
  const length = Buffer.alloc(8);
  length.writeBigUInt64LE(BigInt(image.length));
  assert.equal(item.id, createHash('sha256').update('program.nup\0').update(length).update(image)
    .digest('hex').slice(0, 32));
  const root = join(files, 'eglantine-library', item.id);
  const manifest = join(root, 'game.json');
  const file = join(root, 'input/nup/program.nup');
  const record = () => JSON.parse(readFileSync(manifest, 'utf8'));
  const mode = path => statSync(path).mode & 0o777;
  assert.equal(realpathSync(file), file);
  assert.equal(realpathSync(manifest), manifest);
  assert.equal(mode(file), 0o400);
  assert.equal(mode(manifest), 0o400);
  assert.match(record().snapshot, /^[0-9a-f]{64}$/);
  const initial = statSync(manifest, {bigint: true}).ino;
  assert.equal(await start(item.id), 0);
  assert.equal(statSync(manifest, {bigint: true}).ino, initial);
  const v6 = record();
  delete v6.snapshot;
  chmodSync(file, 0o600);
  chmodSync(manifest, 0o600);
  writeFileSync(manifest, JSON.stringify(v6));
  const epoch = 1600000000;
  utimesSync(file, epoch, epoch);
  assert.equal(await start(item.id), 0);
  assert.equal(mode(file), 0o400);
  assert.equal(mode(manifest), 0o400);
  assert.match(record().snapshot, /^[0-9a-f]{64}$/);
  const upgraded = record().snapshot;
  assert.notEqual(statSync(manifest, {bigint: true}).ino, initial);
  assert.equal(await start(item.id), 0);
  assert.equal(record().snapshot, upgraded);
  const damaged = Buffer.from(image);
  damaged[damaged.length - 1] ^= 1;
  chmodSync(file, 0o600);
  writeFileSync(file, damaged);
  utimesSync(file, epoch, epoch);
  chmodSync(file, 0o400);
  assert.equal(statSync(file).mtimeMs, epoch * 1000);
  assert.equal(await start(item.id), 15);
  assert.equal(record().snapshot, upgraded);
  const source = resolve('Test title.NUP');
  const backup = join(root, 'replaced.nup');
  assert.equal(dirname(realpathSync(file)), join(root, 'input/nup'));
  assert.ok(!existsSync(backup));
  renameSync(file, backup);
  assert.equal(realpathSync(backup), backup);
  unlinkSync(backup);
  symlinkSync(source, file);
  try {
    assert.equal(await start(item.id), 15);
  } finally {
    assert.ok(lstatSync(file).isSymbolicLink() && realpathSync(file) === source);
    unlinkSync(file);
  }
  writeFileSync(file, image, {flag: 'wx', mode: 0o400});
  utimesSync(file, epoch, epoch);
  const extra = join(dirname(file), 'extra');
  writeFileSync(extra, 'unlisted file', {flag: 'wx'});
  try {
    assert.equal(await start(item.id), 15);
  } finally {
    assert.equal(realpathSync(extra), extra);
    unlinkSync(extra);
  }
  assert.equal(await start(item.id), 0);
  assert.notEqual(record().snapshot, upgraded);
  assert.deepEqual(readFileSync(source), image);
  assert.equal(await remove(item.id), 0);
  image[24] ^= 1;
  assert.equal((await submit('damaged.nup', image)).code, 14);
  raw[0] = 0;
  assert.equal((await submit('missing.nup', fixture(raw, metadata))).code, 14);
  console.log('NUP library: PASS NX2 launch, v6 migration, cached restart, changed bytes, links, TOC and program rejection');
}
