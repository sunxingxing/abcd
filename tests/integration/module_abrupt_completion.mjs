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
  conditional: 'export const before = select() ? mark("early") : await pause();',
  suspend: 'export let before = await pause(); mark("after");',
  resume: 'export let before = mark("start"); await pause(); before = mark("after");',
  namespace: `import * as dep from "./dependency.mjs";
    export let before = await dep.pause(); mark("after");`,
  handled: `export let before = mark("start");
    try { before = await pause(); } catch (error) { before = mark("caught"); }`,
  twice: 'export let before = await pause(); await pause(); mark("after");',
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
  const pause = () => {
    trace.push('pause');
    return Promise.resolve().then(() => {
      trace.push('settle');
      if (branch) throw first;
      return 19;
    });
  };
  const context = vm.createContext({first, second, pause, select: () => branch, mark(label) {
    trace.push(label);
    if (label === failingEffect) throw effect;
    return label.length;
  }});
  const module = new vm.SourceTextModule(source, {context});
  await module.link(name => {
    assert.equal(name, './dependency.mjs');
    return new vm.SourceTextModule('export const pause = globalThis.pause;', {context});
  });
  let outcome = 'success';
  try {
    const pending = module.evaluate();
    try {
      trace.push(['evaluate returned', module.namespace.before]);
    } catch (error) {
      assert.equal(error.name, 'ReferenceError');
      trace.push(['evaluate returned', 'TDZ']);
    }
    await pending;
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
  for (const [name, original] of Object.entries(cases)) for (const opt of [0, 1, 2]) {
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
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
      `--opt-level=${opt}`, `--output=${abc}.rebuilt`, join(out, record.source)]);
    for (const branch of [false, true]) {
      const {trace} = await observe(original, branch);
      for (const effect of [null, ...trace.filter(item => typeof item === 'string')]) {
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
