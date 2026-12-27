// SPDX-License-Identifier: GPL-3.0-or-later

import assert from 'node:assert/strict';
import { closeSync, existsSync, mkdtempSync, openSync, readFileSync, readdirSync, realpathSync,
  rmSync, statSync, symlinkSync, truncateSync, unlinkSync, writeFileSync } from 'node:fs';
import { basename, dirname, join, resolve } from 'node:path';
import { crc32, deflateSync } from 'node:zlib';

function png() {
  function chunk(name, body) {
    const data = Buffer.alloc(body.length + 12);
    data.writeUInt32BE(body.length);
    data.write(name, 4);
    body.copy(data, 8);
    data.writeUInt32BE(crc32(data.subarray(4, -4)), data.length - 4);
    return data;
  }
  const header = Buffer.alloc(13);
  header.writeUInt32BE(1);
  header.writeUInt32BE(1, 4);
  header.set([8, 6], 8);
  return Buffer.concat([Buffer.from('89504e470d0a1a0a', 'hex'), chunk('IHDR', header),
    chunk('IDAT', deflateSync(Buffer.from([0, 0x80, 0x70, 0x10, 0xff]))), chunk('IEND', Buffer.alloc(0))]);
}

function romfs() {
  const rom = Buffer.alloc(0x204);
  [0x50, 0x50, 12, 0x5c, 24, 0x74, 12, 0x80, 36, 0x200].forEach((value, i) => {
    rom.writeBigUInt64LE(BigInt(value), 8 * i);
  });
  rom.fill(0xff, 0x50, 0x5c);
  rom.writeUInt32LE(0, 0x50);
  rom.fill(0xff, 0x60, 0x68);
  rom.writeUInt32LE(0xffffffff, 0x6c);
  rom.fill(0xff, 0x74, 0x80);
  rom.writeUInt32LE(0, 0x74);
  rom.writeUInt32LE(0xffffffff, 0x84);
  rom.writeBigUInt64LE(4n, 0x90);
  rom.writeUInt32LE(0xffffffff, 0x98);
  rom.writeUInt32LE(1, 0x9c);
  rom.write('x', 0xa0);
  rom.write('test', 0x200);
  return rom;
}

function assets(program, ...parts) {
  const extra = Buffer.alloc(0x38);
  extra.write('ASET');
  let end = extra.length;
  parts.forEach((bytes, i) => {
    extra.writeBigUInt64LE(BigInt(end), 8 + 16 * i);
    extra.writeBigUInt64LE(BigInt(bytes.length), 16 + 16 * i);
    end += bytes.length;
  });
  return Buffer.concat([program, extra, ...parts]);
}

function compressedNso(program) {
  const header = Buffer.from(program.subarray(0, 0x100));
  const size = header.readUInt32LE(0x18);
  assert.ok(size >= 15);
  const literal = Buffer.alloc(2 + Math.floor((size - 15) / 255), 0xff);
  literal[0] = 0xf0;
  literal[literal.length - 1] = (size - 15) % 255;
  header.writeUInt32LE(1, 0xc);
  for (const pos of [0x20, 0x30, 0x60]) {
    header.writeUInt32LE(header.readUInt32LE(pos) + literal.length, pos);
  }
  return Buffer.concat([header, literal, program.subarray(0x100)]);
}

