// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, semantic, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-close-liveout-'));
const bodies = {
  'continue-return': 'if (!choose(item)) continue; result = transform(item); return result;',
  'conditional-return': 'if (choose(item)) { result = transform(item); return result; }',
  'continue-break': 'if (!choose(item)) continue; result = transform(item); break;',
  'continue-throw': 'if (!choose(item)) continue; result = transform(item); throw result;',
  'loop-carried': 'if (choose(item)) { result = transform(item); continue; } return result;',
};
const stableInitializers = {
  'stable-break': 'let result = choose(null) ? transform(null) : null;',
  'stable-split-break': 'let result; if (choose(null)) result = transform(null); else result = transform(0);',
};
for (const name of Object.keys(stableInitializers)) bodies[name] = 'if (!choose(item)) continue; break;';

function trace(run, selected, failure, initialize) {
  const events = [];
  const step = name => {
    events.push(name);
    if (name === failure) throw name;
  };
  const iterable = {[Symbol.iterator]() {
    step('acquire');
    let index = 0;
    return {
      get next() {
        step('read next');
        return () => {
          step(`next ${index}`);
          const item = ++index;
          return {get done() { step(`done ${item}`); return item > 2; },
            get value() { step(`value ${item}`); return item; }};
        };
      },
      get return() {
        step('read return');
        return () => { step('close'); return {}; };
      },
    };
  }};
  try {
    const result = run(iterable, item => { step(`choose ${item}`); return item === null ? initialize : item === selected; },
      item => { step(`transform ${item}`); return `saved ${item}`; },
      error => events.push(['caught', error]));
    return {events, result};
  } catch (thrown) {
    assert.equal(thrown, failure);
    return {events, thrown};
  }
}

let stableComparisons = 0;
function nestedTrace(run, selected, failure) {
  const events = [];
  function* values(name, items) {
    try { yield* items; events.push(name + ' done'); }
    finally {
      events.push(name + ' close');
      if (failure === name) throw name;
    }
  }
  const row = values('inner', [1, 2]);
  const result = run(values('outer', [row]), x => x === row || x === selected,
    (...args) => { events.push(args); return args[0] * 10; });
  return {events, result};
}

async function checkNestedBreak() {
  for (const copy of [false, true]) {
    const source = `export function run(rows, stop, visit) {
      let last = 0;
      try {
        for (const row of rows) {
          if (stop(row)) {
            for (const x of row) {
              ${copy ? 'const y = x;' : ''}
              if (stop(x)) { last = visit(${copy ? 'y' : 'x'}); break; }
            }
            ${copy ? 'visit(last);' : ''}
            break;
          }
        }
      } catch (error) { visit(error, last); }
      return last;
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, 'nested.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(root, `nested-${copy}-${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.ok(record.source_complete, JSON.stringify(record.source_failure));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const selected of [-1, 1, 2])
        for (const failure of [null, 'inner', 'outer'])
          assert.deepEqual(nestedTrace(actual, selected, failure), nestedTrace(expected, selected, failure));
    }
  }
}

try {
  await checkNestedBreak();
  // A discarded conversion can consume a spill after close. Its inputs
  // may still have effects, and an observed conversion must survive.
  for (const [name, suffix] of Object.entries({
    discarded: '!saved;',
    copied: 'const copy = saved; !copy;',
    observed: 'return !saved;',
    effect: '!transform(saved);',
  })) {
    const source = `export function run(rows, choose, transform) {
      let saved;
      for (const item of rows) {
        transform(item);
        if (choose(item)) { saved = item; break; }
      }
      ${suffix}
    }`;
    const {run: expected} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(root, name + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.equal(record.source_status, 0, name + level + JSON.stringify(record.source_failure));
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const selected of [-1, 1, 2])
        for (const fault of [null, 'transform 1', 'choose 2', 'read return', 'close', 'transform undefined'])
          assert.deepEqual(trace(run, selected, fault), trace(expected, selected, fault), name + level);
    }
  }
  for (const [name, body] of Object.entries(bodies)) {
    const initial = stableInitializers[name];
    for (const readsSavedValue of [false, true]) {
      const observed = readsSavedValue ? 'result' : 'error';
      const source = `export class Probe {
        static run(iterable, choose, transform, report) {
          ${initial ?? 'let result = null;'}
          try { for (const item of iterable) { ${body} } }
          catch (error) { report(error); return ${observed}; }
          return result;
        }
      }`;
      const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).Probe.run;
      const input = join(root, `${name}-${observed}.js`);
      writeFileSync(input, source);
      for (const level of [0, 1, 2]) {
        const label = `${name}-${observed}-O${level}`;
        const output = join(root, label);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, output, '--value-source']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = manifest.records.find(entry => entry.source_status !== 2);
        if (record.source_complete) {
          const {Probe} = await import(pathToFileURL(join(output, record.source)));
          const failures = [null, 'acquire', 'read next', 'next 0', 'next 1',
            'done 1', 'value 2', 'transform 1', 'read return', 'close'];
          if (initial) failures.push('choose null', 'transform null', 'transform 0');
          for (const initialize of initial ? [false, true] : [false])
            for (const selected of [-1, 1, 2])
              for (const failure of failures) {
                assert.deepEqual(trace(Probe.run, selected, failure, initialize),
                  trace(expected, selected, failure, initialize), label);
                if (initial) ++stableComparisons;
              }
        } else {
          assert.ok(!initial, `${label} ${JSON.stringify(record.source_failure)}`);
          // A retained value must get past copy planning. If native exception
          // staging still refuses, report the original unplaced throw edge.
          assert.ok(readsSavedValue, `${label} ${JSON.stringify(record.source_failure)}`);
          const {method, tree} = record.source_failure;
          assert.ok(tree?.census && Number.isInteger(tree.location.edge),
            `${label} ${JSON.stringify(record.source_failure)}`);
          const instructions = execFileSync(semantic, [abc, String(method), '--instructions'], {encoding: 'utf8'})
            .trim().split('\n').map(line => JSON.parse(line));
          const instruction = instructions.find(item => item.pc === tree.location.pc);
          assert.ok(instruction?.exception_edge, `${label} ${JSON.stringify(tree.location)}`);
          // getiterator's snapshot already has a physical Before owner.
          const getIterator = 0x67;
          assert.notEqual(instruction.opcode, getIterator, label);
        }
      }
    }
  }
  console.log(`${stableComparisons} comparisons of stable bindings across native close`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
