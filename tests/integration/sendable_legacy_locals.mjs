// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {sourceBody} from './source_header.mjs';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, probe] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'abcd-sendable-legacy-locals-'));
const sendableLocalApi = 18;
const moduleDomain = {ordinary: 0, sendable: 1};
const localSpace = 0;
const input = `
export class Value {
  value: number;
  constructor(value) {
    "use sendable";
    if (value < 0) throw value;
    this.value = value;
  }
}
export class Reader {
  value: number;
  constructor(value) {
    "use sendable";
    this.value = new Value(value).value;
  }
  build(value) { return new Value(value); }
  protectedBuild(value) {
    try { return new Value(value); } catch (error) { return error; }
  }
}
`;

function run(tool, args) {
  return execFileSync(tool, args, {encoding: 'utf8', timeout: 60_000});
}

function compile(path, output, api, opt) {
  return run(compiler, ['--module', '--merge-abc', '--extension=ts', '--record-name=test',
    '--dump-assembly', `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${output}`, path]);
}

function readProof(abc) {
  const [record] = JSON.parse(run(probe, [abc]));
  const reader = record.classes.find(c => c.members.some(m => m.name === 'protectedBuild'));
  const members = Object.fromEntries(reader.members.map((m, index) => [m.name, reader.member_bodies[index]]));
  function reads(body) {
    return body.reads.map(({domain, space, slot}) => ({domain, space,
      target: record.exports[slot].local}));
  }
  return {
    shared: record.shared,
    fields: reader.fields,
    reads: [reads(reader.constructor_body), reads(members.build), reads(members.protectedBuild)],
  };
}

// The compiler uses the newer local opcode at this API. Pad before the
// replacement so the existing load-to-guard interval stays unchanged. The
// independent probe verifies the rewritten slots.
function useOrdinaryLocalLoads(inputFile, outputFile, loadCount) {
  const image = readFileSync(inputFile);
  const sendableLocal = Buffer.from([0xfb, 0x1a]);
  const ordinaryLocal = 0x7d;
  const nop = 0xd5;
  let changed = 0;
  for (let at = image.indexOf(sendableLocal); at !== -1; at = image.indexOf(sendableLocal, at + 3)) {
    const slot = image[at + sendableLocal.length];
    image.set([nop, ordinaryLocal, slot], at);
    ++changed;
  }
  assert.equal(changed, loadCount);
  const checksumOffset = 8, checksumStart = 12, adlerModulus = 65521;
  let a = 1, b = 0;
  for (const byte of image.subarray(checksumStart)) {
    a = (a + byte) % adlerModulus;
    b = (b + a) % adlerModulus;
  }
  image.writeUInt32LE(b * 65536 + a, checksumOffset);
  writeFileSync(outputFile, image);
}

function load(source) {
  const js = source.replace(/^\s*value: number;$/gm, '');
  return import(`data:text/javascript,${encodeURIComponent(js)}`);
}

function observe({Reader, Value}, inputValue) {
  function attempt(action) {
    try {
      const result = action();
      return result instanceof Value ? ['Value', result.value] : ['result', result];
    } catch (error) {
      return ['throw', error];
    }
  }
  const reader = new Reader(0);
  return [attempt(() => new Reader(inputValue).value), attempt(() => reader.build(inputValue)),
    attempt(() => reader.protectedBuild(inputValue))];
}

