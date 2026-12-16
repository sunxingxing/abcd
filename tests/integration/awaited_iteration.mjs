// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [engine, fixtures] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-awaited-iteration-'));
const load = buffer => import(`data:text/javascript;base64,${buffer.toString('base64')}`);

function iterable(log, scenario) {
  let index = 0;
  const iterator = {
    get next() {
      log.push('next getter');
      return function () {
        assert.equal(this, iterator);
        log.push('next');
        if (scenario === 'next rejection') return Promise.reject('next failure');
        if (scenario === 'next primitive') return 1;
        const current = ++index;
        return {
          get done() { log.push('done'); return current > 2; },
          get value() { log.push('value'); return scenario === 'sync' ? Promise.resolve(current) : current; },
        };
      };
    },
    get return() {
      log.push('return getter');
      if (scenario === 'return getter error') throw 'close getter failure';
      if (scenario === 'no return') return undefined;
      return function () {
        assert.equal(this, iterator);
        log.push('return');
        if (scenario === 'return call error') throw 'close call failure';
        if (scenario === 'return primitive') return 1;
        return {then(resolve, reject) {
          log.push('await return');
          if (scenario === 'return rejection') reject('close failure');
          else resolve({done: true});
        }};
      };
    },
  };
  const input = {
    get [Symbol.asyncIterator]() {
      log.push('async getter');
      if (scenario === 'sync') return undefined;
      return function () { assert.equal(this, input); return iterator; };
    },
    [Symbol.iterator]() { assert.equal(this, input); log.push('sync factory'); return iterator; },
  };
  return input;
}

async function observe(module, name, scenario, stop, throws) {
  const log = [];
  const items = iterable(log, scenario);
  const use = value => {
    log.push(['body', value]);
    if (throws) throw 'body failure';
    return value === stop;
  };
  const recover = error => log.push(['catch', error instanceof TypeError ? 'TypeError' : error]);
  try {
    const hooks = {
      consume: () => module.consume(items, use),
      early: () => module.early(items, use, stop),
      caught: () => module.caught(items, use, recover),
      mixed: () => module.mixed([42], items, (outer, value) => { log.push(['outer', outer]); return use(value); }),
    };
    return [log, 'return', await hooks[name]()];
  } catch (error) {
    return [log, 'throw', error instanceof TypeError ? 'TypeError' : error];
  }
}

try {
  const manifest = JSON.parse(readFileSync(join(fixtures, 'manifest.json')));
  for (const [name, digest] of Object.entries(manifest.hashes)) {
    assert.equal(createHash('sha256').update(readFileSync(join(fixtures, name))).digest('hex'), digest, name);
  }
  const original = await load(readFileSync(join(fixtures, 'loops.js')));
  let count = 0;
  for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
    const variant = `api${api}-o${opt}`;
    const output = join(directory, variant);
    execFileSync(engine, [join(fixtures, `${variant}.abc`), output, '--value-source']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const source = readFileSync(join(output, record.source));
    assert.equal(source.toString().match(/\bfor await \(/g)?.length, 4);
    const emitted = await load(source);
    for (const name of ['consume', 'early', 'caught', 'mixed']) {
      for (const scenario of ['normal', 'sync', 'no return', 'next rejection', 'next primitive',
        'return getter error', 'return call error', 'return rejection', 'return primitive']) {
        for (const stop of [undefined, 1, 2]) for (const throws of [false, true]) {
          const args = [name, scenario, stop, throws];
          assert.deepEqual(await observe(emitted, ...args), await observe(original, ...args),
            `${variant} ${args.join(' ')}`);
          count++;
        }
      }
    }
  }
  console.log(`${count} async iteration source behavior comparisons`);
} finally {
  rmSync(directory, { recursive: true, force: true });
}
