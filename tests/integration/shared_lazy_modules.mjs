// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {sourceBody} from './source_header.mjs';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'shared-lazy-modules-'));
const cases = [
  {
    source: `"use shared";
import { eager } from "./eager";
import lazy { value } from "./named";
export function read() { return eager() + value; }
`,
    lazy: /^import lazy \{ value \} from "\.\/named";$/m,
    flags: [0, 1],
  },
  {
    source: `"use shared";
import lazy lookup from "./named";
export class Reader {
  constructor() { "use sendable"; }
  read() { return lookup(); }
}
`,
    lazy: /^import lazy lookup from "\.\/named";$/m,
    flags: [1],
  },
  {
    source: `"use shared";
import lazy { value } from "./named";
export const first = value;
`,
    lazy: /^import lazy \{ value \} from "\.\/named";$/m,
    flags: [1],
  },
];

function compile(source, label, opt) {
  const abc = join(work, `${label}.abc`);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
    `--opt-level=${opt}`, '--record-name=source', `--output=${abc}`, source]);
  return abc;
}

function exported(abc, label) {
  const output = join(work, label);
  execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record?.source_complete, JSON.stringify(record?.source_failure ?? record?.source_causes));
  assert.equal(record.source_language, 'arkts');
  const metadata = JSON.parse(readFileSync(join(output, record.metadata)));
  assert.equal(metadata.record_fields.find(field => field.name === 'isSharedModule')?.value.bits, 1);
  const offset = metadata.record_fields.find(field => field.name === 'moduleRequestPhaseIdx')?.value.bits;
  assert.ok(offset);
  const bytes = readFileSync(abc);
  const count = metadata.module.requests.length;
  assert.equal(bytes.readUInt32LE(offset), count);
  const flags = Array.from(bytes.subarray(offset + 4, offset + 4 + count));
  return {path: join(output, record.source), flags, module: metadata.module};
}

try {
  for (const [index, fixture] of cases.entries()) {
    const input = join(work, `fixture-${index}.ts`);
    writeFileSync(input, fixture.source);
    for (const opt of [0, 1, 2]) {
      const label = `case-${index}-O${opt}`;
      const first = exported(compile(input, label, opt), label);
      const text = readFileSync(first.path, 'utf8');
      assert.match(sourceBody(text), /^"use shared";/);
      assert.match(text, fixture.lazy);
      assert.deepEqual(first.flags, fixture.flags);
      const rebuiltLabel = `${label}-rebuilt`;
      const rebuilt = exported(compile(first.path, rebuiltLabel, opt), rebuiltLabel);
      assert.deepEqual(rebuilt.flags, first.flags);
      assert.deepEqual(rebuilt.module, first.module);
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
