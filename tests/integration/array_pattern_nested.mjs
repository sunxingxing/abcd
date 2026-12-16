// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const packet = {left: 5, right: 8};
const fixtures = {
  beforeChild: ['const [a,b=[],[c]]=x; return [a,b,c];', [1, undefined, [2]]],
  childDefault: ['const [a,b,[c]=[]]=x; return [a,b,c];', [1, 2, [3]]],
  combined: ['const [a,b=[],[c]=[],d]=x; return [a,b,c,d];', [1, undefined, [3], 4]],
  callDefault: ['const [a,b=[],[c]=make(a),d]=x; return [a,b,c,d];', [1, undefined, undefined, 4]],
  first: ['const [[a,b],c]=x; return [a,b,c];', [[1,2],3]],
  last: ['const [a,[b,c]]=x; return [a,b,c];', [1,[2,3]]],
  siblings: ['const [[a,b],[c,d]]=x; return [a,b,c,d];', [[1,2],[3,4]]],
  deep: ['const [a,[b,[c,d]]]=x; return [a,b,c,d];', [1,[2,[3,4]]]],
  capture: ['const [[a,b],[c,d]]=x; return ()=>[a,b,c,d];', [[1,2],[3,4]]],
  flatCapture: ['const [a,b]=x; return ()=>[a,b];', [1,2]],
  // The first iterator must close before the second one is acquired.
  separate: ['const [a,b]=x; const [c,d]=a; return [c,d,b];', [[1,2],3]],
  objectOnly: ['const [{left:a,right:b}]=x; return [a,b];', [packet]],
  objectOneField: ['const [{left:a}]=x; return [a];', [packet]],
  objectFirst: ['const [{left:a,right:b},c]=x; return [a,b,c];', [packet,3]],
  objectLast: ['const [a,{left:b,right:c}]=x; return [a,b,c];', [3,packet]],
  objectAssignment: ['let a,b; [{left:a,right:b}]=x; return [a,b];', [packet]],
  objectCapture: ['const [{left:a,right:b}]=x; return ()=>[a,b];', [packet]],
  objectSeparate: ['const [item]=x; const {left:a,right:b}=item; return [a,b];', [packet]],
};
const guardedFixtures = {
  saved: ['state=o.begin(); const [a,[b,c]]=o.values(); return o.finish(a,b,c);', [1,[2,3]]],
  retained: ['const before=o.begin(); const data=o.values(); state=before;\n' +
    'const [a,[b,c]]=data; return o.finish(a,b,c);', [1,[2,3]]],
  repeated: ['state=o.begin(); const [a,[b,[c,d]]]=o.values(); return o.finish(a,b,c,d);', [1,[2,[3,4]]]],
  objectSaved: ['state=o.begin(); const [{left:a,right:b}]=o.values(); return o.finish(a,b);', [packet]],
  changed: ['let a,b; const data=o.values(); [state,[a,b]]=data; return o.finish(state,a,b);', [1,[2,3]]],
};
const formalFixtures = {
  formalDefault: ['const seed=0; o.prepare(seed); [first,second=seed]=o.values(); return o.finish(first,second);',
    [1, undefined]],
  agreedDefault: ['let seed; if (o.flag) seed=17; else seed=17; o.prepare(seed); ' +
    '[first,second=seed]=o.values(); return o.finish(first,second);', [1, undefined]],
  repeatedFormal: ['const seed=41; o.prepare(seed); [first=seed,second]=o.values(); ' +
    '[first=seed,second]=o.more(); return o.finish(first,second);', [undefined, 2]],
};
const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;

