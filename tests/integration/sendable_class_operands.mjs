// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [structure, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'sendable-class-operands-'));
const cases = {
  direct: 'return Owner;',
  elements: 'return [before(), Owner, after()];',
  copied: 'const saved = Owner; return [before(), saved, after()];',
  repeated: 'return [Owner, before(), Owner, after()];',
  protected: 'try { return [before(), Owner, after()]; } catch (error) { return error; }',
  spread: 'return [before(), ...Owner.collect(), after()];',
  property: 'return [before(), Owner.observed, after()];',
  reference: 'return [before(), Owner.read(after()), after()];',
  object: 'return { before: before(), owner: Owner, after: after() };',
  nested: 'return [before(), { owner: Owner }, after()];',
  other: 'const saved = Owner; return [saved, before(), Other, after()];',
  renewed: `const readers = [];
    for (let i = 0; i < 2; ++i) readers.push(() => [Owner, i]);
    return [before(), Owner, readers[0](), readers[1](), after()];`,
  renewedCopy: `const readers = [];
    for (let i = 0; i < 2; ++i) {
      const read = () => [i, Owner];
      readers.push(read);
    }
    return [readers[1](), before(), readers[0](), after()];`,
  closure: 'return async () => [before(), Owner, await after()];',
};

function fixture(body) {
  return `
export class Other { constructor() { "use sendable"; } }
export class Owner {
  constructor() { "use sendable"; }
  static collect() { return [1, 2]; }
  static read(value) { return [this, value]; }
  static get observed() { return Owner; }
  static test(before, after) { ${body} }
}`;
}

const run = (exe, args) => execFileSync(exe, args, { encoding: 'utf8', timeout: 30000 });
let moduleId = 0;
const load = source => import(`data:text/javascript,${encodeURIComponent(source)}#${moduleId++}`);

async function observe({ Owner, Other }, form, fault, size) {
  const marker = new Error('original exception');
  const trace = [];
  const event = name => {
    trace.push(name);
    if (name === fault) throw marker;
  };
  const receiver = value => value === Owner ? 'Owner' : value === Other ? 'Other' : 'unexpected';
  const observed = Object.getOwnPropertyDescriptor(Owner, 'observed');
  const read = Object.getOwnPropertyDescriptor(Owner, 'read');
  const collect = Object.getOwnPropertyDescriptor(Owner, 'collect');
  Object.defineProperty(Owner, 'observed', {
    ...observed, get() { event(`property:${receiver(this)}`); return this; },
  });
  Object.defineProperty(Owner, 'read', {
    configurable: true,
    get() {
      event(`lookup:${receiver(this)}`);
      return function (value) { event(`call:${receiver(this)}`); return [this, value]; };
    },
  });
  Object.defineProperty(Owner, 'collect', {
    configurable: true,
    get() {
      event(`collect:${receiver(this)}`);
      return function () {
        event(`spread:${receiver(this)}`);
        return {
          [Symbol.iterator]() {
            event('iterator');
            let i = 0;
            return { next() { event(`next:${i}`); return { done: i >= size, value: i++ }; } };
          },
        };
      };
    },
  });
  const normalize = value => {
    if (value === marker) return ['caught', 'marker'];
    if (value === Owner || value === Other) return ['class', receiver(value)];
    if (Array.isArray(value)) return value.map(normalize);
    if (value && typeof value === 'object') {
      return Reflect.ownKeys(value).map(key => [key, normalize(value[key])]);
    }
    return value;
  };
  try {
    let result = Owner.test.call(Other,
      () => { event('before'); return 7; }, () => { event('after'); return 9; });
    if (form === 'closure') result = await result();
    return { trace, result: normalize(result) };
  } catch (error) {
    assert.equal(error, marker);
    return { trace, thrown: true };
  } finally {
    Object.defineProperty(Owner, 'observed', observed);
    Object.defineProperty(Owner, 'read', read);
    Object.defineProperty(Owner, 'collect', collect);
  }
}

