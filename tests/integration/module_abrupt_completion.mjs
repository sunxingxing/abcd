// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [structure, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'abcd-module-abrupt-'));

const cases = {
  direct: 'export let before = mark("before"); throw first;',
  branch: `export let before = mark("before");
           if (select()) { mark("then"); throw first; }
           else { mark("else"); throw second; }`,
  cleanup: `export let before = mark("before");
            try { mark("try"); throw first; } finally { mark("finally"); }`,
  mixed: `export let before = mark("before");
          if (select()) throw first;
          mark("finish");`,
  normal: `export let before = mark("before");
           if (select()) mark("then"); else mark("else");
           export function f(value) { if (value) return 1; return 2; }`,
};

async function observe(source, branch, failingEffect) {
  const trace = [];
  const first = {}, second = {}, effect = {};
  const context = vm.createContext({first, second, select: () => branch, mark(label) {
    trace.push(label);
    if (label === failingEffect) throw effect;
    return label.length;
  }});
  const module = new vm.SourceTextModule(source, {context});
  await module.link(() => { throw Error('unexpected import'); });
  let outcome = 'success';
  try {
    await module.evaluate();
  } catch (failure) {
    assert.ok([first, second, effect].includes(failure), String(failure));
    outcome = failure === first ? 'first' : failure === second ? 'second' : 'effect';
  }
  let before;
  try {
    before = module.namespace.before;
  } catch (error) {
    assert.equal(error.name, 'ReferenceError');
    before = 'TDZ';
  }
  const results = 'f' in module.namespace ? [module.namespace.f(false), module.namespace.f(true)] : [];
  return {outcome, trace, before, results};
}

try {
  let comparisons = 0;
  for (const [name, original] of Object.entries(cases)) for (const opt of [0, 2]) {
    const tag = `${name}-O${opt}`;
    const path = join(dir, `${tag}.js`);
    const abc = join(dir, `${tag}.abc`);
    const out = join(dir, tag);
    writeFileSync(path, original);
    execFileSync(compiler, ['--module', '--merge-abc', '--record-name=abrupt', '--target-api-version=17',
      `--opt-level=${opt}`, `--output=${abc}`, path]);
    execFileSync(structure, [abc, out, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(r => r.planned_source?.split('/').at(-1) === 'abrupt.mjs');
    assert.equal(record?.source_complete, true, `${tag}: ${JSON.stringify(records)}`);
    const source = readFileSync(join(out, record.source), 'utf8');
    for (const branch of [false, true]) {
      const {trace} = await observe(original, branch);
      for (const effect of [null, ...trace]) {
        assert.deepEqual(await observe(source, branch, effect), await observe(original, branch, effect),
          `${tag}/${branch}/${effect}`);
        ++comparisons;
      }
    }
  }
  console.log(`Module completion: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(dir, {recursive: true, force: true});
}
