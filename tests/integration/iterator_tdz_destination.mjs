// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-iterator-tdz-'));
const load = source =>
  import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);
const nativeError = ReferenceError;
const definiteRead = 'return waiting; let waiting;';
const read = `export function check(visit) {
  try { ${definiteRead} } catch (error) { return visit(error); }
}`;
const loop = (use, async = false) => `export ${async ? 'async ' : ''}function loop(items, hooks) {
  for (const item of items) {
    try {
      if (hooks.stop(item)) break;
      ${async ? 'await ' : ''}hooks.use(${use});
    } catch (error) { hooks.caught(error); }
  }
  return hooks.done();
}`;
const cases = [
  {name: 'tdzOnly', source: read, arkts: false},
  {name: 'iteratorOnly', source: loop('item'), arkts: true},
  {name: 'sibling', source: loop('item', true) + read, arkts: true},
  {name: 'nested', source: loop(`() => { ${definiteRead} }`), arkts: true},
];

async function observe(module, stop, fault) {
  const events = [];
  const marker = new Error('injected');
  const event = (label, value) => {
    events.push([label, value]);
    if (fault === label) throw marker;
  };
  const caught = error => {
    if (error === marker) event('catch injected');
    else {
      assert.ok(error instanceof nativeError && error.message.includes("'waiting'"), String(error));
      event('catch native TDZ');
    }
  };
  if (module.check) module.check(caught);
  if (module.loop) {
    const items = {
      *[Symbol.iterator]() {
        try {
          event('next', 1);
          yield 1;
          event('next', 2);
          yield 2;
        } finally { event('close'); }
      },
    };
    await module.loop(items, {
      stop(item) { event('stop', item); return stop === item; },
      use(item) {
        event('use', typeof item === 'function' ? 'closure' : item);
        if (typeof item === 'function') item();
      },
      caught,
      done() { event('done'); },
    });
  }
  return events;
}

function compile(input, output, extension, opt, extra = []) {
  return execFileSync(compiler, ['--module', '--merge-abc', `--extension=${extension}`, '--target-api-version=24',
    `--opt-level=${opt}`, `--output=${output}`, ...extra, input], {encoding: 'utf8'});
}

const computed = field => `export function make(box, visit, flag) { return { ${field} }; }`;
const computedCases = [
  {name: 'keyOnly', source: computed('[box.key]: box.value'), arkts: true, tdz: false},
  {name: 'keySibling', source: computed('[box.key]: box.value') + read, arkts: true, tdz: true},
  {name: 'keyNested', source: computed(`[box.key]: box.choose(() => {
    try { ${definiteRead} } catch (error) { return visit(error); }
  })`), arkts: true, tdz: true},
  {name: 'keySelected', source: computed('[box.key]: flag ? box.value : box.other') + read, arkts: true, tdz: true},
  {name: 'knownKey', source: computed('["known"]: box.value') + read, arkts: false, tdz: true},
  {name: 'methodKey', source: computed('[box.key]() { return 3; }') + read, arkts: false, tdz: true},
];

const constructCases = [
  {name: 'constructOnly', source: 'export function make(box, items) { return new box.ctor(...items); }',
    arkts: true, tdz: false},
  {name: 'constructSibling', source: `export function make(box, items) {
    return new box.ctor(1, ...items, 2);
  }\n${read}`, arkts: true, tdz: true},
  {name: 'constructCaptured', source: `export function make(box, items) {
    const run = source => new box.ctor(...source);
    return run(items);
  }\n${read}`, arkts: true, tdz: true},
  {name: 'constructClass', source: `class Factory {
    make(box, items) { return new box.ctor(...items); }
  }
  export function make(box, items) { return new Factory().make(box, items); }\n${read}`,
    arkts: true, tdz: true},
  {name: 'constructDirect', source: `export function make(box, items) {
    return new (function (...values) { this.values = values; })(...items);
  }\n${read}`, arkts: false, tdz: true},
  {name: 'constructRegisters', source: `export function make(box, items) {
    return new box.ctor(items);
  }\n${read}`, arkts: false, tdz: true},
];

function observeConstruct(module, fault) {
  const events = [], marker = new Error('constructor test');
  const note = label => { events.push(label); if (fault === label) throw marker; };
  function Constructor(...values) {
    assert.equal(new.target, Constructor);
    note('construct');
    this.values = values;
  }
  const box = { get ctor() { note('constructor read'); return Constructor; } };
  const items = {
    [Symbol.iterator]() {
      note('iterator');
      let finished = false;
      return {next() {
        note('next');
        if (finished) return {done: true};
        finished = true;
        return {done: false, get value() { note('value'); return 7; }};
      }};
    },
  };
  module.check?.(error => {
    assert.ok(error instanceof nativeError && error.message.includes("'waiting'"), String(error));
    note('named TDZ');
  });
  try {
    return {events, values: module.make(box, items).values.map(value => value === items ? 'input' : value)};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: true};
  }
}

