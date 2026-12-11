// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const fixtures = {
  first: ['const [[a,b],c]=x; return [a,b,c];', [[1,2],3]],
  last: ['const [a,[b,c]]=x; return [a,b,c];', [1,[2,3]]],
  siblings: ['const [[a,b],[c,d]]=x; return [a,b,c,d];', [[1,2],[3,4]]],
  deep: ['const [a,[b,[c,d]]]=x; return [a,b,c,d];', [1,[2,[3,4]]]],
  capture: ['const [[a,b],[c,d]]=x; return ()=>[a,b,c,d];', [[1,2],[3,4]]],
  flatCapture: ['const [a,b]=x; return ()=>[a,b];', [1,2]],
  // The first iterator must close before the second one is acquired.
  separate: ['const [a,b]=x; const [c,d]=a; return [c,d,b];', [[1,2],3]],
};
const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;

function observe(run, values, fault, failClose) {
  const trace = [];
  const errors = new Map();
  const identities = new Map();
  function event(label) {
    trace.push(label);
    if (label === fault || (failClose && label.endsWith(' return'))) {
      const error = new Error();
      errors.set(error, label);
      throw error;
    }
  }
  function iterable(items, path) {
    if (!Array.isArray(items)) return items;
    const object = {
      [Symbol.iterator]() {
        event(path + ' acquire');
        let index = 0;
        const iterator = {
          get next() {
            event(path + ' next');
            return function () {
              assert.equal(this, iterator);
              const i = index++;
              const slot = path + '.' + i;
              event(slot + ' call');
              return {
                get done() { event(slot + ' done'); return i >= items.length; },
                get value() { event(slot + ' value'); return iterable(items[i], slot); },
              };
            };
          },
          get return() {
            event(path + ' lookup');
            return function () {
              assert.equal(this, iterator);
              event(path + ' return');
              return {};
            };
          },
        };
        return iterator;
      },
    };
    identities.set(object, path);
    return object;
  }
  try {
    const result = run(iterable(values, 'outer'));
    const returned = typeof result === 'function' ? result() : result;
    return {trace, result: returned.map(value => identities.get(value) ?? value)};
  } catch (error) {
    if (!errors.has(error) && !(error instanceof TypeError)) throw error;
    return {trace, thrown: errors.get(error) ?? error.name};
  }
}

const work = mkdtempSync(join(process.cwd(), 'abcd-nested-'));
let comparisons = 0;
try {
  for (const [name, [body, values]] of Object.entries(fixtures)) {
    const source = 'export function run(x) { ' + body + ' }';
    const original = await load(source);
    const path = join(work, name + '.js');
    writeFileSync(path, source);
    for (const api of [17, 24]) for (const opt of [0, 2]) {
      const output = join(work, [name, api, opt].join('-'));
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--record-name=' + name,
        '--target-api-version=' + api, '--opt-level=' + opt, '--output=' + abc, path]);
      execFileSync(engine, ['d', abc, '-o', output, '--workers', '8', '--debug-artifacts', '--json']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const input of [values, [], values.slice(0, 1), [null, []], [[], [1]], [1, [2, []]]]) {
        const normal = observe(original, input);
        for (const fault of [undefined, ...normal.trace]) for (const failClose of [false, true]) {
          assert.deepEqual(observe(recovered, input, fault, failClose), observe(original, input, fault, failClose),
            JSON.stringify({name, api, opt, input, fault, failClose}));
          ++comparisons;
        }
      }
    }
  }
  console.log(comparisons + ' nested pattern behavior comparisons');
} finally {
  rmSync(work, {recursive: true, force: true});
}
