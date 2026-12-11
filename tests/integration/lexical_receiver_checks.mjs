// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-lexical-this-'));
const fixtures = {
  direct: 'super(item => item?.parent?.id === this.id);',
  local: 'const check = item => item?.parent?.id === this.id; super(check);',
  nested: 'super(() => item => item?.parent?.id === this.id);',
  caught: 'super(item => { try { return item?.parent?.id === this.id; } catch (error) { return error; } });',
  awaited: 'super(async item => { await item?.parent; return item?.parent?.id === this.id; });',
};
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));

async function observe(module, name, mode, fail) {
  const trace = [];
  const token = new RangeError('getter');
  const aborted = new TypeError('base');
  const event = (label, value) => {
    trace.push(label);
    if (fail === label) throw token;
    return value;
  };
  const item = fail === 'missing' ? null : {
    get parent() { return event('parent', { get id() { return event('id', 5); } }); },
  };
  let saved, first, second;
  const result = value => value === token ? 'getter failure' : value === aborted ? 'base failure' :
    value instanceof ReferenceError ? 'reference failure' : value;
  const invoke = callback => name === 'nested' ? callback()(item) : callback(item);
  class Base {
    constructor(callback) {
      trace.push('base enters');
      saved = callback;
      if (mode === 'eager') first = invoke(callback);
      if (mode === 'swallow') {
        try { first = invoke(callback); } catch (error) { first = result(error); }
      }
      if (mode === 'abort') throw aborted;
      trace.push('base exits');
      if (mode === 'swallow') return {id: 8};
    }
  }
  let construction;
  try { construction = new (module.extend(Base))(5).id; }
  catch (error) { construction = result(error); }
  try { first = result(await first); } catch (error) { first = result(error); }
  try { second = result(await invoke(saved)); } catch (error) { second = result(error); }
  return {trace, construction, first, second};
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function extend(Base) { return class Derived extends Base { constructor(id) {
      ${body} this.id = id;
    } }; }`;
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    const baseline = await load(source);
    for (const opt of [0, 2]) {
      const output = join(work, `${name}-${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      assert.match(recovered, /\bthis;/);
      const candidate = await load(recovered);
      if (name === 'direct') {
        // Losing a potentially throwing receiver read changes the eager
        // callback's error, even though every delayed callback still works.
        const missingCheck = await load(recovered.replace(/\bthis;/, ''));
        assert.notDeepEqual(await observe(missingCheck, name, 'eager', ''),
          await observe(baseline, name, 'eager', ''));
      }
      for (const mode of ['eager', 'defer', 'swallow', 'abort']) {
        for (const fail of ['', 'parent', 'id', 'missing']) {
          assert.deepEqual(await observe(candidate, name, mode, fail),
            await observe(baseline, name, mode, fail), `${name}/O${opt}, ${mode}, ${fail}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`lexical receiver: ${comparisons} differential executions`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