function observeKey(module, keyKind, fault, flag) {
  const events = [], marker = new Error('computed property');
  const symbol = Symbol('target');
  const note = label => { events.push(label); if (fault === label) throw marker; };
  const box = {
    get key() {
      note('key');
      return keyKind === 'symbol' ? symbol : keyKind === 'object' ? {
        [Symbol.toPrimitive]() { note('conversion'); return '__proto__'; },
      } : 'plain';
    },
    get value() { note('value'); return 1; },
    get other() { note('other'); return 2; },
    choose(callback) { assert.equal(this, box); note('choose'); return callback(); },
  };
  const visit = error => {
    assert.ok(error instanceof nativeError && error.message.includes("'waiting'"), String(error));
    note('named TDZ');
    return 4;
  };
  if (module.check) module.check(visit);
  try {
    const result = module.make(box, visit, flag);
    assert.equal(Object.getPrototypeOf(result), Object.prototype);
    return {events, entries: Reflect.ownKeys(result).map(key => [key === symbol ? 'symbol' : key,
      typeof result[key] === 'function' ? result[key]() : result[key]])};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: true};
  }
}

try {
  let comparisons = 0;
  for (const {name, source, arkts} of cases) {
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const expected = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      compile(input, abc, 'js', opt);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_status, 0, `${name}-O${opt} ${JSON.stringify(record)}`);
      assert.equal(record.source.endsWith('.ets'), arkts);
      const emitted = join(output, record.source);
      if (arkts) compile(emitted, output + '-roundtrip.abc', 'ts', opt);
      const recovered = await load(readFileSync(emitted, 'utf8'));
      globalThis.ReferenceError = function () { throw new Error('unexpected ReferenceError constructor lookup'); };
      for (const stop of [0, 1, 2]) for (const fault of ['', 'stop', 'use']) {
        assert.deepEqual(await observe(recovered, stop, fault), await observe(expected, stop, fault),
          `${name}-O${opt} stop=${stop} fault=${fault}`);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} iterator and named TDZ comparisons`);
  let keyComparisons = 0;
  for (const {name, source, arkts, tdz} of computedCases) {
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const expected = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      compile(input, abc, 'js', opt);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_status, 0, `${name}-O${opt} ${JSON.stringify(record)}`);
      assert.equal(record.source.endsWith('.ets'), arkts);
      const emitted = join(output, record.source);
      if (arkts) {
        const assembly = compile(emitted, output + '-roundtrip.abc', 'ts', opt, ['--dump-assembly']);
        assert.match(assembly, /ldobjbyname[^\n]*, key$[\s\S]*?ldobjbyname[^\n]*, (?:value|choose)$[\s\S]*?callruntime\.definefieldbyvalue/m);
        if (tdz) assert.match(assembly, /throw\.undefinedifholewithname [^\n]*waiting/);
      }
      const actual = await load(readFileSync(emitted, 'utf8'));
      for (const key of ['string', 'object', 'symbol']) for (const flag of [true, false])
        for (const fault of ['', 'key', 'conversion', 'value', 'other', 'choose']) {
          assert.deepEqual(observeKey(actual, key, fault, flag), observeKey(expected, key, fault, flag),
            `${name}-O${opt} key=${key} fault=${fault} flag=${flag}`);
          ++keyComparisons;
        }
    }
  }
  console.log(`${keyComparisons} computed-property and named TDZ comparisons`);
  let constructComparisons = 0;
  for (const {name, source, arkts, tdz} of constructCases) {
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const expected = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      compile(input, abc, 'js', opt);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_status, 0, `${name}-O${opt} ${JSON.stringify(record)}`);
      assert.equal(record.source.endsWith('.ets'), arkts);
      const emitted = join(output, record.source);
      if (arkts) {
        const assembly = compile(emitted, output + '-roundtrip.abc', 'ts', opt, ['--dump-assembly']);
        assert.match(assembly, /^\s*newobjapply\b/m);
        if (tdz) assert.match(assembly, /throw\.undefinedifholewithname [^\n]*waiting/);
      }
      const actual = await load(readFileSync(emitted, 'utf8'));
      for (const fault of ['', 'constructor read', 'iterator', 'next', 'value', 'construct']) {
        assert.deepEqual(observeConstruct(actual, fault), observeConstruct(expected, fault), `${name}-O${opt} ${fault}`);
        ++constructComparisons;
      }
    }
  }
  console.log(`${constructComparisons} constructor spread and named TDZ comparisons`);
} finally {
  globalThis.ReferenceError = nativeError;
  rmSync(directory, {recursive: true, force: true});
}
