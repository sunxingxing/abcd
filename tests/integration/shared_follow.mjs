// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixtures] = process.argv.slice(2);
const metadata = JSON.parse(readFileSync(join(fixtures, 'compiler.json'), 'utf8'));
const digest = contents => createHash('sha256').update(contents).digest('hex');
const load = contents => import('data:text/javascript;base64,' + contents.toString('base64'));
const source = readFileSync(join(fixtures, metadata.source));
assert.equal(digest(source), metadata.source_sha256);
const original = await load(source);
const sentinel = {};
const payloads = new Map();
const cases = {
  switchJoin: ['a', 'b', 'c', 'default', 'branch', 'else', 'tail'],
  morePredecessors: ['a', 'b', 'c', 'default', 'branch', 'other', 'else', 'tail'],
  joinValues: ['a', 'b', 'c', 'default', 'branch', 'other', 'else', 'tail'],
  nestedIf: ['a', 'zero', 'one', 'two', 'other', 'tail'],
  guardedCases: ['a', 'b', 'c', 'default', 'branch', 'else', 'tail'],
  countedSwitch: ['a', 'b', 'c', 'default', 'branch', 'else', 'iteration', 'tail'],
  loopTransfers: ['skip', 'stop', 'one', 'two', 'other', 'iteration', 'tail'],
  abruptPaths: ['leave', 'raise', 'a', 'b', 'c', 'default', 'two', 'other', 'tail'],
  lazyCases: ['test-a', 'test-b', 'test-c', 'a', 'b', 'c', 'default', 'branch', 'else', 'tail'],
  finallyJoin: ['leave', 'a', 'b', 'other', 'finally', 'tail'],
  finallyOverrides: ['leave', 'raise', 'other', 'finally', 'override', 'tail'],
  awaitJoin: ['a', 'b', 'other', 'tail'],
  closureSwitch: ['a', 'b', 'c', 'default', 'branch', 'else', 'tail'],
  directCaseExit: ['off', 'a', 'skip', 'b', 'd', 'default', 'tail'],
  caseExitValues: ['off', 'seed', 'a', 'skip', 'b', 'd', 'default', 'tail'],
  loopCaseExit: ['a', 'skip', 'b', 'd', 'tail'],
};
const opaqueKey = {[Symbol.toPrimitive]() { throw new Error('strict comparison coerced the key'); }};
const keys = ['a', 'b', 'c', 'd', 'e', 'other', 'leave', 'raise', null, Symbol('key'), opaqueKey];

function valueFor(name) {
  if (!payloads.has(name)) payloads.set(name, Object.freeze({name}));
  return payloads.get(name);
}

async function trace(fn, name, mode, key, branch, failure, reject) {
  const log = [];
  const event = function(label, ...args) {
    assert.equal(this, undefined);
    log.push([label, ...args]);
    if (label === failure) {
      if (reject) return Promise.reject(sentinel);
      throw sentinel;
    }
    if (label === 'branch' || label === 'skip') return branch;
    if (label.startsWith('test-')) return args[0];
    if (name === 'awaitJoin') return Promise.resolve().then(() => {
      log.push(['settled', label]);
      return valueFor(label);
    });
    return valueFor(label);
  };
  try {
    const result = fn(mode, key, event);
    if (name === 'closureSwitch') {
      assert.equal(result.length, 0);
      return {values: [result(), result()], log};
    }
    return {value: await result, log};
  } catch (error) {
    assert.ok(error === sentinel || error === valueFor('raise'), `unexpected thrown value: ${String(error)}`);
    return {thrown: error, log};
  }
}

function closureTrace(make, branches, failure, failedRound) {
  let round = -1;
  const log = [], out = [], reads = [];
  const note = (name, ...args) => {
    log.push([name, ...args]);
    if (name === failure && round === failedRound) throw sentinel;
  };
  function action(name, calculate) {
    note(`get ${name}`);
    return function(value, delta) {
      assert.equal(this, probe);
      note(name, value, delta);
      return calculate(value, delta);
    };
  }
  const probe = {
    get left() { return action('left', (value, delta) => value + delta); },
    get middle() { return action('middle', value => value * 2); },
    get right() { return action('right', (value, delta) => value - delta); },
    tail(value) { assert.equal(this, probe); note('tail', value); },
    read(label, value) { assert.equal(this, probe); note('read', label, value); return value; },
  };
  const update = make(probe, 7);
  out.push(['update metadata', update.name, update.length]);
  for (const delta of branches) {
    ++round;
    try {
      const reader = update(delta);
      out.push(['update', reader.name, reader.length, reads.indexOf(reader)]);
      reads.push(reader);
    } catch (error) {
      assert.equal(error, sentinel);
      out.push(['throw update']);
    }
    for (const [index, read] of reads.entries()) {
      try { out.push(['value', read(index)]); }
      catch (error) { assert.equal(error, sentinel); out.push(['throw read']); }
    }
  }
  return {log, out};
}

function compilerCompletion(name, mode, key, failure) {
  if (mode !== 0 || (name !== 'finallyJoin' && name !== 'finallyOverrides')) return;
  // Pinned es2abc places the cleanup cloned before the early return inside
  // both original catches. A throw there reaches the outer cleanup copy.
  if (failure === 'finally') return [['leave'], ['finally'], ['finally']];
  if (name === 'finallyOverrides' && key === 'a' && failure === 'override') {
    return [['leave'], ['finally'], ['override'], ['finally'], ['override']];
  }
}

