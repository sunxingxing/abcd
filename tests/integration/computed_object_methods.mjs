// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, buildDirectory] = process.argv.slice(2);
const directory = mkdtempSync(join(buildDirectory, 'computed-object-methods-'));
const load = source => import('data:text/javascript,' + encodeURIComponent(source));
function recover(label, source, level) {
  const input = join(directory, `${label}.js`);
  const bytecode = join(directory, `${label}.abc`);
  const output = join(directory, label);
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    `--opt-level=${level}`, `--output=${bytecode}`, input]);
  execFileSync(structure, [bytecode, output, '--debug-artifacts', '--workers', '8']);
  const rows = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const record = rows.find(row => row.source_status !== 2);
  return {record, source: record.source && readFileSync(join(output, record.source), 'utf8')};
}

const source = `
export function build(parts) {
  try {
    return {head: parts.head(), [parts.key()]() { return this.head; }, tail: parts.tail()};
  } catch (error) {
    parts.caught(error);
    return null;
  }
}
export function early(parts) {
  try {
    const key = parts.key;
    return {head: parts.head(), [key]() { return this.head; }, tail: parts.tail()};
  } catch (error) {
    parts.caught(error);
    return null;
  }
}
export class Buffered {
  static build() {
    const saved = Symbol.iterator;
    return {next: () => true, [saved]() { return this; }};
  }
}`;
const superMethod = `export function build(key) { return {[key]() { return super.answer; }}; }`;
const spreadMethods = `
export function before(parts) {
  return {...parts.first(), method(value) { return [this.mark, value]; }};
}
export function after(parts) {
  return {method(value) { return [this.mark, value]; }, ...parts.first()};
}
export function between(parts) {
  return {...parts.first(), method(value) { return [this.mark, value]; }, ...parts.second()};
}
export function phased(parts) {
  try {
    return {...parts.first(), first(value) { return [this.mark, value]; },
      ...parts.second(), second(value) { return [this.mark, value]; }};
  } catch (error) {
    parts.caught(error);
    return null;
  }
}`;
const capturedMethod = 'return {head: observe(1), [key]() { return this.head; }, tail: observe(2)};';
const capturedKey = site => `
export function establish(early, input, observe) {
  function build() {
    ${site === 'local' ? `try { ${capturedMethod} }
      catch (error) { observe(error.name); return null; }` : `
      try { observe(0); } catch (error) { observe(error.name); }
      ${capturedMethod}`}
  }
  if (early) build();
  let key = input;
  return build();
}`;
const marker = {};
const symbol = Symbol('key');
function effects(build, key, failure, early = false) {
  const trace = [];
  let live = key;
  const parts = {
    head() { trace.push('head'); if (early) live = 'changed'; return 17; },
    tail() { trace.push('tail'); return 29; },
    caught(value) { trace.push(value === marker ? 'caught' : 'different exception'); },
  };
  const read = () => {
    trace.push('key');
    const captured = live;
    return {[Symbol.toPrimitive](hint) {
      trace.push(['coerce', hint]);
      if (failure) throw marker;
      return captured;
    }};
  };
  if (early) Object.defineProperty(parts, 'key', {get: read});
  else parts.key = read;
  const output = build(parts);
  if (!output) return {trace, output};
  const properties = Reflect.ownKeys(output).map(key => {
    const {value, writable, configurable, enumerable} = Object.getOwnPropertyDescriptor(output, key);
    const result = typeof value === 'function' ? [value.name, value.call({head: 37})] : value;
    return [key, result, writable, configurable, enumerable];
  });
  return {trace, properties, ordinaryPrototype: Object.getPrototypeOf(output) === Object.prototype};
}