export async function checkLibrary(host, files, nro, main, npdm) {
  const root = join(files, 'eglantine-library');
  const scratch = mkdtempSync(resolve('library fixtures '));
  const path = name => join(scratch, name);
  const fixture = (name, data) => {
    writeFileSync(path(name), data, {flag: 'wx'});
    return path(name);
  };
  const request = async (action, id = '', pairs = [], dir = files) => {
    const handles = [];
    let response;
    try {
      for (const [, file] of pairs) handles.push(openSync(file, 'r'));
      response = host.library(dir, action, id, pairs.map(([name]) => name), handles);
    } finally {
      for (const handle of handles) closeSync(handle);
    }
    const result = JSON.parse(await response);
    assert.ok(Number.isInteger(result.code) && result.code >= 0);
    assert.equal(typeof result.message, 'string');
    assert.equal(typeof result.id, 'string');
    assert.ok(Array.isArray(result.games));
    for (const game of result.games) {
      assert.match(game.id, /^[0-9a-f]{32}$/);
      assert.ok(['NRO', 'ExeFS'].includes(game.format));
      assert.equal(typeof game.nx2, 'boolean');
      assert.ok(Number.isSafeInteger(game.size) && game.size > 0);
      assert.ok(game.title && typeof game.title === 'string');
      assert.equal(typeof game.icon, 'string');
      if (game.icon) assert.equal(dirname(realpathSync(game.icon)), join(root, game.id));
    }
    return result;
  };
  const added = new Set();
  const add = async (pairs, expected = 0) => {
    const result = await request('add', '', pairs);
    if (result.code === 0) added.add(result.id);
    assert.equal(result.code, expected, JSON.stringify(result));
    assert.ok(!readdirSync(root).some(name => name.startsWith('.pending-')));
    return result;
  };
  const remove = async id => {
    const result = await request('remove', id);
    assert.equal(result.code, 0);
    assert.ok(!existsSync(join(root, id)) && !result.games.some(g => g.id === id));
    added.delete(id);
  };
  const initial = await request('list');
  assert.equal(initial.code, 0);
  assert.deepEqual(initial.games, []);
  const raw = readFileSync(nro);
  const base = [['main', main], ['main.npdm', npdm]];
  try {
    const single = await add([['Local Clock.NRO', nro]]);
    assert.deepEqual(single.games, [{id: single.id, title: 'Local Clock', format: 'NRO',
      nx2: false, size: raw.length, icon: ''}]);
    const first = single.id;
    assert.deepEqual(readFileSync(join(root, first, 'input/nro/program.nro')), raw);
    const duplicate = await add([['Renamed.nro', nro]], 17);
    assert.equal(duplicate.id, first);
    assert.deepEqual(duplicate.games, single.games);
    const exefs = await add(base);
    const tick = exefs.games.find(g => g.id === exefs.id);
    assert.deepEqual(tick, {id: exefs.id, title: 'Tick', format: 'ExeFS', nx2: true,
      size: statSync(main).size + statSync(npdm).size, icon: ''});
    assert.equal((await add(base.toReversed(), 17)).id, exefs.id);
    const nacp = Buffer.alloc(0x4000);
    nacp.write('English title');
    nacp.write('时钟', 14 * 0x300);
    const image = png();
    const rom = romfs();
    const assetNro = fixture('ase.nro', assets(raw, image, nacp, rom));
    const extended = await add([['ase.nro', assetNro]]);
    const rich = extended.games.find(game => game.id === extended.id);
    assert.equal(rich.title, '时钟');
    assert.equal(rich.size, statSync(assetNro).size);
    assert.deepEqual(readFileSync(rich.icon), image);
    const compressed = compressedNso(readFileSync(main));
    const multi = [['main', fixture('lz4', compressed)], ['sdk', main], ['rtld', main],
      ['subsdk0', main], ['subsdk9', main], ['main.npdm', npdm], ['control.nacp', fixture('nacp', nacp)],
      ['icon.png', fixture('icon', image)], ['example.romfs', fixture('rom', rom)]];
    const multiple = await add(multi);
    const packageInfo = multiple.games.find(game => game.id === multiple.id);
    assert.equal(packageInfo.nx2, true);
    assert.equal(packageInfo.title, '时钟');
    assert.equal(packageInfo.size, multi.reduce((n, [, file]) => n + statSync(file).size, 0));
    assert.deepEqual(readFileSync(packageInfo.icon), image);
    assert.deepEqual(readFileSync(join(root, multiple.id, 'input/exefs/game.romfs')), rom);
    assert.deepEqual(multiple.games.map(g => g.title), ['Local Clock', 'Tick', '时钟', '时钟']);
    assert.ok(multiple.games[2].id < multiple.games[3].id);
    assert.equal((await add(multi.toReversed(), 17)).id, multiple.id);
    assert.deepEqual((await request('list')).games, multiple.games);

    const badRom = Buffer.from(rom);
    badRom.writeUInt32LE(0, 0x84);
    const badNso = Buffer.from(compressed);
    badNso.fill(0, 0x100, 0x110);
    const badIcon = Buffer.from(image);
    badIcon[18] ^= 0x80;
    const badAsset = assets(raw, image, nacp, rom);
    badAsset.writeBigUInt64LE(0xffffffffffffffffn, raw.length + 0x28);
    const oversized = fixture('oversized', raw);
    truncateSync(oversized, 8192 * 1024 * 1024 + 1);
    const rejected = [
      [['bad.nro', main]], [['bad.nsp', nro]], [['bad.nro', oversized]],
      [['bad.nro', fixture('invalid-asset', badAsset)]], [['main', main]], [['main.npdm', npdm]],
      [['main', fixture('bad-lz4', badNso)], ['main.npdm', npdm]],
      [...base, ['subsdk10', main]], [...base, ['MAIN', main]], [...base, ['sdk', nro]],
      [...base, ['bad.romfs', fixture('cycle', badRom)]], [...base, ['icon.png', fixture('bad-image', badIcon)]],
      [...base, ['control.nacp', npdm]], [...base, ['game.romfs', path('rom')], ['other.romfs', path('rom')]]
    ];
    for (const pairs of rejected) await add(pairs, 14);
    const symlink = path('files-link');
    symlinkSync(files, symlink, 'dir');
    assert.notEqual((await request('list', '', [], symlink)).code, 0);
    const fakeId = '0'.repeat(32);
    const fake = join(root, fakeId);
    symlinkSync(join(root, first), fake, 'dir');
    try {
      assert.deepEqual((await request('list')).games, multiple.games);
      assert.equal((await request('remove', fakeId)).code, 14);
      assert.deepEqual(readFileSync(join(root, first, 'input/nro/program.nro')), raw);
    } finally {
      assert.equal(dirname(fake), root);
      assert.equal(realpathSync(fake), join(root, first));
      unlinkSync(fake);
    }
    await remove(first);
    assert.equal((await request('remove', first)).code, 14);
    assert.equal((await add([['Another.nro', nro]])).id, first);
    assert.deepEqual(readFileSync(nro), raw);
    console.log(`Game library: PASS NRO, ASET, ExeFS, LZ4, RomFS, icons, duplicates, ${rejected.length} rejects and links`);
  } finally {
    for (const id of added) await remove(id);
    assert.equal(dirname(scratch), realpathSync('.'));
    assert.ok(basename(scratch).startsWith('library fixtures '));
    rmSync(scratch, {recursive: true});
  }
  assert.deepEqual(await request('list'), initial);
}
