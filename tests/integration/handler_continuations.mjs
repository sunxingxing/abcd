// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-handler-continuations-'));
const single = 'if (path) input.bypass(error); else INNER return input.finish(error);';
const multiple = `if (path === 1) input.bypass(error);
  else if (path === 2) input.other(error);
  else INNER
  return input.finish(error);`;
const nestedTail = `if (path) input.bypass(error); else INNER
  try { return STEP input.finish(error); } catch (tail) { return input.early(tail); }`;
const loop = `for (const item of input.items) {
  if (path) input.bypass(error); else INNER
  input.step(item);
}
return input.finish(error);`;
const inner = 'try { return STEP input.inner(error); } catch (inner) { input.caught(inner); }';
const cases = [
  ['retry', '', '', ''],
  ['sync', '', '', single],
  ['async', 'async ', 'await ', multiple],
  ['generator', '', 'yield ', single],
  ['nested-tail', 'async ', 'await ', nestedTail],
  ['sync-loop', '', '', loop],
  ['async-loop', 'async ', 'await ', loop],
];

async function observe(run, path, fault, kind) {
  const events = [];
  const errors = {outer: new Error('outer'), inner: new Error('inner'), tail: new Error('tail')};
  const seen = error => Object.keys(errors).find(name => errors[name] === error);
  const input = {
    read(previous) {
      if (kind === 'retry') {
        events.push(['read', previous]);
        if (events.length === path + 1 && fault.read === 'throw') throw errors.outer;
        return previous + 1;
      }
      return invoke(this, 'read', 'outer', 8);
    },
    inner(error) { return invoke(this, 'inner', 'inner', 15, error); },
    caught(error) { return invoke(this, 'caught', 'tail', 17, error); },
    bypass(error) { return invoke(this, 'bypass', 'tail', 19, error); },
    other(error) { return invoke(this, 'other', 'tail', 20, error); },
    finish(error) { return invoke(this, 'finish', 'tail', 23, error); },
    early(error) { return invoke(this, 'early', 'tail', 31, error); },
    step(item) {
      assert.equal(this, input);
      events.push(['step', item]);
      if (fault.step === 'throw') throw errors.tail;
    },
    items: {
      [Symbol.iterator]() {
        events.push(['iterator']);
        let next = 0;
        return {
          next() { events.push(['next', next]); return next < 2 ? {value: ++next} : {done: true}; },
          return() { events.push(['close']); return {done: true}; },
        };
      },
    },
  };
  function invoke(receiver, name, errorName, value, error) {
    assert.equal(receiver, input);
    events.push([name, seen(error)]);
    if (fault[name] === 'throw') throw errors[errorName];
    if (fault[name] === 'reject') return Promise.reject(errors[errorName]);
    return value;
  }
  try {
    let value = run(input, path);
    if (kind === 'generator') {
      const generator = value;
      let next = generator.next();
      while (!next.done) {
        events.push(['yield', next.value]);
        if (fault.resume === next.value) next = generator.throw(next.value === 8 ? errors.outer : errors.inner);
        else if (fault.stop === next.value) next = generator.return(91);
        else next = generator.next(next.value + 10);
      }
      value = next.value;
    }
    return {events, value: await value};
  } catch (error) {
    const identity = seen(error);
    if (!identity) throw error;
    return {events, thrown: identity};
  }
}

try {
  let comparisons = 0;
  for (const [kind, prefix, step, body] of cases) {
    const expression = body.replace('INNER', `{ ${inner} }`).replaceAll('STEP ', step);
    const code = kind === 'retry' ? `export function run(input, path) {
      let current = path;
      let rounds = 0;
      do {
        try { current = input.read(current); } catch (error) { return current; }
        ++rounds;
      } while (current !== path && rounds < 3);
      return current;
    }` : `export ${prefix}function${kind === 'generator' ? '*' : ''} run(input, path) {
      try { return ${step}input.read(); } catch (error) { ${expression} }
    }`;
    const source = join(root, kind + '.js');
    writeFileSync(source, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    // O0 generators reach a separate completion-protocol refusal.
    for (const level of kind === 'generator' ? [1, 2] : [0, 1, 2]) {
      const output = join(root, `${kind}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const entries = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = entries.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      if (record.source.endsWith('.ets'))
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
          `--opt-level=${level}`, `--output=${output}-roundtrip.abc`, emitted]);
      // These fixtures use a JS subset even when ArkTS is selected for the
      // iterator contract. Execute the unmodified source text in Node.
      const {run} = await import('data:text/javascript,' +
        encodeURIComponent(readFileSync(emitted, 'utf8') + '\n// ' + output));
      const faults = [{}, {read: 'throw'}, {read: 'throw', inner: 'throw'}];
      for (const site of ['caught', 'bypass', 'other', 'finish', 'early', 'step'])
        faults.push({read: 'throw', inner: 'throw', [site]: 'throw'});
      if (prefix) faults.push({read: 'reject'}, {read: 'reject', inner: 'reject'},
        {read: 'reject', inner: 'reject', finish: 'reject'});
      if (kind === 'generator') faults.push({resume: 8}, {read: 'throw', resume: 15}, {stop: 8},
        {read: 'throw', stop: 15});
      for (const path of [0, 1, 2]) for (const fault of faults) {
        assert.deepEqual(await observe(run, path, fault, kind), await observe(original, path, fault, kind),
          `${output} path=${path} fault=${JSON.stringify(fault)}`);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} shared catch continuation comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
