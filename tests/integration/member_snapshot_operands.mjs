// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-member-snapshot-'));
const forms = {
  prefix: '++active.count',
  postfix: 'active.count--',
  computed: '++active[key]',
  compound: 'active[key] += rhs()',
};
const source = Object.entries(forms).map(([name, update]) => `
export function ${name}(owner) {
  let active = owner;
  return function(sink, key, rhs) {
    return sink.log('value=' + (${update}) + '');
  };
}`).join('\n') + `
export function choose(sink, state, obj) {
  return sink.send(state.n++, obj.item.value || 2);
}
export function nullish(sink, state, obj) {
  return sink.send(state.n++, (obj.item.value ?? 2) + 3);
}
export function reread(sink, state, obj) {
  return sink.send(state.n++, obj.item.value ? obj.item.value : 2);
}
export function early(owner, publish) {
  function update(sink) { return sink.log('value=' + (++active.count) + ''); }
  publish(update);
  let active = owner;
  return update;
}
export function retained(owner) {
  return function(sink) {
    const base = owner.item;
    return sink.log('value=' + (++base.count) + '', base.count);
  };
}
const left = 'west', right = 'east';
export function project(open, key) {
  const pair = open();
  const a = pair.x;
  const b = pair.y;
  const result = {};
  result[key] = a;
  result.other = b;
  return result;
}
export function decide(test, read) {
  try {
    ({});
    ({seen: read(0)});
    if (test ? read(1) : read(2) ? read(3) : read(4))
      return {north: 1, south: 2, east: 3, west: 4};
  } catch (error) { return error; }
  return {};
}
export function walk(limit, observe) {
  let i, x, y, z;
  for (i = 0, x = 1, y = 2, z = 3; i < limit; x += y, y += z, z += x, ++i) {
    observe(i, x, y, z);
  }
}
export function advance(step) {
  for (let i = 0; i < 3; step(i), step(i + 1), step(i + 2), ++i) {
    if (i === 0) continue;
    if (i === 2) break;
    step(-1);
  }
}
export function repeat(test, read) {
  let n = 0;
  for (; test ? read(n) : n < 2 ? read(n + 1) : false; ++n) {}
  return n;
}
export class Survey {
  collect(open, measure) {
    const point = open();
    const x = point.x;
    const y = point.y;
    const record = {};
    record[left] = x;
    record[right] = measure();
    record.y = y;
    return record;
  }
  fill(output, sample) {
    try {
      if (!output[left]) output[left] = 'a' + 'b';
      if (!output[right]) output[right] = sample();
      return output;
    } catch (error) {
      return error;
    }
  }
  choose(enabled, open) {
    let point;
    if (enabled) return (point = open()).x + point.y;
    return point;
  }
}
export class Counter {
  static update(sink) { return sink.log('value=' + (++Counter.count) + ''); }
}
import {live} from './dependency.mjs';
export function imported(sink) {
  return sink.log('value=' + (++live.count) + '');
}`;
function load(text, filename) {
  const path = join(directory, filename);
  writeFileSync(path, text);
  return import(pathToFileURL(path));
}

function observe(make, fault, initial) {
  const events = [], marker = {};
  const note = event => { events.push(event); if (event === fault) throw marker; };
  const key = {[Symbol.toPrimitive]() { note('key'); return 'count'; }};
  let state = initial;
  const owner = {
    get count() {
      assert.equal(this, owner); note('get count');
      return {[Symbol.toPrimitive](hint) { note(hint); return state; }};
    },
    set count(value) { assert.equal(this, owner); note('set count'); state = value; },
  };
  const sink = {get log() {
    assert.equal(this, sink); note('get log');
    return function(value) { assert.equal(this, sink); note('call'); return value; };
  }};
  try {
    const result = make(owner)(sink, key, () => { note('rhs'); return typeof initial === 'bigint' ? 3n : 3; });
    return {events, result, state};
  } catch (error) {
    if (error !== marker) assert.ok(error instanceof TypeError);
    return {events, thrown: error === marker ? 'marker' : error.name, state};
  }
}

function observeEarly(make) {
  const events = [];
  const owner = {count: 2};
  const sink = {get log() { events.push('get log'); return value => value; }};
  const late = make(owner, fn => {
    try { fn(sink); } catch (error) { events.push(error.name); }
  });
  events.push(late(sink), owner.count);
  return events;
}

function observeChoice(run, value, fault) {
  const trace = [];
  const record = event => {
    trace.push(event);
    if (event === fault) throw event;
  };
  const state = {get n() { record('read'); return 5; }, set n(v) { record('write'); trace.push(v); }};
  const obj = {get item() {
    record('item');
    return {get value() { record('value'); return value; }};
  }};
  const sink = {get send() {
    record('lookup');
    return function(...args) { trace.push(this === sink, ...args); };
  }};
  try { run(sink, state, obj); } catch (error) { trace.push('caught', error); }
  return trace;
}

function observeRetained(make) {
  const events = [];
  let count = 2;
  const base = {get count() { events.push('get'); return count; },
    set count(n) { events.push('set'); count = n; }};
  const input = {get item() { events.push('base'); return base; }};
  const sink = {log(...args) { events.push(...args); }};
  make(input)(sink);
  return events;
}

