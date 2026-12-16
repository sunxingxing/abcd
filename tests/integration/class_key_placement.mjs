// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, output] = process.argv.slice(2);
mkdirSync(output, {recursive: true});
const root = mkdtempSync(join(output, 'class-key-placement-'));
const cases = [
  {name: 'instance'},
  {name: 'static-number', isStatic: true, numeric: true},
  {name: 'static', isStatic: true, ark: true},
  {name: 'derived-instance', derived: true, ark: true},
  {name: 'derived-static-number', derived: true, isStatic: true, numeric: true, ark: true},
  {name: 'derived-static', derived: true, isStatic: true, ark: true},
  {name: 'derived-method', derived: true, isStatic: true, method: true, ark: true},
  {name: 'derived-method-with-handler', derived: true, isStatic: true, method: true, ark: true, phased: true},
  {name: 'derived-multiple', derived: true, isStatic: true, second: true, ark: true},
];

const asModule = text => import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`);

function observe(make, isStatic, numeric, fault) {
  const events = [];
  const key = numeric ? 12 : Symbol('key');
  const sentinel = {};
  const sourceKey = () => {
    events.push('read');
    if (fault === 'read') throw sentinel;
    return {[Symbol.toPrimitive](hint) {
      events.push(hint);
      if (fault === 'convert') throw sentinel;
      return key;
    }};
  };
  if (fault) {
    assert.throws(() => make(sourceKey), error => error === sentinel);
    return events;
  }
  const restored = make(sourceKey);
  const owner = isStatic ? restored : restored.prototype;
  const descriptor = Object.getOwnPropertyDescriptor(owner, key);
  assert.equal(descriptor.get.call(owner), owner);
  return [...events, descriptor.get.name, descriptor.get.length, descriptor.enumerable, descriptor.configurable];
}

function compile(input, abc, optimization, module = true) {
  return execFileSync(compiler, [...(module ? ['--module', '--merge-abc'] : []), '--extension=js', '--target-api-version=24',
    `--opt-level=${optimization}`, '--dump-assembly', `--output=${abc}`, input], {encoding: 'utf8'});
}

function keyOperations(assembly) {
  return Array.from(assembly.matchAll(/^\s+(callruntime\.topropertykey|defineclasswithbuffer|definegettersetterbyvalue|stownbyvaluewithnameset)\b/gm),
    match => match[1]);
}

async function observeClassSelf(text, fault, accessor, pair, tag) {
  const events = [], sentinel = {};
  const first = Symbol('first'), second = Symbol('second');
  function note(event) {
    events.push(event);
    if (event === fault) throw sentinel;
  }
  function read(name, key) {
    note(name + ' read');
    return {[Symbol.toPrimitive](hint) {
      assert.equal(hint, 'string');
      note(name + ' conversion');
      return key;
    }};
  }
  globalThis.classKeyTest = {
    get first() { return read('first', first); },
    get second() { return read('second', second); },
    initialize() { note('initializer'); return 37; },
  };
  try {
    const url = `data:text/javascript;base64,${Buffer.from(text).toString('base64')}#${tag}`;
    const {C} = await import(url);
    assert.equal(fault, null);
    const instance = new C();
    assert.equal(accessor ? instance[first] : instance[first](), C);
    if (pair) assert.equal(instance[second], instance);
    assert.equal(C.value, 37);
    return {events, completed: true};
  } catch (error) {
    assert.equal(error, sentinel);
    return {events, completed: false};
  } finally {
    delete globalThis.classKeyTest;
  }
}

function observeClassNearHandler(make, fault, duplicate) {
  const events = [];
  const failure = {};
  const symbol = Symbol('last');
  const key = (name, result) => {
    events.push(`read ${name}`);
    if (fault === `read ${name}`) throw failure;
    return {[Symbol.toPrimitive](hint) {
      events.push(`convert ${name} ${hint}`);
      if (fault === `convert ${name}`) throw failure;
      return result;
    }};
  };
  const hooks = {
    first: () => key('first', duplicate ? 'middle' : 'first'),
    second: () => key('second', symbol),
    work() {
      events.push('work');
      if (fault === 'work' || fault === 'handler') throw failure;
    },
    handle(error) {
      assert.equal(error, failure);
      events.push('handler');
      if (fault === 'handler') throw error;
    },
  };
  try {
    const type = make(hooks);
    const instance = new type();
    const prototype = type.prototype;
    const names = Reflect.ownKeys(prototype).map(name => name === symbol ? 'symbol' : name);
    const first = Object.getOwnPropertyDescriptor(prototype, duplicate ? 'middle' : 'first');
    const last = Object.getOwnPropertyDescriptor(prototype, symbol);
    return {events, names, first: first.value.name,
      firstResult: duplicate ? first.value.call(instance) : first.value.call(instance) === instance,
      last: last.get.name, lastResult: last.get.call(instance) === instance,
      flags: [first.enumerable, first.configurable, first.writable, last.enumerable, last.configurable]};
  } catch (error) {
    assert.equal(error, failure);
    return {events, threw: true};
  }
}

