// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {copyFileSync, mkdtempSync, mkdirSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const fault = Symbol('fault');
const closeFault = Symbol('close fault');

function run(api, setProbe, name, stop, closeThrows) {
  const trace = [];
  const readBack = [];
  const step = (event, result) => {
    trace.push(event);
    if (event === stop) throw fault;
    return result;
  };
  function iterable(label, elements) {
    let index = 0;
    const iterator = {
      next() {
        assert.equal(this, iterator);
        const done = index === elements.length;
        return step(label + ':next:' + index, {done, value: done ? undefined : elements[index++]});
      },
      get return() {
        trace.push(label + ':return');
        return function () {
          assert.equal(this, iterator);
          trace.push(label + ':close');
          if (closeThrows) throw closeFault;
          return {};
        };
      },
    };
    return {
      [Symbol.iterator]() { return step(label + ':iterator', iterator); },
    };
  }
  function binding(prefix) {
    const value = {
      get read() {
        return step(prefix + ':getter', function (item) {
          assert.equal(this, value);
          return step(prefix + ':read', prefix + ':' + item);
        });
      },
    };
    return value;
  }
  const items = iterable('inner', [1, 2]);
  const input = name === 'nested' ? iterable('outer', [items]) : items;
  setProbe(binding('first'));
  const visit = (a, b) => {
    if (name === 'captured') readBack.push(a);
    step('visit:' + (name === 'captured' ? b : a));
    setProbe(binding('second'));
  };
  let result;
  let thrown = false;
  try {
    result = api[name](input, visit);
  } catch (error) {
    if (error !== fault && error !== closeFault) throw error;
    thrown = true;
    result = error;
  }
  return {trace, thrown, result, captures: readBack.map(read => read())};
}

const [source, emitted] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-forwarded-module-'));
const load = async (target, file) => {
  const folder = join(root, target);
  mkdirSync(folder);
  copyFileSync(join(dirname(source), 'dependency.mjs'), join(folder, 'dependency.mjs'));
  copyFileSync(file, join(folder, 'entry.mjs'));
  const {setProbe} = await import(pathToFileURL(join(folder, 'dependency.mjs')).href);
  return {api: await import(pathToFileURL(join(folder, 'entry.mjs')).href), setProbe};
};
let cases = 0;
try {
  const original = await load('source', source);
  const output = emitted ? await load('emitted', emitted) : original;
  assert.deepEqual(Object.keys(output.api), Object.keys(original.api));
  for (const name of Object.keys(original.api)) {
    for (const stop of [undefined, 'outer:iterator', 'outer:next:0', 'inner:iterator',
      'inner:next:0', 'inner:next:1', 'first:getter', 'first:read', 'visit:first:1',
      'second:getter', 'second:read', 'visit:second:2']) {
      for (const closeThrows of [false, true]) {
        assert.deepEqual(run(output.api, output.setProbe, name, stop, closeThrows),
          run(original.api, original.setProbe, name, stop, closeThrows));
        ++cases;
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({decompiled: !!emitted, cases}));
