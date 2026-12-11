// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {copyFileSync, mkdtempSync, mkdirSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const failure = Symbol('fault');
const item = Symbol('result');

function exercise(api, setProbe, name, value, stop) {
  const events = [];
  const hit = (event, result) => {
    events.push(event);
    if (event === stop) throw failure;
    return result;
  };
  const receiver = {
    get observe() {
      return hit('outer method', function (...args) {
        assert.equal(this, receiver);
        return hit('outer call', args);
      });
    },
  };
  function replaceMethod() {
    Object.defineProperty(receiver, 'observe', {value: () => hit('wrong method')});
  }
  const nested = {
    get read() {
      return hit('inner method', function () {
        assert.equal(this, nested);
        return hit('inner call', item);
      });
    },
  };
  function Tag() {
    assert.equal(new.target, Tag);
    hit('construct');
    return {item};
  }
  const module = {
    get tag() {
      replaceMethod();
      return hit('module property', item);
    },
    get target() {
      replaceMethod();
      return hit('module target', nested);
    },
    get Tag() {
      replaceMethod();
      return hit('module constructor', Tag);
    },
  };
  const cache = {
    get tag() {
      replaceMethod();
      return hit('captured tag', {
        [Symbol.toPrimitive](hint) {
          assert.equal(hint, 'default');
          return hit('convert', 'tag');
        },
      });
    },
  };
  setProbe(module);
  if (name.startsWith('checked')) {
    const cell = {
      get tag() {
        replaceMethod();
        return hit('captured tag', item);
      },
      get name() {
        return hit('captured name', 'name');
      },
      get tail() {
        return hit('captured tail', 'tail');
      },
    };
    let early;
    const initial = name === 'checkedDirect' ? item : cell;
    const method = api[name](call => { early = call(receiver, value, value); }, initial,
      (event = 'fallback') => hit(event, 'none'));
    const fallbackFirst = name === 'checked' || name === 'checkedBetween';
    if (stop === 'outer method' || (fallbackFirst && stop === 'fallback' && value == null)) {
      assert.equal(early, failure);
    } else {
      assert.ok(early instanceof ReferenceError);
      early = 'tdz';
    }
    return {events, early, result: method(receiver, value, value)};
  }
  const method = name === 'capture' ? api.capture(() => hit('read', '-suffix'), cache) : api[name];
  return {events, result: method(receiver, value)};
}

const [source, emitted] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-checked-suffix-'));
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
    for (const value of [null, undefined, 0, false, '', item]) {
      for (const stop of [undefined, 'outer method', 'module property', 'module target', 'inner method',
        'inner call', 'module constructor', 'construct', 'captured tag', 'captured name', 'captured tail', 'read', 'convert',
        'outer call', 'fallback', 'tail']) {
        const args = [name, value, stop];
        assert.deepEqual(exercise(output.api, output.setProbe, ...args), exercise(original.api, original.setProbe, ...args));
        ++cases;
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({decompiled: !!emitted, cases}));
