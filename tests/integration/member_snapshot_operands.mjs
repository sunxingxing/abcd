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
  for (const level of [0, 2]) {
    const out = join(directory, 'O' + level), abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
    assert.equal(row?.source_complete, true, JSON.stringify(row?.source_failure));
    const actual = await load(readFileSync(join(out, row.source), 'utf8'), 'emitted-O' + level + '.mjs');
    let count = 0;
    for (const name of Object.keys(forms)) for (const value of [0, -0, 4n, '7', undefined, Symbol('value')]) {
      for (const fault of [undefined, 'get log', 'key', 'get count', 'number', 'default', 'rhs', 'set count', 'call']) {
        assert.deepEqual(observe(actual[name], fault, value), observe(original[name], fault, value),
          `O${level}/${name}/${String(value)}/${fault}`);
        ++count;
      }
    }
    for (const mod of [original, actual]) {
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
