// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const slot = 73;
const sources = {
  receiver: `const target = payload.open();
    let result = false;
    try { const values = target.read(sink, [payload]); result = values[0] === payload; }
    catch (error) { sink('inner', error); }
    return result;`,
  copied: `const original = payload.open();
    const target = original;
    let result = false;
    try { const values = target.read(sink, [payload]); result = values[0] === payload; }
    catch (error) { sink('inner', error); }
    return result;`,
  protected: `let result = false;
    try { const target = payload.open();
      const values = target.read(sink, [payload]); result = values[0] === payload; }
    catch (error) { sink('inner', error); }
    return result;`,
  single: `const items = payload.items || [];
    try { return sink(items[${slot}]); } catch (error) { return sink('inner', error); }`,
  nested: `try {
    const kind = payload.type;
    const items = payload.items || [];
    try { return sink(items[${slot}], kind); } catch (error) { return sink('inner', error); }
  } catch (error) { return sink('outer', error); }`,
  fallible: `try {
    const items = payload.items || fallback();
    try { return sink(items[${slot}]); } catch (error) { return sink('inner', error); }
  } catch (error) { return sink('outer', error); }`,
  switched: `try {
    const kind = payload.type;
    const items = payload.items || [];
    try {
      const item = items[${slot}];
      switch (kind) {
        case 'a': sink.a(item); break;
        case 'b': sink.b(item); break;
        case 'c': sink.c(item); break;
        case 'd': sink.d(item); break;
        case 'e': sink.e(item); break;
        case 'f': sink.f(item); break;
      }
    } catch (error) { sink('inner', error); }
  } catch (error) { sink('outer', error); }`,
};
const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;

function observe(run, type, supplied, failure) {
  const events = [];
  const seen = [];
  const marker = {};
  const effect = (site, value) => {
    events.push(site);
    if (site === failure) throw marker;
    return value;
  };
  const items = {get [slot]() { return effect('item', 'given'); }};
  const payload = {
    open() { return effect('open', this); },
    read(callback, values) {
      assert.equal(this, payload);
      assert.equal(callback, sink);
      return effect('read', values);
    },
    get type() { return effect('type', type); },
    get items() { return effect('items', supplied ? items : null); },
  };
  const sink = (value, detail) => {
    if (value === 'outer' || value === 'inner') return [effect(value, value), detail === marker];
    return effect('call', value);
  };
  for (const key of ['a', 'b', 'c', 'd', 'e', 'f']) {
    sink[key] = item => effect('call', item);
  }
  const fallback = () => effect('fallback', []);
  const get = Object.getOwnPropertyDescriptor(Array.prototype, slot);
  Object.defineProperty(Array.prototype, slot, {configurable: true, get() {
    assert.ok(Array.isArray(this));
    assert.equal(this.length, 0);
    assert.equal(seen.includes(this), false);
    seen.push(this);
    return effect('item', 'new');
  }});
  const results = [];
  try {
    for (let i = 0; i < 2; ++i) {
      try { results.push(run(payload, sink, fallback)); }
      catch (error) { results.push(error === marker ? 'propagated input error' : error.name); }
    }
  } finally {
    if (get) Object.defineProperty(Array.prototype, slot, get);
    else delete Array.prototype[slot];
  }
  return {events, results, arrays: seen.length};
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-allocation-catch-scope-'));
let comparisons = 0;
try {
  for (const [name, body] of Object.entries(sources)) {
    const text = `export function run(payload, sink, fallback) { ${body} }`;
    const original = await load(text);
    const input = join(directory, name + '.js');
    writeFileSync(input, text);
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const type of name === 'switched' ? ['a', 'f', 'miss'] : ['a']) {
        for (const supplied of [false, true]) {
          for (const failure of [undefined, 'type', 'items', 'item', 'fallback', 'call', 'open', 'read']) {
            assert.deepEqual(observe(recovered, type, supplied, failure), observe(original, type, supplied, failure),
              `${name}/O${level}: ${type}, supplied ${supplied}, ${failure}`);
            ++comparisons;
          }
        }
      }
      if (['receiver', 'copied', 'protected'].includes(name)) {
        assert.deepEqual(observe(recovered, 'a', true, 'open').events,
          name === 'protected' ? ['open', 'inner', 'open', 'inner'] : ['open', 'open']);
        assert.deepEqual(observe(recovered, 'a', true, 'read').events,
          ['open', 'read', 'inner', 'open', 'read', 'inner']);
      }
      if (name === 'fallible') assert.deepEqual(observe(recovered, 'a', false, 'fallback').results,
        [['outer', true], ['outer', true]]);
      if (name === 'nested') assert.deepEqual(observe(recovered, 'a', false, 'item').results,
        [['inner', true], ['inner', true]]);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(`${comparisons} array identity and catch scope behavior comparisons`);
