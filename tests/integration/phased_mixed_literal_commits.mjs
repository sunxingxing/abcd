// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'phased-mixed-commits-'));
const child = 'create(data.item,{className:data.enabled?"a":"b",style:{pointer:px(7),top:px(value),left:px(value)},children:value})';
const array = `[create(data.first,{value:data.a,children:value}),create(data.second,{value:data.b,children:${child}})]`;
const object = 'create(data.item,{style:{top:px(value+2),height:px(value+2),background:data.background?data.background:"#fff",...data},children:value})';
const awaited = '[data.before(),data.enabled ? await data.left() : data.right(),data.after()]';
const leading = 'data.flag && create(data.first,{value:data.a})';
const middle = 'create(data.second,{value:data.b})';
const tail = `data.enabled ? ${child} : create(data.list,{children:
  data.background ? create(data.first,{value:data.a}) : create(data.second,{value:data.b})})`;
const guarded = body => `try { ${body} } catch(e) { return fail(e); }`;
const branches = guarded(`if(data.flag) return create(data.list,{children:${array}}); return ${object};`);
const fixtures = {
  branches: ['function', branches],
  sameBranch: ['function', guarded(`const left=${array}; const right=${object}; return [left,right];`)],
  arrayFirst: ['async function', guarded(`const left=${awaited}; const right=${object}; return [left,right];`)],
  arraySecond: ['async function', guarded(`const right=${object}; const left=${awaited}; return [left,right];`)],
  observed: ['function', guarded(`const left=${array}; wrap(left); const right=${object}; return [left,right];`)],
  nested: ['function', guarded(`return create(data.outer,{children:[${object},create(data.list,{children:${array}})]});`)],
  selectedEnds: ['function', guarded(`return create(data.outer,{children:[${leading},${middle},${tail}]});`)],
  retainedEnds: ['function', guarded(`const first=${leading}; const second=${middle}; const last=${tail};
    return create(data.outer,{children:[first,second,last]});`)],
  captured: ['function', `return function nested(value) {${branches}};`],
};
const source = ([kind, body]) => `export ${kind} run(data,value,px,wrap,fail,create) { ${body} }\n`;
const load = async text => (await import('data:text/javascript;charset=utf-8,' + encodeURIComponent(text))).run;

async function observe(run, name, flag, present, stop, hostile = false) {
  let events = '', count = 0, lookups = 0, setterHits = 0, exposed;
  const failure = new Error('injected');
  const effect = (event, value) => {
    events += `${event};`;
    if (++count === stop) throw failure;
    return value;
  };
  const data = Object.create(null, {
    flag: {get: () => effect('flag', flag)},
    enabled: {get: () => effect('enabled', flag)},
    item: {get: () => effect('item', 'item')},
    first: {get: () => effect('first', 'first')},
    second: {get: () => effect('second', 'second')},
    list: {get: () => effect('list', 'list')},
    outer: {get: () => effect('outer', 'outer')},
    a: {get: () => effect('a', 1)},
    b: {get: () => effect('b', 2)},
    background: {configurable: true, get() {
      const suffix = ++lookups;
      return effect(`background ${suffix}`, present ? `color-${suffix}` : '');
    }},
    ['__proto__']: {enumerable: true, get: () => effect('spread', 5)},
    before: {value() { assert.equal(this, data); return effect('before', 6); }},
    left: {value() { assert.equal(this, data); return Promise.resolve(effect('left', 7)); }},
    right: {value() { assert.equal(this, data); return effect('right', 8); }},
    after: {value() { assert.equal(this, data); return effect('after', 9); }},
  });
  const fail = error => { assert.equal(error, failure); return effect('caught', failure); };
  if (hostile) Object.defineProperty(Array.prototype, '0', {
    configurable: true, set() { ++setterHits; throw new Error('unexpected inherited indexed Set'); },
  });
  let value;
  try {
    value = await run(data, 4, number => effect(`px ${number}`, number * 10),
      list => { exposed = list; return effect('expose', list); }, fail,
      (tag, properties) => effect(`create ${tag}`, {tag, properties}));
    if (name === 'captured') value = value(4);
  } finally {
    if (hostile) delete Array.prototype[0];
  }
  assert.equal(setterHits, 0);
  if (value === failure) return {events, count, completion: 'caught'};
  if (name === 'observed') assert.equal(value[0], exposed);
  return {events, count, value};
}

try {
  let comparisons = 0;
  for (const [name, fixture] of Object.entries(fixtures)) {
    const text = source(fixture);
    const input = join(directory, name + '.js');
    writeFileSync(input, text);
    const original = await load(text);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const out = join(directory, `${name}-${api}-O${level}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify({name, api, level, failure: record?.source_failure}));
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const flag of [false, true]) for (const present of [false, true]) {
        const expected = await observe(original, name, flag, present, -1);
        for (const hostile of [false, true]) {
          assert.deepEqual(await observe(recovered, name, flag, present, -1, hostile), expected);
          ++comparisons;
        }
        for (let stop = 1; stop <= expected.count; ++stop) {
          assert.deepEqual(await observe(recovered, name, flag, present, stop),
            await observe(original, name, flag, present, stop));
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} mixed literal behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
