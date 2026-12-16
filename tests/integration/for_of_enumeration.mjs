// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const enumeration = field => `
    const source = parse(item.${field});
    if (source) for (const key in source) result[key] = source[key];
`;
const variants = [
  {name: 'single', body: enumeration('first')},
  {name: 'paired', async: true, body: `
    { ${enumeration('first')} }
    { ${enumeration('second')} }
  `},
  {name: 'relayed', async: true, body: `
    try { ${enumeration('first')} } catch (error) { throw error; }
    { ${enumeration('second')} }
  `},
  {name: 'replacement', body: `
    try { ${enumeration('first')} } catch (error) { throw sink.replace(error, result); }
  `},
  {name: 'observed', unsupported: true, body: `
    try { ${enumeration('first')} } catch (error) { sink.observe(error, result); }
  `},
];

function sourceOf({async = false, body}) {
  return `export ${async ? 'async ' : ''}function run(fetch, parse, sink, finish) {
  try {
    for (const item of ${async ? 'await ' : ''}fetch()) {
      const result = {id: item.id};
      ${body}
      ${async ? 'await ' : ''}sink(result);
    }
    return finish();
  } catch (error) { return finish(error); }
}`;
}

async function observe(run, input, fault, closeMode) {
  const events = [];
  const bodyError = {};
  const closeError = {};
  const replacement = {};
  const describe = error => error === bodyError ? 'body' :
    error === closeError ? 'close' : error === replacement ? 'replacement' : error?.name;
  const note = (name, ...data) => {
    events.push([name, ...data]);
    if (fault === name) throw bodyError;
  };
  const makeSource = (field, values) => values == null ? null : new Proxy(
    Object.assign(Object.create({inherited: field}), values), {
      ownKeys(target) {
        note(field + ':acquire');
        return Reflect.ownKeys(target);
      },
      getOwnPropertyDescriptor(target, key) {
        note(field + ':advance', key);
        return Reflect.getOwnPropertyDescriptor(target, key);
      },
      get(target, key) {
        note(field + ':read', key);
        return Reflect.get(target, key);
      },
    });
  const item = {
    get id() { note('id'); return 1; },
    get first() { note('first:rhs'); return makeSource('first', input[0]); },
    get second() { note('second:rhs'); return makeSource('second', input[1]); },
  };
  let position = 0;
  const iterator = {get next() {
    note('next:get');
    return function () {
      assert.equal(this, iterator);
      note('next:call', position);
      return position++ === 0 && input.length ? {done: false, value: item} : {done: true};
    };
  }};
  Object.defineProperty(iterator, 'return', {get() {
    note('close:get');
    if (closeMode === 'getter') throw closeError;
    if (closeMode === 'missing') return;
    if (closeMode === 'null') return null;
    return function () {
      assert.equal(this, iterator);
      note('close:call');
      if (closeMode === 'call') throw closeError;
      return closeMode === 'primitive' ? 1 : {};
    };
  }});
  const iterable = {[Symbol.iterator]() { note('iterator'); return iterator; }};
  const sink = result => {
    note('sink', {...result});
    if (fault === 'await') return Promise.reject(bodyError);
  };
  sink.observe = (error, result) => note('observe', describe(error), {...result});
  sink.replace = (error, result) => { note('replace', describe(error), {...result}); return replacement; };
  try {
    const result = await run(() => iterable, source => { note('parse'); return source; }, sink,
      error => { note('finish', describe(error)); return describe(error); });
    events.push(['result', result]);
  } catch (error) {
    if (error?.name === 'AssertionError') throw error;
    events.push(['escaped', describe(error)]);
  }
  return events;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-for-of-enumeration-'));
try {
  let sources = 0, refusals = 0, comparisons = 0;
  for (const variant of variants) {
    const text = sourceOf(variant);
    const expected = (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).run;
    const fixture = join(directory, variant.name + '.js');
    writeFileSync(fixture, text);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const out = join(directory, `${variant.name}-API${api}-O${opt}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      if (variant.unsupported && !record?.source_complete) {
        assert.deepEqual(record?.source_failure?.causes?.at(-1),
          {domain: 'abcd::source::ForInError', value: 3});
        ++refusals;
        continue;
      }
      assert.equal(record?.source_complete, true, out + ' ' + JSON.stringify(record?.source_failure));
      const actual = (await import(pathToFileURL(join(out, record.source)))).run;
      ++sources;
      const faults = ['none', 'next:get', 'next:call', 'id', 'parse', 'first:rhs',
        'first:acquire', 'first:advance', 'first:read', 'second:rhs', 'second:acquire',
        'second:advance', 'second:read', 'observe', 'sink'];
      if (variant.async) faults.push('await');
      for (const input of [[], [null, {}], [{a: 1, b: 2}, {a: 4}]]) {
        for (const fault of faults) for (const close of ['plain', 'missing', 'null', 'getter', 'call', 'primitive']) {
          const args = [input, fault, close];
          assert.deepEqual(await observe(actual, ...args), await observe(expected, ...args),
            `${variant.name}/API${api}/O${opt}/${JSON.stringify(input)}/${fault}/${close}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({sources, refusals, comparisons}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
