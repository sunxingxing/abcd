// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [structure, semantic, compiler, isaHeader] = process.argv.slice(2);
const opcodes = readFileSync(isaHeader, 'utf8');
const encodings = names => new Set(names.map(name => {
  const encoding = opcodes.match(new RegExp(`\\b${name} = (\\d+)`));
  assert.ok(encoding, name);
  return Number(encoding[1]);
}));
const moduleStores = encodings(['kSTMODULEVAR_IMM8', 'kWIDE_STMODULEVAR_PREF_IMM16']);
const globalLoads = encodings(['kTRYLDGLOBALBYNAME_IMM8_ID16', 'kTRYLDGLOBALBYNAME_IMM16_ID16']);

const fixtures = {
  ambientStraight: 'declare const Extra: number;',
  ambientPhased: 'declare class Extra { member: number; }',
  namedType: 'type Extra = { member: number };',
  initializedUndefined: 'let Extra = undefined;',
};

function compile(path, abc, api, level) {
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
    `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, path]);
}

function inspect(abc, output) {
  execFileSync(structure, [abc, output, '--value-source']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = manifest.records.find(record => record.source_status !== 2);
  const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
  const exports = metadata.module.local_exports;
  const stores = [];
  let globalReads = 0;
  for (const method of metadata.methods) {
    const instructions = execFileSync(semantic, [abc, String(method.entity), '--instructions'], { encoding: 'utf8' });
    for (const line of instructions.trim().split('\n')) {
      const instruction = JSON.parse(line);
      if (globalLoads.has(instruction.opcode)) ++globalReads;
      if (!moduleStores.has(instruction.opcode)) continue;
      const entry = exports.find(entry => entry.local_slot === instruction.operands[0].bits);
      assert.ok(entry, `unmapped module store in ${method.entity}`);
      stores.push(entry.local);
    }
  }
  return { record, exports: exports.map(({local, exported}) => [local, exported]).sort(), stores, globalReads };
}

const work = mkdtempSync(join(tmpdir(), 'abcd-ambient-export-'));
try {
  let cases = 0;
  let roundTrips = 0;
  for (const [name, declaration] of Object.entries(fixtures)) {
    const initialized = name === 'initializedUndefined';
    const file = join(work, name + '.ts');
    const exception = name === 'ambientPhased' ? 'try { value += 2; } catch (error) { value = error; }' : '';
    const read = name === 'ambientStraight' ? 'export function read() { return Extra; }' : '';
    writeFileSync(file, `${declaration}\nexport { Extra as Public, Extra as Alternate };\nexport let value = 1;\n${exception}\n${read}\n`);
    for (const api of [12, 14, 18]) for (const level of [0, 1, 2]) {
      const prefix = join(work, `${name}-${api}-${level}`);
      compile(file, prefix + '.abc', api, level);
      const original = inspect(prefix + '.abc', prefix);
      assert.equal(original.record.source_status, 0, JSON.stringify(original.record));
      const emitted = join(prefix, original.record.source);
      const text = readFileSync(emitted, 'utf8');
      if (initialized) {
        assert.ok(original.record.source.endsWith('.mjs'));
        assert.ok(original.stores.includes('Extra'));
        assert.ok(!text.includes('declare let'));
        const module = await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
        assert.deepEqual(Object.keys(module), ['Alternate', 'Public', 'value']);
        assert.equal(module.Alternate, undefined);
        assert.equal(module.Public, undefined);
        assert.equal(module.value, 1);
      } else {
        assert.equal(original.record.source_language, 'arkts');
        // A type export can survive wire metadata after the compiler erased
        // its declaration. Compare the slot ABI in the ABC, independently of
        // what the SDK intended when compiling the original TypeScript.
        const unwritten = [...new Set(original.exports.map(([local]) => local))]
          .filter(local => !original.stores.includes(local));
        assert.equal(unwritten.length, 1);
        if (name !== 'namedType') assert.deepEqual(unwritten, ['Extra']);
        assert.ok(text.includes(`declare let ${unwritten[0]}: unknown;`));
        compile(emitted, prefix + '-emitted.abc', api, level);
        const rebuilt = inspect(prefix + '-emitted.abc', prefix + '-emitted');
        assert.deepEqual(rebuilt.exports, original.exports);
        assert.deepEqual(rebuilt.stores, original.stores);
        if (read) assert.equal(original.globalReads, 1);
        assert.equal(rebuilt.globalReads, original.globalReads);
        ++roundTrips;
      }
      if (name !== 'namedType') assert.ok(original.stores.includes('value'));
      ++cases;
    }
  }
  console.log(JSON.stringify({ cases, roundTrips }));
} finally {
  rmSync(work, { recursive: true, force: true });
}