// Move only the VM head allocation across the call. The api18 fixture has
// straight-line entry code with no branch offsets or handler ranges to rebase.
async function delayedHead(opt, reader) {
  const out = join(root, `late-${opt}-${reader}`);
  const early = reader === 'hoisted';
  const observed = reader !== 'none';
  const input = 'touch(); ' + (observed ? '' : 'export ') +
    'class Box { constructor() { "use sendable"; } static get(){ return Box; } }' +
    (early ? 'export function read(){ "use sendable"; return Box; }' :
      observed ? 'export class Peer { constructor(){ "use sendable"; } static get(){ return Box; } }' : '');
  writeFileSync(out + '.ts', input);
  const assembly = run(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
    '--opt-level=' + opt, '--dump-assembly', '--output=' + out + '.abc', out + '.ts']);
  assert.match(assembly, /callruntime.newsendableenv/);
  assert.equal(assembly.includes('callruntime.ldsendablevar'), observed);
  const baseline = out + '-baseline';
  run(structure, [out + '.abc', baseline, '--workers', '8', '--debug-artifacts']);
  const original = JSON.parse(readFileSync(join(baseline, 'manifest.json'))).records.find(r => r.source_status !== 2);
  assert.equal(original.source_complete, true, JSON.stringify(original));
  const image = readFileSync(out + '.abc');
  // Pinned ISA: callruntime.newsendableenv imm8, callarg0 imm8, ldhole, sta.
  const head = Buffer.from([0xfb, 0x0b, observed ? 2 : 1]);
  const start = image.indexOf(head);
  const call = image.indexOf(Buffer.from([0x29, early ? 2 : 1, 0x70, 0x61]), start);
  assert.ok(start >= 0 && call > start && image.lastIndexOf(head) === start);
  const end = call + 2;
  image.copyWithin(start, start + head.length, end);
  image.set(head, end - head.length);
  let a = 1, b = 0;
  for (const byte of image.subarray(12)) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  image.writeUInt32LE(b * 65536 + a, 8);
  writeFileSync(out + '-late.abc', image);
  run(structure, [out + '-late.abc', out, '--workers', '8', '--debug-artifacts']);
  const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
  if (early) {
    assert.equal(row.source_status, 3, JSON.stringify(row));
    return;
  }
  assert.equal(row.source_complete, true, JSON.stringify(row));
  const source = readFileSync(join(out, row.source), 'utf8');
  const marker = new Error('before allocation');
  let calls = 0;
  try {
    globalThis.touch = () => { ++calls; throw marker; };
    await assert.rejects(load(source), error => error === marker);
    globalThis.touch = () => { ++calls; };
    const module = await load(source);
    const Box = observed ? module.Peer.get() : module.Box;
    assert.equal(Box.get(), Box);
    assert.equal(calls, 2);
  } finally {
    delete globalThis.touch;
  }
}

