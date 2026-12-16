// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, writeFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, semantic, fixtures] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-phase-reachability-'));
const run = (tool, args) => {
  const result = spawnSync(tool, args, {encoding: 'utf8'});
  assert.equal(result.status, 0, result.stderr); return result.stdout;
};
const load = async (name, text) => {
  const path = join(root, name + '.mjs'); writeFileSync(path, text);
  return import(pathToFileURL(path).href);
};
function observations(module) {
  const results = [];
  for (const name of ['caught', 'finalized']) {
    for (const failure of ['none', 'lookup', 'call', 'recover', 'finish']) {
      const log = [], raised = {tag: failure};
      const input = {
        get run() {
          log.push('lookup'); if (failure === 'lookup') throw raised;
          return function () { log.push(['run', this === input]); if (failure === 'call' || failure === 'recover') throw raised; return 73; };
        },
        recover(error) { log.push(['recover', this === input, error === raised]); if (failure === 'recover') throw raised; return 29; },
        finish() { log.push(['finish', this === input]); if (failure === 'finish') throw raised; },
      };
      let completion;
      try { completion = ['return', module[name](input)]; }
      catch (error) { completion = ['throw', error === raised]; }
      results.push([name, failure, completion, log]);
    }
  }
  return results;
}
async function compare(binary) {
  const abc = join(fixtures, binary), out = join(root, binary);
  run(structure, [abc, out, '--workers','8','--value-source', '--language-source']);
  const record = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
  assert.equal(record.source_status, 0, JSON.stringify(record));
  const text = readFileSync(join(out, record.source), 'utf8');
  const metadata = JSON.parse(readFileSync(join(out, record.metadata)));
  const caught = metadata.methods.find(m => m.runtime_name === 'caught');
  const instructions = run(semantic, [abc, String(caught.entity), '--instructions']).trim().split('\n').map(JSON.parse).filter(r => 'pc' in r);
  // O0 retains a dead jump after RETURN. O1 removes it while preserving
  // the handler for both the property lookup and the receiver call.
  const returned = instructions.findIndex(row => row.opcode === 0x64);
  assert.ok(returned >= 0);
  const deadJump = binary === 'reachability.abc';
  assert.equal(instructions[returned + 1]?.opcode === 0x4d, deadJump);
  const handler = instructions[returned + (deadJump ? 2 : 1)];
  assert.ok(handler);
  for (const opcode of [0x42, 0x2d]) {
    const operation = instructions.slice(0, returned).find(row => row.opcode === opcode);
    assert.equal(operation?.exception_edge?.handler_pc, handler.pc);
  }
  const original = await load(binary+'-original', readFileSync(join(fixtures, 'reachability.ts'), 'utf8'));
  const expected = observations(original);
  assert.deepEqual(observations(await load(binary+'-recovered', text)), expected);
  const noCatch = text.replace(/return (\b[A-Za-z_]\w*)\.recover\((\b[A-Za-z_]\w*)\);/, 'throw $2;');
  assert.notEqual(noCatch, text);
  assert.notDeepEqual(observations(await load(binary+'-lost-handler', noCatch)), expected);
  const twice = text.replace(/(\b[A-Za-z_]\w*)\.finish\(\);/g, '$1.finish(); $1.finish();');
  assert.notEqual(twice, text);
  assert.notDeepEqual(observations(await load(binary+'-duplicate-cleanup', twice)), expected);
}
try {
  for (const binary of ['reachability.abc','reachability-O1.abc']) await compare(binary);
} finally { rmSync(root, {recursive: true, force: true}); }
