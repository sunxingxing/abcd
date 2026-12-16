// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [engine, fixtures] = process.argv.slice(2);
const output = mkdtempSync(join(tmpdir(), 'abcd-captured-postfix-'));
const load = buffer => import(`data:text/javascript;base64,${buffer.toString('base64')}`);

function observe(instantiate, initial, representation, fault) {
  const marker = {};
  const log = [];
  const step = label => { log.push(label); if (fault === label) throw marker; };
  const value = representation === 'object' ? {valueOf() { step('convert'); return initial; }} :
    representation === 'bigint' ? BigInt(initial) : initial;
  const owner = {
    get accept() {
      step('accept getter');
      return function (argument, result) {
        assert.equal(this, owner);
        step('accept call');
        return [argument, result];
      };
    },
    get argument() {
      step('argument getter');
      return function (argument) {
        assert.equal(this, owner);
        step('argument call');
        if (fault === 'rebind accept') Object.defineProperty(owner, 'accept', {
          configurable: true, value(replacement, result) {
            assert.equal(this, owner);
            step('replacement');
            return [replacement, result];
          },
        });
        return argument;
      };
    },
  };
  const increment = instantiate(owner, value);
  for (const input of [1, 2, 3]) {
    try { log.push(increment(input)); }
    catch (error) { log.push(error === marker ? 'marker' : error.name); }
  }
  return log;
}

try {
  const manifest = JSON.parse(readFileSync(join(fixtures, 'manifest.json')));
  for (const [name, digest] of Object.entries(manifest.hashes)) {
    assert.equal(createHash('sha256').update(readFileSync(join(fixtures, name))).digest('hex'), digest, name);
  }
  const original = await load(readFileSync(join(fixtures, 'source.js')));
  let count = 0;
  for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
    const variant = `postfix-api${api}-o${opt}`;
    const target = join(output, variant);
    execFileSync(engine, [join(fixtures, `${variant}.abc`), target, '--value-source']);
    const record = JSON.parse(readFileSync(join(target, 'manifest.json'))).records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const emitted = await load(readFileSync(join(target, record.source)));
    for (const direction of ['increment', 'decrement']) for (const initial of [-1, 0, 1]) {
      for (const representation of ['number', 'bigint', 'object']) {
        for (const fault of ['', 'accept getter', 'argument getter', 'argument call',
          'convert', 'accept call', 'rebind accept']) {
          const args = [initial, representation, fault];
          assert.deepEqual(observe(emitted[direction], ...args), observe(original[direction], ...args),
            `${variant} ${direction} ${args.join(' ')}`);
          count++;
        }
      }
    }
  }
  console.log(`${count} captured postfix argument behavior comparisons`);
} finally {
  rmSync(output, { recursive: true, force: true });
}
