// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixture] = process.argv.slice(2);
const temp = mkdtempSync(join(tmpdir(), 'abcd-generator-entry-constants-'));
try {
  const load = code => import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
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
  const drive = (module, kind, plan) => {
    const trace = [];
    const rejected = new Error('getter');
    const input = new Proxy(kind === 'empty' ? [] : [19, 4, 37], {
      get(target, key) {
        trace.push(['get', key]);
        if ((kind === 'length-error' && key === 'length') || (kind === 'index-error' && key === '1'))
          throw rejected;
        return target[key];
      },
    });
    const observed = value => value === rejected ? 'original getter error' : value;
    const generator = module.run(input, error => trace.push(['catch', observed(error)]));
    const steps = plan.map(method => {
      try {
        const result = generator[method]('request');
        return [result.done, observed(result.value)];
      } catch (error) {
        return {throw: observed(error)};
      }
    });
    return {trace, steps};
  };
  const plans = [
    ['next', 'next', 'next', 'next'],
    ['next', 'throw', 'next'],
    ['next', 'return', 'next'],
    ['throw', 'next'],
    ['return', 'next'],
    ['next', 'next', 'next', 'return'],
  ];
  for (const name of ['offset', 'offset_catch']) {
    const original = await load(readFileSync(join(fixture, `${name}.js`)));
    for (const level of [0, 1, 2]) {
      const stem = `${name}-o${level}`;
      const {record, out} = recover(join(fixture, `${stem}.abc`), stem);
      assert.equal(record.source_status, 0, JSON.stringify(record));
      const recovered = await load(readFileSync(join(out, record.source)));
      for (const kind of ['normal', 'empty', 'length-error', 'index-error'])
        for (const plan of plans)
          assert.deepEqual(drive(recovered, kind, plan), drive(original, kind, plan), `${stem}: ${kind}`);
    }
  }
  // Keep the mode tests intact but read the VM resume mode, instead of
  // the shared integer, in the source subscript. Only the genuine integer
  // definition is recoverable.
  const image = readFileSync(join(fixture, 'offset-o2.abc'));
  const pattern = Buffer.from([96, 5, 10, 5, 3, 55, 6, 10]);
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
  const changed = join(temp, 'observed-mode.abc');
  writeFileSync(changed, image);
  const {record} = recover(changed, 'observed-mode');
  assert.equal(record.source_status, 3, JSON.stringify(record));
  assert.equal(record.source_failure.reason, 'tree_stage');
  assert.ok(record.source_failure.causes.some(cause =>
    cause.domain === 'abcd::source::GeneratorCompletionCheck' && cause.value === 8), JSON.stringify(record));
} finally {
  rmSync(temp, {recursive: true, force: true});
}
