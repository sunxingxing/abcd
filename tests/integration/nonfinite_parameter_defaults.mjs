// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const fixtures = [
  {
    name: 'method',
    source: `export class Probe {
      static clamp(value, low = -1e309, high = 1e309) {
        return Math.min(high, Math.max(low, value));
      }
    }`,
    callable: module => module.Probe.clamp,
    inputs: [[], [NaN], [-Infinity], [Infinity], [-0], [15, 20], [15, undefined, 10],
      [10, null, false], [5, 1, 4], [-5, -6, 10]],
  },
  {
    name: 'shadowed',
    source: `export function probe(Infinity, NaN, large = 1e309, invalid = 0 / 0, zero = -0) {
      return [Infinity, NaN, large, invalid, zero];
    }`,
    callable: module => module.probe,
    inputs: [[], [2, 3], [null, false, 0], [0, -0, undefined, 4],
      ['first', 'second', 3, undefined, 0], [undefined, undefined, null, NaN, 0]],
  },
  {
    name: 'literal',
    source: 'export function probe(value = 1e309) { return value; }',
    callable: module => module.probe,
    inputs: [[], [undefined], [null], [-0], [NaN], [false], [42]],
  },
];

const root = mkdtempSync(join(tmpdir(), 'abcd-nonfinite-defaults-'));
let compared = 0;
try {
  for (const {name, source, callable, inputs} of fixtures) {
    const input = join(root, `${name}.js`);
    writeFileSync(input, source);
    const expected = callable(await import('data:text/javascript,' + encodeURIComponent(source)));
    for (const optimization of [0, 1, 2]) {
      const output = join(root, `${name}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = callable(await import(pathToFileURL(join(output, record.source))));
      assert.equal(actual.length, expected.length);
      for (const args of inputs) {
        assert.deepEqual(actual(...args), expected(...args), `${name}/O${optimization}`);
        ++compared;
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`${compared} non-finite parameter comparisons`);