try {
  const input = join(directory, 'members.js');
  writeFileSync(input, source);
  const dependency = await load('export let live; export function set(value) { live = value; }', 'dependency.mjs');
  const original = await load(source, 'original.mjs');
  for (const level of [0, 1, 2]) {
    const out = join(directory, 'O' + level), abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
    assert.equal(row?.source_complete, true, JSON.stringify(row?.source_failure));
    const actual = await load(readFileSync(join(out, row.source), 'utf8'), 'emitted-O' + level + '.mjs');
    for (const name of ['choose', 'nullish', 'reread']) {
      for (const value of [0, null, 7]) {
        for (const fault of [undefined, 'lookup', 'write', 'item', 'value']) {
          assert.deepEqual(observeChoice(actual[name], value, fault),
            observeChoice(original[name], value, fault), `O${level}/${name}/${value}/${fault}`);
        }
      }
    }
    assert.match(actual.walk.toString(), /for \(\n(?:[^;]+;\n){2}[^;]+,\n\s+\+\+\w+\n\s*\)/);
    const decision = actual.decide.toString();
    assert.doesNotMatch(decision, /\(\{\}\);/);
    assert.match(decision, /return \{\n\s+north: 1,\n\s+south: 2,/);
    for (const body of [decision, actual.repeat.toString()]) {
      assert.match(body, /\n( +)\? .*\n\1: .*\n\1  \? /);
    }
    const collect = actual.Survey.prototype.collect.toString();
    for (const body of [collect, actual.project.toString()]) {
      assert.match(body, /const (\w+) = \w+\(\);\s+const \w+ = \1\.x;/);
      assert.match(body, /const (\w+) = \{\};\s+\1\[/);
    }
    assert.match(collect, /\w+\[\w+\] = \w+\(\);/);
    assert.doesNotMatch(actual.Survey.prototype.fill.toString(), /const value\d+ = local\d+;/);
    let count = 0;
    for (const name of Object.keys(forms)) for (const value of [0, -0, 4n, '7', undefined, Symbol('value')]) {
      for (const fault of [undefined, 'get log', 'key', 'get count', 'number', 'default', 'rhs', 'set count', 'call']) {
        assert.deepEqual(observe(actual[name], fault, value), observe(original[name], fault, value),
          `O${level}/${name}/${String(value)}/${fault}`);
        ++count;
      }
    }
    for (const mod of [original, actual]) {
      for (const flag of [true, false]) {
        const trace = [];
        assert.deepEqual(mod.decide(flag, i => { trace.push(i); return i !== 2; }),
          {north: 1, south: 2, east: 3, west: 4});
        assert.deepEqual(trace, flag ? [0, 1] : [0, 2, 4]);
        trace.length = 0;
        assert.equal(mod.repeat(flag, i => { trace.push(i); return i < 2; }), flag ? 2 : 1);
        assert.deepEqual(trace, flag ? [0, 1, 2] : [1, 2]);
      }
      const positions = [];
      mod.walk(3, (...args) => positions.push(args));
      assert.deepEqual(positions, [[0, 1, 2, 3], [1, 3, 5, 6], [2, 8, 11, 14]]);
      const updates = [];
      mod.advance(i => updates.push(i));
      assert.deepEqual(updates, [0, 1, 2, -1, 1, 2, 3]);
      const survey = new mod.Survey();
      const events = [];
      const open = () => {
        events.push('open');
        return {get x() { events.push('x'); return 1; }, get y() { events.push('y'); return 2; }};
      };
      assert.equal(survey.choose(false, open), undefined);
      assert.deepEqual(events, []);
      assert.deepEqual(survey.collect(open, () => { events.push('read'); return 3; }),
        {west: 1, east: 3, y: 2});
      assert.deepEqual(events, ['open', 'x', 'y', 'read']);
      events.length = 0;
      assert.deepEqual(mod.project(open, 'first'), {first: 1, other: 2});
      assert.deepEqual(events, ['open', 'x', 'y']);
      assert.equal(survey.choose(true, open), 3);
      const fault = new Error();
      assert.throws(() => survey.collect(() => ({get x() { throw fault; },
        get y() { assert.fail(); }}), () => assert.fail()), e => e === fault);
      const output = {};
      assert.equal(survey.fill(output, () => { throw fault; }), fault);
      assert.deepEqual(output, {west: 'ab'});
      output.east = 5;
      assert.equal(survey.fill(output, () => assert.fail()), output);
      assert.deepEqual(observeEarly(mod.early), ['get log', 'ReferenceError', 'get log', 'value=3', 3]);
      assert.deepEqual(observeRetained(mod.retained), ['base', 'get', 'set', 'get', 'value=3', 3]);
      mod.Counter.count = 7n;
      assert.equal(mod.Counter.update({log: value => value}), 'value=8');
      assert.equal(mod.Counter.count, 8n);
      const first = {count: 0}, second = {count: 4};
      dependency.set(first);
      assert.equal(mod.imported({get log() { dependency.set(second); return x => x; }}), 'value=5');
      assert.equal(first.count, 0);
      assert.equal(second.count, 5);
    }
    console.log(`O${level}: ${count} member update comparisons`);
  }
} finally { rmSync(directory, {recursive: true, force: true}); }
