// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'invocation-catch-state-'));
const load = (source) => import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);

function observe(run, numeric, fault, replace) {
  const marker = {};
  const trace = [];
  const step = (name) => { trace.push(name); if (fault === name) throw marker; };
  const view = (value) => value === initial ? 'old object' : value;
  const initial = {valueOf() {
    step('convert');
    if (replace) Object.defineProperty(mapping, 'set', {value() { assert.fail('callee was reread'); }});
    return numeric;
  }};
  const mapping = {get set() {
    step('lookup');
    return function(...args) {
      assert.equal(this, mapping);
      trace.push(args.map(view));
      step('call');
    };
  }};
  const receiver = {get mapping() { step('receiver'); return mapping; }};
  const caught = (error, index) => {
    assert.equal(error, marker);
    trace.push(['caught', view(index)]);
    return 'handled';
  };
  trace.push(['returned', view(run(receiver, 'key', initial, caught))]);
  return trace;
}

async function checkForwardedFieldSnapshots() {
  const source = `export function run(receiver, entry, left, right, prefix) {
    let before = 0, after = 0;
    if (entry.flag) ++before; else ++after;
    let saved = before;
    try {
      return receiver.send({ index: entry.index,
        left: entry.left || (saved = before, '[' + prefix + ']' + left),
        right: entry.right || (saved = before, '[' + prefix + ']' + right) });
    } catch (error) { return receiver.report(error, before, after, saved); }
  }`;
  function observeFields(run, flag, fallback, fault) {
    const trace = [];
    const sentinel = {};
    const effect = (name, value) => {
      trace.push(name);
      if (fault === name) throw sentinel;
      return value;
    };
    const entry = {flag, get index() { return effect('index', 3); },
      get left() { return effect('left', fallback ? '' : 'keep'); },
      get right() { return effect('right', fallback ? '' : 'keep'); }};
    const receiver = {
      get send() {
        effect('lookup');
        return function (value) {
          assert.equal(this, receiver);
          return effect('invoke', value);
        };
      },
      report(error, ...saved) {
        assert.equal(this, receiver);
        assert.equal(error, sentinel);
        return effect('report', saved);
      },
    };
    const prefix = {valueOf() { return effect('coercion', 'value'); }};
    return {trace, result: run(receiver, entry, 'left', 'right', prefix)};
  }
  const original = (await load(source)).run;
  for (const opt of [0, 2]) {
    const work = join(directory, `forwarded-fields-O${opt}`);
    mkdirSync(work);
    writeFileSync(join(work, 'source.js'), source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
      '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
    execFileSync(engine, [join(work, 'source.abc'), join(work, 'out'), '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(work, 'out', 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = (await load(readFileSync(join(work, 'out', record.source)))).run;
    for (const flag of [false, true]) for (const fallback of [false, true]) {
      for (const fault of ['', 'lookup', 'index', 'left', 'right', 'coercion', 'invoke'])
        assert.deepEqual(observeFields(emitted, flag, fallback, fault), observeFields(original, flag, fallback, fault));
    }
  }
}

try {
  await checkForwardedFieldSnapshots();
  for (const args of ['key, ++index', '++index, ++index']) {
    const siblingRead = args.startsWith('++');
    const source = `export function run(obj, key, index, caught) {
      try { obj.mapping.set(${args}); }
      catch (error) { return caught(error, index); }
      return index;
    }`;
    const original = (await load(source)).run;
    for (const opt of [0, 2]) {
      const work = join(directory, `${siblingRead ? 'sibling' : 'update'}-O${opt}`);
      mkdirSync(work);
      writeFileSync(join(work, 'source.js'), source);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
        '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
      execFileSync(engine, [join(work, 'source.abc'), join(work, 'out'), '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(work, 'out', 'manifest.json')));
      const record = manifest.records.find(row => row.source_status !== 2);
      if (siblingRead && !record.source_complete) {
        // Publishing a stale binding for the first argument is invalid. A
        // future recovery can publish this case if its behavior also matches.
        assert.equal(record.source_status, 3);
        continue;
      }
      assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
      assert.equal(record.host_operations, undefined);
      const emitted = (await load(readFileSync(join(work, 'out', record.source)))).run;
      for (const numeric of [2, 2n, -0, NaN]) for (const fault of ['', 'receiver', 'lookup', 'convert', 'call'])
        for (const replace of [false, true])
          assert.deepEqual(observe(emitted, numeric, fault, replace), observe(original, numeric, fault, replace));
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