async function checkLexicalClassReads() {
  const examples = {
    argument: 'class Box { constructor() {"use sendable";} read(){return n;} } return new Box().read();',
    sibling: 'class Leaf { constructor() {"use sendable";} read(){return 9;} } ' +
      'class Box { constructor() {"use sendable"; this.item = new Leaf();} } return new Box().item.read();',
    write: 'class Box { constructor() {"use sendable";} update(){n = 1;} } return new Box();',
  };
  for (const [label, body] of Object.entries(examples)) for (const opt of [0, 1, 2]) {
    const out = join(root, label + '-scope-' + opt);
    const source = 'export function make(n) {' + body + '}';
    writeFileSync(out + '.js', source);
    const options = ['--module', '--merge-abc', '--extension=js', '--target-api-version=18', '--opt-level=' + opt];
    run(compiler, [...options, '--output=' + out + '.abc', out + '.js']);
    run(structure, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
    const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
    if (label === 'write') {
      assert.equal(row.source_status, 3);
      assert.ok(row.source_failure.causes.some(c => c.domain.endsWith('SendableError') && c.value === 9));
      continue;
    }
    assert.equal(row.source_status, 5, JSON.stringify(row.source_failure));
    const emitted = readFileSync(join(out, row.approximate_source), 'utf8');
    assert.match(emitted, /APPROXIMATE: lexical capture/);
    assert.match(emitted, /"use sendable"/);
    // Exercise ordinary lexical behavior only. Shared runtime transport is not implied.
    const js = emitted.replace(/^\s*item:\s*ESObject;\s*$/gm, '');
    const before = await load(source);
    const after = await load(js);
    for (const arg of [0, undefined, 5, 'abc']) assert.equal(after.make(arg), before.make(arg));
  }
}

try {
  await checkLexicalClassReads();
  for (const opt of [0, 1, 2]) for (const reader of ['none', 'class', 'hoisted']) await delayedHead(opt, reader);
  let comparisons = 0;
  // The function is hoisted. Its clone retains the environment before the
  // class store and must check that slot at each actual invocation.
  for (const [form, body] of [
    ['direct', 'return Box;'],
    ['guarded', 'try { return accept(Box); } catch (error) { return error; }'],
    ['copied', 'try { const saved = Box; return accept(saved); } catch (error) { return error; }'],
  ]) {
    const early = form === 'direct' ? '' : 'export const early = read();';
    const input = `${early} class Box { constructor() { "use sendable"; } }
      export function read(accept) { "use sendable"; ${body} }`;
    const src = join(root, form + '-clone.js');
    writeFileSync(src, input);
    for (const opt of [0, 1, 2]) {
      const out = join(root, form + '-clone-' + opt);
      const options = ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + opt];
      run(compiler, [...options, '--output=' + out + '.abc', src]);
      run(structure, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.ok(row.source_complete, JSON.stringify(row.source_failure));
      const path = join(out, row.source);
      run(compiler, [...options, '--output=' + out + '-roundtrip.abc', path]);
      for (const text of [input, readFileSync(path, 'utf8')]) {
        const {read, early} = await load(text);
        if (form !== 'direct') assert.ok(early instanceof ReferenceError);
        const box = read(value => value);
        assert.equal(typeof box, 'function');
        assert.equal(read(value => value), box);
        if (form !== 'direct') {
          const marker = {};
          assert.equal(read(() => { throw marker; }), marker);
        }
      }
    }
  }
  // A forward reference compiled as an ordinary lexical capture has no
  // clone slot proof, even though the class itself is Sendable.
  for (const opt of [0, 1, 2]) {
    const out = join(root, 'lexical-' + opt);
    writeFileSync(out + '.js', `export function read() { "use sendable"; return Box; }
      class Box { constructor() { "use sendable"; } }`);
    const assembly = run(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      '--opt-level=' + opt, '--dump-assembly', '--output=' + out + '.abc', out + '.js']);
    assert.match(assembly, /\bldlexvar\b/);
    run(structure, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
    const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
    assert.ok(row.source_failure?.capture, JSON.stringify(row));
  }
  for (const [form, body] of Object.entries(cases)) {
    const input = fixture(body);
    const original = await load(input);
    const src = join(root, `${form}.ts`);
    writeFileSync(src, input);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${form}-${api}-${opt}`;
      const abc = join(root, `${label}.abc`);
      const out = join(root, label);
      const compilerOptions = ['--module', '--merge-abc', '--extension=ts',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--record-name=${label}`];
      run(compiler, [...compilerOptions, `--output=${abc}`, src]);
      run(structure, [abc, out, '--value-source', '--workers', '8', '--debug-artifacts']);
      const row = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'))
        .records.find(record => record.source_status !== 2);
      assert.equal(row.source_complete, true, `${label}: ${JSON.stringify(row)}`);
      assert.equal(row.source_language, 'arkts');
      const recoveredPath = join(out, row.source);
      const recoveredText = readFileSync(recoveredPath, 'utf8');
      const recovered = await load(recoveredText);
      run(compiler, [...compilerOptions, `--output=${join(root, `${label}-roundtrip.abc`)}`, recoveredPath]);
      for (const size of form === 'spread' ? [0, 2] : [0]) {
        for (const fault of ['', 'before', 'after', 'property:Owner', 'lookup:Owner',
          'call:Owner', 'collect:Owner', 'spread:Owner', 'iterator', 'next:0', 'next:1']) {
          assert.deepEqual(await observe(recovered, form, fault, size),
            await observe(original, form, fault, size), `${label} ${fault} ${size}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} Sendable class operand behavior comparisons`);
} finally {
  rmSync(root, { recursive: true, force: true });
}
