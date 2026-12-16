// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));

function fixture(callee, update = '++startIndex') {
  return `export function make(indexOfKey, keyOfIndex, count, startIndex, currentIndex, limit, cleanup, owner, member) {
    return function set(key) {
      const old = indexOfKey[key];
      ++currentIndex;
      keyOfIndex[currentIndex] = key;
      indexOfKey[key] = currentIndex;
      if (!old) {
        ++count;
        if (count <= limit) return;
        const result = keyOfIndex[startIndex];
        cleanup(result);
        return result;
      }
      delete keyOfIndex[old];
      if (old !== startIndex) return;
      while (!${callee}(keyOfIndex, ${update})) {}
    };
  }`;
}

function observe(factory, prior, limit, failAt) {
  const events = [];
  const fault = Symbol('abrupt completion');
  const step = (name, ...args) => {
    events.push([name, ...args]);
    if (name === failAt) throw fault;
  };
  const indexOfKey = new Proxy({item: prior}, {
    get(target, key) { step('get index', key); return Reflect.get(target, key); },
    set(target, key, value) { step('set index', key, value); return Reflect.set(target, key, value); },
  });
  const keyOfIndex = new Proxy({1: 'old', 3: 'next'}, {
    get(target, key) { step('get key', key); return Reflect.get(target, key); },
    set(target, key, value) { step('set key', key, value); return Reflect.set(target, key, value); },
    deleteProperty(target, key) { step('remove key', key); return Reflect.deleteProperty(target, key); },
    getOwnPropertyDescriptor(target, key) { step('has key', key); return Reflect.getOwnPropertyDescriptor(target, key); },
  });
  const checker = {get verify() {
    step('read checker');
    return function (object, key) {
      assert.equal(this, checker);
      assert.equal(object, keyOfIndex);
      step('call checker', key);
      return Object.hasOwn(object, key);
    };
  }};
  const owner = {get check() { step('read owner'); return checker; }};
  const member = {[Symbol.toPrimitive]() { step('convert member'); return 'verify'; }};
  const set = factory(indexOfKey, keyOfIndex, 1, 1, 3, limit,
    value => step('cleanup', value), owner, member);
  try { events.push(['return', set('item')]); }
  catch (error) {
    if (error !== fault) throw error;
    events.push(['throw', failAt]);
  }
  return events;
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-independent-assignment-'));
let compared = 0;
try {
  for (const [name, callee] of [
    ['named', 'Object.prototype.hasOwnProperty.call'],
    ['computed', 'owner.check[member]'],
  ]) {
    const source = fixture(callee);
    const {make: original} = await asModule(source);
    const {make: reordered} = await asModule(fixture(callee, 'startIndex++'));
    assert.notDeepEqual(observe(reordered, 1, 0), observe(original, 1, 0));
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name} O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {make: recovered} = await asModule(readFileSync(join(output, record.source)));
      for (const [prior, limit] of [[0, 0], [0, 5], [1, 0], [3, 0]]) {
        const events = observe(original, prior, limit);
        for (const failAt of new Set([undefined, ...events.map(([event]) => event).filter(event => event !== 'return')])) {
          assert.deepEqual(observe(recovered, prior, limit, failAt), observe(original, prior, limit, failAt),
            `${name} O${opt}, ${prior}, ${limit}, ${failAt}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} assignment retry behavior comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
