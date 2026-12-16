// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler] = process.argv.slice(2);
const fixtures = [
  {
    label: 'single',
    source: 'import * as view from "./left.mjs"; export {view as publicView};',
    namespaces: {publicView: 'left'},
    collisions: ['view'],
  },
  {
    label: 'two',
    source: `import * as view from "./left.mjs"; import * as other from "./right.mjs";
      export {view as publicView, other as secondary, view as default};
      export function read() { return [view.counter, other.counter]; }`,
    namespaces: {publicView: 'left', secondary: 'right', default: 'left'},
    collisions: ['other', 'view'],
  },
  {
    label: 'existing-prefix',
    source: `import * as view from "./left.mjs"; import { counter, bump } from "./right.mjs";
      export {view as default, counter as live, bump}; export const $default$import1 = 7;
      export function read() { return [view.counter, counter]; }`,
    namespaces: {default: 'left'},
    collisions: ['view'],
  },
];

async function observe(text, fixture, initial, checkStore) {
  const events = [];
  const context = vm.createContext({events});
  const root = new vm.SourceTextModule(text, {context});
  const left = new vm.SourceTextModule(`events.push("left");
    export let counter = ${initial};
    export function bump() { ++counter; }`, {context});
  const right = new vm.SourceTextModule(`events.push("right");
    export let counter = ${initial + 9};
    export function bump() { ++counter; }`, {context});
  const modules = {left, right};
  await root.link(request => {
    assert.ok(request === './left.mjs' || request === './right.mjs');
    return request === './left.mjs' ? left : right;
  });
  // The encoded namespace exports have local slots initialized by the entry
  // body. Observe that boundary separately from ESM import instantiation.
  if (checkStore) {
    for (const name of Object.keys(fixture.namespaces))
      assert.throws(() => root.namespace[name], {name: 'ReferenceError'});
  }
  await root.evaluate();
  const names = Object.keys(root.namespace);
  const check = () => {
    const values = {};
    for (const [name, owner] of Object.entries(fixture.namespaces)) {
      const namespace = root.namespace[name];
      assert.equal(namespace, modules[owner].namespace);
      assert.equal(Reflect.set(namespace, 'counter', 0), false);
      assert.equal(Reflect.set(root.namespace, name, null), false);
      values[name] = namespace.counter;
    }
    if (fixture.label === 'existing-prefix') {
      values.live = root.namespace.live;
      values.constant = root.namespace.$default$import1;
      assert.equal(root.namespace.bump, right.namespace.bump);
      assert.equal(root.namespace.bump.name, 'bump');
    }
    if (root.namespace.read) values.read = Array.from(root.namespace.read());
    return values;
  };
  const before = check();
  left.namespace.bump();
  if (fixture.label !== 'single') right.namespace.bump();
  return {events, names, before, after: check()};
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-module-namespace-collision-'));
try {
  let comparisons = 0;
  for (const fixture of fixtures) {
    const input = join(scratch, fixture.label + '.js');
    writeFileSync(input, fixture.source);
    for (const api of [13, 24]) for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${fixture.label}-${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({fixture: fixture.label, api, opt, record}));
      const module = JSON.parse(readFileSync(join(output, record.metadata), 'utf8')).module;
      const locals = new Set(module.local_exports.map(entry => entry.local));
      const collisions = module.namespace_imports.map(entry => entry.local).filter(name => locals.has(name));
      assert.deepEqual(collisions.sort(), fixture.collisions);
      if (fixture.label === 'two') {
        const exports = module.local_exports.filter(entry => entry.local === 'view');
        assert.deepEqual(exports.map(entry => entry.exported).sort(), ['default', 'publicView']);
        assert.equal(exports[0].local_slot, exports[1].local_slot);
      }
      const emitted = readFileSync(join(output, record.source), 'utf8');
      for (const initial of [0, -2, 99]) {
        assert.deepEqual(await observe(emitted, fixture, initial, true),
          await observe(fixture.source, fixture, initial, false));
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} namespace identity, initialization and live export comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
