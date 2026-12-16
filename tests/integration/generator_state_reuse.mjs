// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixture] = process.argv.slice(2);
const temp = mkdtempSync(join(tmpdir(), 'abcd-generator-state-reuse-'));
try {
  const load = code => import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
  const original = await load(readFileSync(join(fixture, 'reuse.js')));
  const recover = (abc, name) => {
    const out = join(temp, name);
    const result = spawnSync(structure, [abc, out, '--workers', '8', '--debug-artifacts'],
      {encoding: 'utf8', timeout: 10_000});
    assert.equal(result.status, 0, result.stderr);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const sources = records.filter(record => record.source_status !== 2);
    assert.equal(sources.length, 1);
    return {record: sources[0], out};
  };
  const drive = (module, flag, values, plan) => {
    const generator = module.run(flag, values);
    return plan.map(method => {
      try {
        return generator[method]('request');
      } catch (error) {
        return error instanceof Error ? {type: error.name, message: error.message} : {value: error};
      }
    });
  };
  const plans = [['next', 'next', 'next', 'next'], ['next', 'throw', 'next'],
    ['next', 'return', 'next'], ['return', 'next'], ['throw', 'next']];
  for (const opt of [0, 1, 2]) {
    const {record, out} = recover(join(fixture, `reuse-o${opt}.abc`), `o${opt}`);
    assert.equal(record.source_status, 0, JSON.stringify(record));
    const recovered = await load(readFileSync(join(out, record.source)));
    for (const flag of [false, true])
      for (const values of [[], [0, null, 7]])
        for (const plan of plans)
          assert.deepEqual(drive(recovered, flag, values, plan), drive(original, flag, values, plan));
  }

  // In O2 the constructor argument briefly occupies the original state slot.
  // Move the preceding store to a different slot so the old state would
  // instead be passed to the constructor. The valid container must be refused.
  const image = readFileSync(join(fixture, 'reuse-o2.abc'));
  const pattern = Buffer.from([97, 2, 68, 23, 68, 40, 8, 4, 2, 7]);
  const at = image.indexOf(pattern);
  assert.ok(at >= 0);
  assert.equal(image.indexOf(pattern, at + 1), -1);
  image[at + 1] = 4;
  const checksumStart = 12, checksumOffset = 8;
  let a = 1, b = 0;
  for (const byte of image.subarray(checksumStart)) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  image.writeUInt32LE(((b << 16) | a) >>> 0, checksumOffset);
  const changed = join(temp, 'observed-state.abc');
  writeFileSync(changed, image);
  const {record} = recover(changed, 'observed-state');
  assert.equal(record.source_status, 3, JSON.stringify(record));
  assert.ok(record.source_failure.causes.some(cause =>
    cause.domain === 'abcd::source::GeneratorCompletionCheck' && cause.value === 8), JSON.stringify(record));
} finally {
  rmSync(temp, {recursive: true, force: true});
}