function spreadEffects(build, key, failure) {
  const trace = [];
  const source = (label, fields) => new Proxy(fields, {
    ownKeys(object) { trace.push(label + ':keys'); return Reflect.ownKeys(object); },
    getOwnPropertyDescriptor(object, name) {
      trace.push([label + ':descriptor', name]);
      return Reflect.getOwnPropertyDescriptor(object, name);
    },
    get(object, name, receiver) {
      trace.push([label + ':get', name]);
      if (failure === label && name === key) throw marker;
      return Reflect.get(object, name, receiver);
    },
  });
  const parts = {
    first() { trace.push('first'); return source('first', {mark: 17, [key]: 23}); },
    second() { trace.push('second'); return source('second', {[key]: 29, mark: 37}); },
    caught(error) { trace.push(error === marker ? 'caught' : 'different exception'); },
  };
  let output;
  try {
    output = build(parts);
  } catch (error) {
    assert.equal(error, marker);
    return {trace, threw: true};
  }
  if (output === null) return {trace, output};
  const properties = Reflect.ownKeys(output).map(key => {
    const {value, writable, configurable, enumerable} = Object.getOwnPropertyDescriptor(output, key);
    if (typeof value !== 'function') return [key, value, writable, configurable, enumerable];
    assert.throws(() => Reflect.construct(Object, [], value), TypeError);
    return [key, [value.name, value.length, value.call({mark: 41}, 43)], writable, configurable, enumerable];
  });
  return {trace, properties, ordinaryPrototype: Object.getPrototypeOf(output) === Object.prototype};
}

function capturedEffects(establish, early, key, failure) {
  const trace = [];
  const input = { [Symbol.toPrimitive](hint) {
    trace.push(['coerce', hint]);
    if (failure === 'key') throw marker;
    return key;
  }};
  const observe = value => {
    trace.push(value);
    if (value === 2 && failure === 'tail') throw marker;
    return value;
  };
  try {
    const object = establish(early, input, observe);
    const properties = object && Reflect.ownKeys(object).map(name => {
      const {value, enumerable, configurable, writable} = Object.getOwnPropertyDescriptor(object, name);
      return [name, typeof value === 'function' ? [value.name, value.call({head: 17})] : value,
        enumerable, configurable, writable];
    });
    return {trace, properties};
  } catch (error) {
    return {trace, error: error === marker ? 'marker' : error.name};
  }
}