async function checkClassNearHandler() {
  let comparisons = 0;
  const handler = 'try { hooks.work(); } catch (error) { hooks.handle(error); }';
  for (const before of [true, false]) {
    const kind = before ? 'handler-before-class' : 'handler-after-class';
    const text = `export function make(hooks) {
      ${before ? handler : ''}
      const type = class {
        [hooks.first()]() { return this; }
        middle() { return 41; }
        get [hooks.second()]() { return this; }
      };
      ${before ? '' : handler}
      return type;
    }`;
    const input = join(root, kind + '.js');
    writeFileSync(input, text);
    const expected = (await asModule(text)).make;
    for (const optimization of [0, 1, 2]) {
      const destination = join(root, `${kind}-O${optimization}`);
      const abc = destination + '.abc';
      const assembly = compile(input, abc, optimization);
      assert.match(assembly, /\bcatchall\b/);
      assert.deepEqual(keyOperations(assembly), [
        'callruntime.topropertykey', 'callruntime.topropertykey', 'defineclasswithbuffer',
        'stownbyvaluewithnameset', 'definegettersetterbyvalue']);
      execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const [record] = records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
      assert.ok(record.source.endsWith('.mjs'));
      const actual = (await asModule(readFileSync(join(destination, record.source)))).make;
      for (const fault of [null, 'work', 'handler', 'read first', 'convert first', 'read second', 'convert second']) {
        for (const duplicate of [false, true]) {
          assert.deepEqual(observeClassNearHandler(actual, fault, duplicate),
            observeClassNearHandler(expected, fault, duplicate), `${kind}/O${optimization}/${fault}/${duplicate}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Computed class keys with adjacent handlers: ${comparisons} behavior comparisons passed`);
}

try {
  await checkClassNearHandler();
  for (const {name: label, derived, isStatic, numeric, method, second, ark, phased} of cases) {
    const heritage = derived ? ' extends base()' : '';
    const constructor = derived ? 'constructor() { super(); }' : '';
    const key = numeric ? '+key()' : 'key()';
    const additional = second ? 'get [other()]() { return this; }' : '';
    const text = `export function make(${derived ? 'base, ' : ''}key${second ? ', other' : ''}) {
      ${phased ? 'try { globalThis.prepare(); } catch (error) { globalThis.handle(error); }' : ''}
      return class${heritage} {
        ${constructor} ${isStatic ? 'static ' : ''}${method ? '' : 'get '}[${key}]() { return this; } ${additional}
      };
    }`;
    const input = join(root, `${label}.js`);
    writeFileSync(input, text);
    for (const optimization of [0, 1, 2]) {
      const name = `${label}-O${optimization}`;
      const abc = join(root, `${name}.abc`);
      const destination = join(root, name);
      const original = compile(input, abc, optimization);
      execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, name);
      const [record] = records;
      assert.equal(record.source_status, 0, name);
      const restored = join(destination, record.source);
      if (ark) {
        assert.equal(record.source_language, 'arkts', name);
        assert.ok(restored.endsWith('.ets'), name);
        const installation = method ? 'stownbyvaluewithnameset' : 'definegettersetterbyvalue';
        const expected = second ? ['callruntime.topropertykey', 'callruntime.topropertykey',
          'defineclasswithbuffer', installation, 'definegettersetterbyvalue'] :
          ['callruntime.topropertykey', 'defineclasswithbuffer', installation];
        assert.deepEqual(keyOperations(original), expected, name);
        for (const emittedLevel of [0, 1, 2]) {
          const assembly = compile(restored, join(root, 'restored.abc'), emittedLevel);
          assert.deepEqual(keyOperations(assembly), expected, `${name} recompiled O${emittedLevel}`);
        }
        continue;
      }
      assert.ok(restored.endsWith('.mjs'), name);
      const actual = await asModule(readFileSync(restored));
      const expected = await asModule(text);
      for (const fault of [null, 'read', 'convert'])
        assert.deepEqual(observe(actual.make, isStatic, numeric, fault), observe(expected.make, isStatic, numeric, fault), name);
    }
  }
  for (const pair of [false, true]) {
    const kind = pair ? 'self-mixed-keys' : 'self-accessor-key';
    const text = `export const C = class Inner {
      ${pair ? '' : 'get '}[globalThis.classKeyTest.first]() { return Inner; }
      ${pair ? 'get [globalThis.classKeyTest.second]() { return this; }' : ''}
      static value = globalThis.classKeyTest.initialize();
    };`;
    const input = join(root, kind + '.js');
    writeFileSync(input, text);
    for (const optimization of [0, 1, 2]) {
      const name = `${kind}-O${optimization}`;
      const destination = join(root, name);
      const abc = destination + '.abc';
      const assembly = compile(input, abc, optimization);
      assert.match(assembly, /\bstlexvar\b/, name);
      execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const [record] = records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
      const restored = readFileSync(join(destination, record.source));
      const failures = [null, 'first read', 'first conversion', 'initializer'];
      if (pair) failures.push('second read', 'second conversion');
      for (const fault of failures) {
        const tag = `${name}-${fault}`;
        assert.deepEqual(await observeClassSelf(restored, fault, !pair, pair, tag),
          await observeClassSelf(text, fault, !pair, pair, tag), tag);
      }
    }
  }
  const script = join(root, 'script.js');
  writeFileSync(script, 'class ScriptKey extends base() { constructor() { super(); } static get [key()]() { return this; } }');
  for (const optimization of [0, 1, 2]) {
    const destination = join(root, `script-O${optimization}`);
    const abc = `${destination}.abc`;
    const original = compile(script, abc, optimization, false);
    execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
    const records = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8')).records;
    const [record] = records.filter(record => record.source_status !== 2);
    assert.equal(record.source_status, 0);
    assert.equal(record.source_language, 'arkts');
    const restored = join(destination, record.source);
    assert.ok(restored.endsWith('.ets'));
    const assembly = compile(restored, join(root, 'script-restored.abc'), optimization, false);
    assert.deepEqual(keyOperations(assembly), keyOperations(original));
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