try {
  // A non-exported class lives in the Sendable environment. Exercise the
  // same guarded read both before its initialization and after it commits.
  const guarded = join(dir, 'guarded.ts');
  writeFileSync(guarded, `
export class Lookup {
  constructor() { "use sendable"; }
  read() {
    try { return Item.name; } catch (error) { return error.name; }
  }
}
export const early = new Lookup().read();
class Item { constructor() { "use sendable"; } }
`);
  for (const api of [17, 24]) for (const opt of [0, 1, 2]) {
    const tag = `guarded-${api}-O${opt}`;
    const abc = join(dir, `${tag}.abc`);
    const assembly = compile(guarded, abc, api, opt);
    assert.match(assembly, /\bldsendablevar\b/);
    assert.match(assembly, /\bthrow\.undefinedifholewithname\b/);
    const out = join(dir, tag);
    run(structure, [abc, out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(r => r.source_language === 'arkts');
    assert.equal(record?.source_complete, true, tag);
    const {Lookup, early} = await load(readFileSync(join(out, record.source), 'utf8'));
    assert.equal(early, 'ReferenceError', tag);
    assert.equal(new Lookup().read(), 'Item', tag);
  }
  // The entry and a nested method both read the same class slots. Reading
  // before declaration must retain TDZ even though every slot has a writer.
  for (const form of ['direct', 'repeated', 'early']) {
    const file = join(dir, `entry-${form}.ts`);
    const text = `
      ${form === 'early' ? 'export const before = First;' : ''}
      class First { constructor() { "use sendable"; } }
      class Second { constructor() { "use sendable"; } }
      export class Catalog {
        constructor() { "use sendable"; }
        read() { return [First, Second]; }
      }
      export const registered = ${form === 'direct' ? 'First' : '[Second, First, Second]'};
    `;
    writeFileSync(file, text);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const tag = `entry-${form}-${api}-O${opt}`;
      const abc = join(dir, `${tag}.abc`);
      const assembly = compile(file, abc, api, opt);
      assert.match(assembly, /\bldsendablevar\b/);
      const out = join(dir, tag);
      run(structure, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(r => r.source_language === 'arkts');
      assert.equal(record?.source_complete, true, tag);
      const emitted = readFileSync(join(out, record.source), 'utf8');
      const published = join(dir, `${tag}.ts`);
      writeFileSync(published, emitted);
      assert.match(compile(published, `${published}.abc`, api, opt), /\bldsendablevar\b/);
      for (const code of [text, emitted]) {
        if (form === 'early') {
          await assert.rejects(load(code), ReferenceError, tag);
          continue;
        }
        const {Catalog, registered} = await load(code);
        const [first, second] = new Catalog().read();
        assert.deepEqual([first.name, second.name], ['First', 'Second']);
        if (form === 'direct') assert.equal(registered, first);
        else assert.deepEqual(registered, [second, first, second]);
      }
    }
  }
  const original = join(dir, 'original.ts');
  writeFileSync(original, input);
  const expected = await load(input);
  for (const api of [12, 17, 18, 24]) for (const opt of [0, 1, 2]) {
    const tag = `api${api}-O${opt}`;
    const abc = join(dir, `${tag}.abc`);
    const originalAssembly = compile(original, abc, api, opt);
    const out = join(dir, tag);
    run(structure, [abc, out, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(r => r.source_language === 'arkts');
    assert.equal(record?.source_complete, true, `${tag}: ${JSON.stringify(records)}`);
    const source = readFileSync(join(out, record.source), 'utf8');
    const recovered = await load(source);
    for (const value of [-2, 0, 3]) {
      assert.deepEqual(observe(recovered, value), observe(expected, value), `${tag}/${value}`);
    }
    const published = join(dir, `${tag}.ets`);
    const again = join(dir, `${tag}-roundtrip.abc`);
    writeFileSync(published, source);
    const publishedAssembly = compile(published, again, api, opt);
    const proof = readProof(abc);
    const domain = api < sendableLocalApi ? moduleDomain.ordinary : moduleDomain.sendable;
    assert.deepEqual(proof.reads, Array.from({length: 3}, () => [
      {domain, space: localSpace, target: 'Value'},
    ]), tag);
    assert.deepEqual(readProof(again), proof, tag);
    // An optimized load can have a register copy before the guard. Count the
    // named guards independently of physical adjacency in the disassembly.
    for (const assembly of [originalAssembly, publishedAssembly]) {
      assert.equal([...assembly.matchAll(/\bthrow\.undefinedifholewithname Value\s*$/gm)].length, 3, tag);
    }
  }
  for (const shared of [true, false]) for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
    const fixture = shared ? '"use shared";\n' + input : input;
    const tag = `mixed-${shared ? 'shared' : 'isolated'}-${api}-O${opt}`;
    const source = join(dir, `${tag}.ts`);
    const original = join(dir, `${tag}-native.abc`);
    const mixed = join(dir, `${tag}.abc`);
    writeFileSync(source, fixture);
    const assembly = compile(source, original, api, opt);
    const native = readProof(original);
    assert.equal(native.shared, shared, tag);
    const nativeReads = Array.from({length: 3}, () => [
      {domain: moduleDomain.sendable, space: localSpace, target: 'Value'},
    ]);
    assert.deepEqual(native.reads, nativeReads, tag);
    useOrdinaryLocalLoads(original, mixed, nativeReads.length);
    const rewritten = Array.from({length: 3}, () => [
      {domain: moduleDomain.ordinary, space: localSpace, target: 'Value'},
    ]);
    assert.deepEqual(readProof(mixed), {...native, reads: rewritten}, tag);

    const out = join(dir, tag);
    run(structure, [mixed, out, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const [record] = records.filter(r => r.source_status !== 2);
    assert.equal(record.source_complete, shared, `${tag}: ${JSON.stringify(record)}`);
    assert.equal(Boolean(record.source_approximate), !shared, tag);
    assert.equal(record.source_failure, undefined, tag);
    const published = join(out, shared ? record.source : record.approximate_source);
    const text = readFileSync(published, 'utf8');
    assert.equal(/^"use shared";/.test(sourceBody(text)), shared, tag);
    // Only an already evaluated module is modeled by this Node execution.
    // The SDK round trip below independently checks the loaded slot and guard.
    assert.equal([...text.matchAll(/APPROXIMATE/g)].length, shared ? 0 : nativeReads.length, tag);
    const recovered = await load(text);
    for (const value of [-2, 0, 3]) {
      assert.deepEqual(observe(recovered, value), observe(expected, value), `${tag}/${value}`);
    }
    const roundtrip = join(dir, `${tag}-roundtrip.abc`);
    const recompiled = compile(published, roundtrip, api, opt);
    assert.deepEqual(readProof(roundtrip), native, tag);
    for (const listing of [assembly, recompiled])
      assert.equal([...listing.matchAll(/\bthrow\.undefinedifholewithname Value\s*$/gm)].length, 3, tag);
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