try {
  const expected = await load(source);
  const expectedSpread = await load(spreadMethods);
  for (const level of [0, 1, 2]) {
    for (const [kind, name] of [['input', 'key'], ['builtin', 'Symbol.iterator']]) {
      const code = `export function make(key) {
        return [key, {[${name}]() { return this; }}];
      }`;
      const result = recover(`nested-${kind}-O${level}`, code, level);
      assert.equal(result.record.source_status, 0, JSON.stringify(result.record.source_failure));
      const {make} = await load(result.source);
      const seen = [];
      const key = {[Symbol.toPrimitive]() { seen.push('key'); return symbol; }};
      const [saved, object] = make(key);
      assert.equal(saved, key);
      assert.deepEqual(seen, kind === 'input' ? ['key'] : []);
      const field = kind === 'input' ? symbol : Symbol.iterator;
      assert.deepEqual(Reflect.ownKeys(object), [field]);
      assert.equal(object[field](), object);
      assert.throws(() => new object[field](), TypeError);
      const error = new Error('key');
      if (kind === 'input') assert.throws(() => make({[Symbol.toPrimitive]() { throw error; }}),
        thrown => thrown === error);
    }
    for (const method of ['get size() { return first.size; }', '[Symbol.iterator]() { return first.keys(); }']) {
      const code = `export function make() {
        const first = new Map(), second = new Map();
        return {label: 1, first, second, ${method}, lookup(k) { return second.get(k); }};
      }`;
      const label = method.startsWith('get') ? 'getter' : 'iterator';
      const result = recover(`guard-${label}-O${level}`, code, level);
      assert.equal(result.record.source_status, 0, JSON.stringify(result.record.source_failure));
      const item = (await load(result.source)).make();
      item.first.set('red', 4);
      item.second.set('red', 9);
      assert.equal(item.lookup('red'), 9);
      if (label === 'getter') assert.equal(item.size, 1);
      else assert.deepEqual([...item], ['red']);
    }
    // An observed field read before initialization must still throw.
    const early = `export function make() {
      const result = {label: 1, first: a, get size() { return a; }};
      const a = 1;
      return result;
    }`;
    assert.throws((await load(early)).make, ReferenceError);
    const before = recover(`guard-early-O${level}`, early, level);
    if (before.record.source_complete) assert.throws((await load(before.source)).make, ReferenceError);
    else assert.equal(before.record.source_status, 3);
    const accessors = `export function make(key) {
      return {get [key]() {return this.n;}, set [key](v) {this.n = v;}, get fixed() {return 7;}};
    }`;
    const pair = recover(`accessors-O${level}`, accessors, level);
    assert.equal(pair.record.source_status, 0, JSON.stringify(pair.record.source_failure));
    const {make} = await load(pair.source);
    for (const key of ['entry', Symbol('slot')]) {
      let conversions = 0;
      const obj = make({[Symbol.toPrimitive]() { ++conversions; return key; }});
      assert.equal(conversions, 2);
      const desc = Object.getOwnPropertyDescriptor(obj, key);
      const name = typeof key === 'symbol' ? '[slot]' : key;
      assert.equal(desc.get.name, 'get ' + name);
      assert.equal(desc.set.name, 'set ' + name);
      obj[key] = 23;
      assert.deepEqual([obj.n, obj[key], obj.fixed], [23, 23, 7]);
    }
    let attempts = 0;
    assert.throws(() => make({[Symbol.toPrimitive]() {
      if (++attempts === 2) throw new RangeError();
      return 'first';
    }}), RangeError);
    assert.equal(attempts, 2);
    const restored = recover(`methods-O${level}`, source, level);
    assert.equal(restored.record.source_status, 0, JSON.stringify(restored.record.source_failure));
    const actual = await load(restored.source);
    for (const key of ['extra', 'head', 'tail', '', '__proto__', symbol]) {
      for (const failure of [false, true]) {
        assert.deepEqual(effects(actual.build, key, failure), effects(expected.build, key, failure),
          `${level}/${String(key)}/${failure}`);
        assert.deepEqual(effects(actual.early, key, failure, true), effects(expected.early, key, failure, true),
          `${level}/${String(key)}/${failure}/early`);
      }
    }
    // A data key is evaluated at its own position and may alias a
    // subsequent method or accessor. A symbol stays a symbol throughout.
    for (const [variant, keyExpr] of [['direct', 'key'], ['copied', 'copy']]) {
      const mixed = `export function create(key) {
        const copy = key;
        return {[${keyExpr}]: 42, get size() { return 8; }, run() { return this.size; }};
      }`;
      const restored = recover(`mixed-${variant}-O${level}`, mixed, level);
      assert.equal(restored.record.source_status, 0, JSON.stringify(restored.record));
      const original = await load(mixed);
      const rebuilt = await load(restored.source);
      for (const key of ['size', 'run', 'other', '__proto__', symbol]) {
        const expectedObject = original.create(key);
        const object = rebuilt.create(key);
        assert.deepEqual(Reflect.ownKeys(object), Reflect.ownKeys(expectedObject));
        assert.equal(object.run(), expectedObject.run());
        assert.equal(Object.getPrototypeOf(object), Object.prototype);
        assert.equal(typeof Object.getOwnPropertyDescriptor(object, 'size').get, 'function');
        if (key !== 'size' && key !== 'run') assert.equal(object[key], 42);
      }
      const fault = new Error('conversion');
      assert.throws(() => rebuilt.create({[Symbol.toPrimitive]() { throw fault; }}), e => e === fault);
    }
    for (const [variant, fields] of [
      ['first', 'Factory: class {}, [key]: function() {}'],
      ['last', '[key]: function() {}, Factory: class {}'],
    ]) {
      const input = `export function assemble(key) { return {${fields}}; }`;
      const built = recover(`class-key-${variant}-O${level}`, input, level);
      assert.equal(built.record.source_status, 0, JSON.stringify(built.record.source_failure));
      const original = await load(input);
      const restored = await load(built.source);
      for (const key of ['callback', 'Factory', Symbol('run')]) {
        const observe = module => {
          const obj = module.assemble(key);
          return Reflect.ownKeys(obj).map(k => [k, obj[k].name, obj[k].prototype.constructor === obj[k]]);
        };
        assert.deepEqual(observe(restored), observe(original));
      }
    }
    const iterator = actual.Buffered.build();
    assert.strictEqual(iterator[Symbol.iterator](), iterator);
    assert.equal(iterator.next(), true);
    assert.throws(() => new iterator[Symbol.iterator](), TypeError);
    assert.deepEqual(Reflect.ownKeys(iterator), ['next', Symbol.iterator]);
    for (const [form, input] of [
      ['computed', superMethod],
      ['buffered', `export function build() { return {probe() { return super.answer; }}; }`],
      ['getter', `export function build() { return {get probe() { return super.answer; }}; }`],
      ['installed', `export function build(key, proto) {
        return {__proto__: proto, probe(v) { super.score = v; return super.read(); }};
      }`],
    ]) {
      const recovered = recover(`super-${form}-O${level}`, input, level);
      assert.equal(recovered.record.source_status, 0, JSON.stringify(recovered.record.source_failure));
      const {build} = await load(recovered.source);
      const key = form === 'computed' ? Symbol('query') : 'probe';
      const prototype = delta => ({
        get answer() { return this.data + delta; },
        set score(v) { this.data = v + delta; },
        read() { return this.data; },
      });
      const obj = build(key, prototype(1));
      if (form !== 'installed') Object.setPrototypeOf(obj, prototype(1));
      const receiver = {data: 10, answer: -1, read() { throw new Error(); }};
      const method = form === 'getter' ? Object.getOwnPropertyDescriptor(obj, key).get : obj[key];
      assert.equal(method.call(receiver, 10), 11);
      Object.setPrototypeOf(obj, prototype(5));
      assert.equal(method.call(receiver, 10), 15);
      assert.equal(receiver.data, form === 'installed' ? 15 : 10);
      assert.equal(obj.data, undefined);
      Object.setPrototypeOf(obj, null);
      assert.throws(() => method.call(receiver, 10), TypeError);
    }
    const restoredSpread = recover(`spread-methods-O${level}`, spreadMethods, level);
    assert.equal(restoredSpread.record.source_status, 0, JSON.stringify(restoredSpread.record.source_failure));
    const actualSpread = await load(restoredSpread.source);
    for (const form of ['before', 'after', 'between', 'phased'])
      for (const key of ['method', 'first', 'second', 'mark', '', '__proto__', '0', symbol])
        for (const failure of [undefined, 'first', 'second'])
          assert.deepEqual(spreadEffects(actualSpread[form], key, failure),
            spreadEffects(expectedSpread[form], key, failure), `${level}/${form}/${String(key)}/${failure}`);
    for (const site of ['caller', 'local']) {
      const original = capturedKey(site);
      const captured = recover(`captured-key-${site}-O${level}`, original, level);
      assert.equal(captured.record.source_status, 0, JSON.stringify(captured.record.source_failure));
      const actualKey = await load(captured.source);
      const expectedKey = await load(original);
      for (const key of ['other', 'head', 'tail', '', '__proto__', symbol])
        for (const failure of [undefined, 'key', 'tail']) for (const early of [false, true])
          assert.deepEqual(capturedEffects(actualKey.establish, early, key, failure),
            capturedEffects(expectedKey.establish, early, key, failure),
            `${level}/${site}/${String(key)}/${failure}/${early}`);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
