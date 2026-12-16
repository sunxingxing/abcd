// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-module-iterator-initialization-'));
const loop = 'for (const item of service.values) { service.compute(item); }';
const early = 'for (const item of service.values) { if (item.ready()) break; service.compute(item); }';
const declaration = 'export const value = service.create();';
const variants = [
  ['native', `${loop} ${declaration}`],
  ['break', `${early} ${declaration}`],
  ['catch', `try { ${early} } catch (error) { service.report(error); } ${declaration}`],
  ['rethrow', `try { ${loop} } catch (error) { throw service.report(error); } ${declaration}`],
  ['two-loops', `${loop} ${early} ${declaration}`],
  ['assignment', `${loop} export let value = service.create(); value = service.replace(value);`],
];

async function observe(source, stop, fault) {
  const root = new vm.SourceTextModule(source);
  const events = [], marker = {};
  const read = name => {
    try { return root.namespace[name]; }
    catch (error) { assert.ok(error instanceof ReferenceError); return 'TDZ'; }
  };
  const event = (name, result) => {
    events.push([name, read('start'), read('value')]);
    if (events.length === fault) throw marker;
    return result;
  };
  const iterable = {[Symbol.iterator]() {
    let i = 0;
    return event('iterator', {
      next() {
        const id = i++;
        return event(`next ${id}`, id === 3 ? {done: true} : {done: false, value: {
          id, ready() { return event(`ready ${id}`, id === stop); },
        }});
      },
      return() { return event('close', {done: true}); },
    });
  }};
  const service = {
    begin() { return event('begin', 10); },
    get values() { return event('values', iterable); },
    compute(item) { assert.equal(this, service); event(`compute ${item.id}`); },
    report(error) { assert.equal(error, marker); return event('report', error); },
    create() { return event('create', 20); },
    replace(value) { assert.equal(value, 20); return event('replace', 30); },
  };
  const standin = new vm.SyntheticModule(['service'], function () { this.setExport('service', service); });
  await root.link(specifier => { assert.equal(specifier, './standin.mjs'); return standin; });
  assert.deepEqual(Object.getOwnPropertyNames(root.namespace), ['start', 'value']);
  assert.equal(read('start'), 'TDZ');
  assert.equal(read('value'), 'TDZ');
  let complete = false;
  try { await root.evaluate({timeout: 1000}); complete = true; }
  catch (error) { assert.equal(error, marker); }
  return {complete, events, start: read('start'), value: read('value')};
}

try {
  let count = 0;
  for (const [name, body] of variants) {
    const source = `import {service} from './standin.mjs';
      export const start = service.begin();
      ${body}`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-O${opt}`), label = `${name}/O${opt}`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const actual = readFileSync(join(output, row.source), 'utf8');
      for (const stop of [-1, 0, 2]) {
        const expected = await observe(source, stop, 0);
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(await observe(actual, stop, fault), await observe(source, stop, fault),
            `${label}/${stop}/${fault}`);
          ++count;
        }
      }
    }
  }
  console.log(`Module iterator initialization: ${count} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
