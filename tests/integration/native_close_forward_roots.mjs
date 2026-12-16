// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-native-close-roots-'));
const chooseCase = arm => `if (choose(${arm})) {
  try { return visit(input); } catch (error) { visit(error); }
}`;
const shell = (body, start = chooseCase(0)) => `switch (input.kind) {
  case kinds.a: ${start}
  case kinds.b: ${chooseCase(1)}
  case kinds.c: ${body}
  default: return visit(null);
}`;
const capture = 'for (const item of input.items) { visit(() => item); }';
const fixtures = [
  ['plain', shell('for (const item of input.items) { visit(item); }')],
  ['capture', shell(capture)],
  ['outer-catch', `try { ${shell(capture)} } catch (error) { return visit(error); }`],
  ['two-loops', shell(capture, `${capture} if (choose(0)) return visit(input);`)],
  ['continue', shell('for (const item of input.items) { if (choose(item)) continue; visit(() => item); }')],
  ['break', shell('for (const item of input.items) { visit(item); if (choose(item)) break; }')],
  ['return', shell('for (const item of input.items) { visit(item); if (choose(item)) return item; }')],
  ['body-catch', shell(`for (const item of input.items) {
    try { visit(() => item); } catch (error) { visit(error); }
  }`)],
  ['nested', shell(`for (const item of input.items) {
    for (const inner of input.inner) { visit(() => [item, inner]); }
  }`)],
];

function observe(run, kind, flags, length, faults) {
  const trace = [], reads = [];
  const errors = new Map(faults.map(label => [label, new Error(label)]));
  const event = label => {
    trace.push(label);
    if (errors.has(label)) throw errors.get(label);
  };
  const iterable = name => ({[Symbol.iterator]() {
    event(`acquire:${name}`);
    let i = 0;
    return {
      next() {
        event(`next:${name}:${i}`);
        return i < length ? {value: ++i, done: false} : {done: true};
      },
      get return() {
        event(`close-get:${name}`);
        return () => { event(`close-call:${name}`); return {}; };
      },
    };
  }});
  const input = {kind, items: iterable('main'), inner: iterable('inner')};
  const visit = value => {
    let label = String(value);
    if (value === input) label = 'input';
    if (typeof value === 'function') label = 'closure';
    for (const [name, error] of errors) if (value === error) label = `error:${name}`;
    event(`visit:${label}`);
    if (typeof value === 'function') reads.push(value);
    return label;
  };
  let completion;
  try { completion = {value: run(input, {a: 'a', b: 'b', c: 'c'},
    arm => { event(`choose:${arm}`); return (flags & (1 << arm)) !== 0; }, visit)}; }
  catch (thrown) {
    const matched = [...errors.entries()].find(([, error]) => error === thrown);
    if (!matched) throw thrown;
    completion = {thrown: matched[0]};
  }
  return {trace, completion, captures: reads.map(read => read())};
}

let comparisons = 0;
try {
  for (const [name, body] of fixtures) {
    const code = `export function run(input, kinds, choose, visit) { ${body} }`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const source = join(root, name + '.js');
    writeFileSync(source, code);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${name}-api${api}-O${level}`;
      const output = join(root, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record.source_complete, `${label} ${JSON.stringify(record.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const kind of ['a', 'b', 'c', 'other']) for (const flags of [0, 1, 2, 3]) for (const length of [0, 2]) {
        for (const faults of [[], ['visit:input'], ['visit:null'], ['visit:1'], ['visit:closure'],
          ['close-get:main'], ['close-call:main'],
          ['visit:closure', 'close-get:main'], ['visit:closure', 'close-call:main'],
          ['visit:closure', 'close-call:inner'], ['next:main:1']]) {
          assert.deepEqual(observe(run, kind, flags, length, faults), observe(original, kind, flags, length, faults),
            `${label} ${kind} ${flags} ${length} ${faults.join(',')}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} O0/O2 native exception-close comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
