// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const first = 'kind === kinds.A ? 255 : kind === kinds.B ? 20 : 0';
const array = `[43, 22, 1, 1, ${first}, 9, 1, kind === kinds.C ? 0 : 1]`;
const observed = `const command = ${array}; log("command " + JSON.stringify(command)); return send(command, info);`;
const saved = `const first = ${first}; return send(${array.replace(first, 'first')}, info);`;
const effectful = `const fallback = kinds.Fallback; return send(${array.replace(
  '9, 1, kind === kinds.C ? 0 : 1', '9, fallback, kind === kinds.C ? 0 : fallback')}, info);`;
const cases = {
  observedAsync: [true, observed],
  observedSync: [false, observed],
  direct: [false, `return send(${array}, info);`],
  saved: [false, saved],
  effectful: [false, effectful],
};

function fixture(async, body) {
  return `export ${async ? 'async ' : ''}function run(kind, kinds, log, send, info) {
    try { ${body} } catch (error) { log("failed " + error.code); }
  }`;
}

async function observe(run, kind, fault) {
  const events = [], marker = {get code() { events.push('error code'); return 'marker'; }}, info = {};
  const at = (name, value) => {
    events.push(name);
    if (fault === name) throw marker;
    return value;
  };
  const kinds = {
    get A() { return at('first kind', 1); },
    get B() { return at('second kind', 2); },
    get C() { return at('last kind', 3); },
    get Fallback() { return at('fallback getter', 31); },
  };
  const result = await run(kind, kinds, text => {
    at(text.startsWith('command ') ? 'log command' : 'log error');
    events.push(text);
  }, (command, actualInfo) => {
    at('send');
    assert.equal(actualInfo, info);
    return command;
  }, info);
  return {events, result};
}

const directory = mkdtempSync(join(process.cwd(), 'abcd-phased-forwarded-immediate-'));
let compared = 0;
try {
  const {run: original} = await asModule(fixture(false, observed));
  const {run: swapped} = await asModule(fixture(false, observed.replace('kinds.C ? 0 : 1', 'kinds.C ? 1 : 0')));
  assert.notDeepEqual(await observe(original, 3), await observe(swapped, 3));
  const {run: stored} = await asModule(fixture(false, effectful));
  const {run: repeated} = await asModule(fixture(false, effectful.replace('? 0 : fallback', '? 0 : kinds.Fallback')));
  assert.notDeepEqual(await observe(stored, 0), await observe(repeated, 0));
  for (const [name, [async, body]] of Object.entries(cases)) {
    const text = fixture(async, body);
    const {run} = await asModule(text);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name} O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await asModule(readFileSync(join(output, record.source)));
      for (const kind of [0, 1, 2, 3]) {
        for (const fault of [undefined, 'first kind', 'second kind', 'last kind', 'fallback getter', 'log command', 'send']) {
          assert.deepEqual(await observe(recovered, kind, fault), await observe(run, kind, fault),
            `${name} O${opt} ${kind} ${fault}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} forwarded immediate behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
