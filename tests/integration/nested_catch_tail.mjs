// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const withFinally = (main, recover, caught, finish) => `
  try { try { ${main} } catch (initial) {
    try { ${recover} } catch (reason) { ${caught} }
  } } finally { ${finish} }
  return saved;
`;
const cases = [
  ['plain', withFinally('hooks.main();', 'hooks.recover();', '', 'hooks.finish();')],
  ['selection', withFinally('hooks.main();', 'saved = hooks.state?.read();',
    'saved = fallback;', 'if (saved !== undefined) hooks.finish();')],
  ['observable', withFinally('saved = hooks.main();', 'saved = hooks.recover();',
    'hooks.note(reason);', 'hooks.finish();')],
  ['shared-catch-entry', `try {
    const value = hooks.main();
    try { hooks.recover(); return value; } catch {}
  } catch {}
  return fallback;`],
  ['conditional-catch-join', `try {
    hooks.main();
    if (fallback === undefined) return hooks.finish();
    try { return hooks.recover(); } catch {}
  } catch {}
  return fallback;`],
  ['separate-catch-effect', `try {
    const value = hooks.main();
    try { hooks.recover(); return value; } catch {}
  } catch (error) { hooks.note(error); }
  return fallback;`],
];

function observe(run, failures, hasState, fallback) {
  const trace = [];
  const faults = {main: {}, recover: undefined, state: false, read: Symbol(), note: 0, finish: null};
  const event = (name, value) => {
    trace.push([name, value]);
    if (failures.includes(name)) throw faults[name];
    return name;
  };
  const state = {read() { assert.equal(this, state); return event('read'); }};
  const hooks = {
    main() { assert.equal(this, hooks); return event('main'); },
    recover() { assert.equal(this, hooks); return event('recover'); },
    get state() { event('state'); return hasState ? state : null; },
    note(reason) {
      assert.equal(this, hooks);
      const fault = Object.keys(faults).find(name => Object.is(faults[name], reason));
      assert.ok(fault);
      event('note', fault);
    },
    finish() { assert.equal(this, hooks); return event('finish'); },
  };
  try {
    return {trace, result: run(hooks, fallback)};
  } catch (error) {
    const thrown = failures.find(name => Object.is(faults[name], error));
    if (thrown === undefined) throw error;
    return {trace, thrown};
  }
}

const scratch = mkdtempSync(join(build, 'nested-catch-tail-'));
try {
  for (const [name, body] of cases) {
    const source = `export function run(hooks, fallback) {
      let saved = fallback;
      ${body}
    }`;
    const {run: expected} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const destination = join(scratch, `${name}-${api}-O${level}`);
      const abc = destination + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(destination, record.source)));
      const failures = [[], ['main'], ['finish'], ['main', 'recover'], ['main', 'state'],
        ['main', 'read'], ['main', 'recover', 'note'], ['main', 'recover', 'finish']];
      for (const fault of failures) for (const hasState of [false, true])
        for (const fallback of [undefined, 7]) {
          assert.deepEqual(observe(actual, fault, hasState, fallback),
            observe(expected, fault, hasState, fallback),
            `${name}/${api}/O${level}/${fault}/${hasState}/${fallback}`);
        }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