function checkRepeatedCleanup(emitted) {
  const first = {}, second = {};
  const examples = [
    {name: 'finallyJoin', key: 'b', fail: 'finally', log: ['leave', 'finally', 'finally'], thrown: first},
    {name: 'finallyJoin', key: 'b', fail: 'finally', again: true, log: ['leave', 'finally', 'finally'], thrown: second},
    {name: 'finallyOverrides', key: 'a', fail: 'finally', log: ['leave', 'finally', 'finally', 'override'], value: 'override'},
    {name: 'finallyOverrides', key: 'a', fail: 'override', log: ['leave', 'finally', 'override', 'finally', 'override'], value: 'override'},
    {name: 'finallyOverrides', key: 'a', fail: 'override', again: true, log: ['leave', 'finally', 'override', 'finally', 'override'], thrown: second},
  ];
  for (const example of examples) {
    const log = [];
    let calls = 0;
    const event = label => {
      log.push(label);
      if (label === example.fail) {
        if (++calls === 1) throw first;
        if (example.again) throw second;
      }
      return valueFor(label);
    };
    const run = () => emitted[example.name](0, example.key, event);
    if (example.thrown) assert.throws(run, error => error === example.thrown);
    else assert.equal(run(), valueFor(example.value));
    assert.deepEqual(log, example.log);
  }
  return examples.length;
}

async function verify(emitted) {
  let sourceComparisons = 0, compilerComparisons = 0;
  for (const [name, effects] of Object.entries(cases)) {
    for (const mode of [0, 1, 2, 3]) {
      for (const [keyIndex, key] of keys.entries()) {
        for (const branch of [false, true]) {
          for (const failure of [undefined, ...effects]) {
            const rejectionModes = name === 'awaitJoin' && failure ? [false, true] : [false];
            for (const reject of rejectionModes) {
              const inputs = [name, mode, key, branch, failure, reject];
              const scenario = JSON.stringify({name, mode, keyIndex, branch, failure, reject});
              const actual = await trace(emitted[name], ...inputs);
              const expected = await trace(original[name], ...inputs);
              const compilerLog = compilerCompletion(name, mode, key, failure);
              if (compilerLog) {
                assert.notDeepEqual(expected.log, compilerLog, scenario);
                assert.deepEqual(actual, {thrown: sentinel, log: compilerLog}, scenario);
                ++compilerComparisons;
              } else {
                assert.deepEqual(actual, expected, scenario);
                ++sourceComparisons;
              }
            }
          }
        }
      }
    }
  }
  for (const name of ['makeArrow', 'makeFunction']) {
    for (const a of [-3, 0, 2]) for (const b of [-3, 0, 2]) for (const c of [-3, 0, 2]) {
      for (const failure of [undefined, 'get left', 'get middle', 'get right', 'left', 'middle', 'right', 'tail', 'read']) {
        for (const round of [0, 1, 2]) {
          const branches = [a, b, c];
          assert.deepEqual(closureTrace(emitted[name], branches, failure, round),
            closureTrace(original[name], branches, failure, round), JSON.stringify({name, branches, failure, round}));
          ++sourceComparisons;
        }
      }
    }
  }
  compilerComparisons += checkRepeatedCleanup(emitted);
  return {sourceComparisons, compilerComparisons};
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-shared-follow-'));
try {
  for (const fixture of metadata.fixtures) {
    const abc = join(fixtures, fixture.path);
    assert.equal(digest(readFileSync(abc)), fixture.sha256);
    const out = join(directory, fixture.path);
    const run = spawnSync(structure, [abc, out, '--workers', '8', '--value-source'], {encoding: 'utf8'});
    assert.equal(run.status, 0, run.stderr);
    const rows = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records;
    const records = rows.filter(record => record.source_status !== 2);
    assert.equal(records.length, 1);
    assert.equal(records[0].source_status, 0, JSON.stringify(records[0]));
    const output = readFileSync(join(out, records[0].source));
    assert.ok(output.toString().match(/\bswitch \(/g)?.length >= 4, 'native shared switch recovery');
    const {sourceComparisons, compilerComparisons} = await verify(await load(output));
    console.log(`${fixture.path}: ${sourceComparisons} source comparisons, ${compilerComparisons} bytecode completion comparisons`);
  }
  // A duplicated continuation and a lost phi value have different effects
  // even when both mutants still parse and return successfully.
  const originalText = source.toString();
  const twice = originalText.replace("return event('tail');", "event('tail'); return event('tail');");
  const missing = originalText.replace("return event('tail', result);", "return event('tail', undefined);");
  assert.notEqual(twice, originalText);
  assert.notEqual(missing, originalText);
  const twiceModule = await load(Buffer.from(twice));
  const missingModule = await load(Buffer.from(missing));
  assert.notDeepEqual(await trace(twiceModule.switchJoin, 'switchJoin', 1, 'a', false),
    await trace(original.switchJoin, 'switchJoin', 1, 'a', false));
  assert.notDeepEqual(await trace(missingModule.joinValues, 'joinValues', 1, 'a', false),
    await trace(original.joinValues, 'joinValues', 1, 'a', false));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