function observe(run, values, fault, failClose, guarded) {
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
    if (!Array.isArray(items)) {
      if (items !== packet) return items;
      const value = {};
      for (const key of Object.keys(packet)) Object.defineProperty(value, key, {get() {
        assert.equal(this, value);
        event(`${path} get ${key}`);
        return packet[key];
      }});
      return value;
    }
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
    const input = iterable(values, 'outer');
    const saved = {};
    identities.set(saved, 'saved object');
    const result = guarded ? run({
      begin() { event('begin'); return saved; },
      values() { event('values'); return input; },
      more() { event('more'); return iterable(values, 'later'); },
      get flag() { event('flag'); return values.length > 1; },
      prepare(value) { event(`prepare ${value}`); },
      finish(...items) { event('finish'); return items; },
      caught(state, error) {
        assert.ok(errors.has(error) || error instanceof TypeError);
        return ['caught', state, errors.get(error) ?? error.name];
      },
      failed(error, first, second) {
        assert.ok(errors.has(error) || error instanceof TypeError);
        return ['failed', first, second, errors.get(error) ?? error.name];
      },
    }, 60, 70) : run(input, value => {
      event('initializer');
      return iterable([value], 'initializer result');
    });
    const returned = typeof result === 'function' ? result() : result;
    return {trace, result: returned.map(value => identities.get(value) ?? value)};
  } catch (error) {
    if (!errors.has(error) && !(error instanceof TypeError)) throw error;
    return {trace, thrown: errors.get(error) ?? error.name};
  }
}

const work = mkdtempSync(join(process.cwd(), 'abcd-nested-'));
let comparisons = 0, guardedComparisons = 0, objectComparisons = 0, formalComparisons = 0;
try {
  for (const [name, [body, values]] of Object.entries({...fixtures, ...guardedFixtures, ...formalFixtures})) {
    const formal = Object.hasOwn(formalFixtures, name);
    const guarded = formal || Object.hasOwn(guardedFixtures, name);
    const source = formal
      ? 'export function run(o,first,second) { try { ' + body + ' } catch(error) { return o.failed(error,first,second); } }'
      : guarded
      ? 'export function run(o) { let state=0; try { ' + body + ' } catch(error) { return o.caught(state,error); } }'
      : name === 'callDefault'
      ? 'export function run(x, make) { ' + body + ' }'
      : 'export function run(x) { ' + body + ' }';
    const original = await load(source);
    if (name === 'objectOnly' || name === 'objectSeparate') {
      const {trace} = observe(original, values, undefined, false, guarded);
      assert.equal(trace.indexOf('outer.0 get left') < trace.indexOf('outer return'), name === 'objectOnly');
    }
    if (name === 'changed') {
      assert.deepEqual(observe(original, values, 'outer.0 call', false, guarded).result, ['caught', 0, 'outer.0 call']);
      assert.deepEqual(observe(original, values, 'outer.1 acquire', false, guarded).result, ['caught', 1, 'outer.1 acquire']);
    }
    const path = join(work, name + '.js');
    writeFileSync(path, source);
    // Exercise the changed save where the compiler's exception-control
    // lowering admits the pattern and reaches source projection.
    for (const api of [formal ? 18 : 17, 24]) for (const opt of name === 'changed' ? [0, 1] : [0, 1, 2]) {
      const output = join(work, [name, api, opt].join('-'));
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--record-name=' + name,
        '--target-api-version=' + api, '--opt-level=' + opt, '--output=' + abc, path]);
      execFileSync(engine, ['d', abc, '-o', output, '--workers', '8', '--debug-artifacts', '--json']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const input of [values, [1, 2, null, 4], [1, undefined, undefined, 4], [], values.slice(0, 1), [null, []], [[], [1]], [1, [2, []]]]) {
        const normal = observe(original, input, undefined, false, guarded);
        for (const fault of [undefined, ...normal.trace]) for (const failClose of [false, true]) {
          assert.deepEqual(observe(recovered, input, fault, failClose, guarded), observe(original, input, fault, failClose, guarded),
            JSON.stringify({name, api, opt, input, fault, failClose}));
          ++comparisons;
          if (guarded) ++guardedComparisons;
          if (name.startsWith('object')) ++objectComparisons;
          if (formal) ++formalComparisons;
        }
      }
    }
  }
  console.log(`${comparisons} nested pattern behavior comparisons, including ${guardedComparisons} protected, ${objectComparisons} object patterns and ${formalComparisons} formal defaults`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
