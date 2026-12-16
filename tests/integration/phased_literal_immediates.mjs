// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [structure, compiler, buildDirectory] = process.argv.slice(2);
const build = mkdtempSync(join(buildDirectory, 'abcd-phased-literal-immediates-'));
const marker = new Error('original exception');
const slot = Symbol.for('width');
const load = text => import('data:text/javascript,' + encodeURIComponent(text));

function program(late) {
  return `export async function run(fields, row, target, table) {
    const mapping = new Map();
    mapping.set(fields.item, row.ident0);
    ${late ? 'let width, at;' : ''}
    const bucket = {
      [fields.ident0]: row.ident0,
      [fields.width]: ${late ? '(width = row.area?.[0], at = row.index, width)' : 'row.area?.[0]'},
      [fields.height]: row.area?.[${late ? 'at' : '1'}],
      [fields.ident3]: row.ident3,
      [fields.ident4]: row.ident4
    };
    const updated = await target.update(table.getName(), mapping, bucket);
    if (updated >= 1) target.done(updated);
    else target.done(await target.insert(table.getName(), row));
  }`;
}

function decompile(input, name, api, optimization) {
  const output = join(build, `${name}-${api}-O${optimization}`);
  const abc = output + '.abc';
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    `--target-api-version=${api}`, `--opt-level=${optimization}`, `--output=${abc}`, input]);
  execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
  const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const [record] = records.filter(row => row.source_status !== 2);
  return { output, record };
}

async function observe(run, failure, updated, areas, names, rejectUpdate) {
  const trace = [];
  function event(name, value) {
    trace.push(name);
    if (trace.length === failure) throw marker;
    return value;
  }
  const fields = new Proxy(names, { get: (target, key) => event(`field ${key}`, target[key]) });
  const area = {
    get 0() { return event('index 0', 3); },
    get 1() { return event('index 1', 0); },
  };
  let reads = 0;
  const row = {
    get ident0() { return event('ident0', 15); },
    get ident3() { return event('ident3', 33); },
    get ident4() { return event('ident4', 44); },
    get area() {
      const available = areas[reads++];
      return event(`area ${reads}`, available ? area : reads === 1 ? null : undefined);
    },
  };
  let update = async function (name, mapping, bucket) {
    assert.equal(this, target);
    assert.equal(Object.getPrototypeOf(bucket), Object.prototype);
    event(['call update', name, [...mapping], Reflect.ownKeys(bucket).map(key => [
      key, Object.getOwnPropertyDescriptor(bucket, key),
    ])]);
    if (rejectUpdate) throw marker;
    return updated;
  };
  const target = {
    get update() { return event('read update', update); },
    get insert() {
      return event('read insert', async function (name, argument) {
        assert.equal(this, target);
        assert.equal(argument, row);
        return event(['call insert', name], 124);
      });
    },
    done(value) {
      assert.equal(this, target);
      event(['done', value]);
    },
  };
  const table = {
    getName() {
      assert.equal(this, table);
      update = () => assert.fail('update acquired after dependent argument');
      return event('table', 'items');
    },
  };
  try {
    await run(fields, row, target, table);
    return { trace };
  } catch (error) {
    assert.equal(error, marker);
    return { trace, threw: true };
  }
}

try {
  const source = program(false);
  const { run: original } = await load(source);
  const input = join(build, 'immediate.js');
  writeFileSync(input, source);
  let comparisons = 0;
  for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
    const { output, record } = decompile(input, 'immediate', api, opt);
    assert.ok(record.source_complete, `immediate/${api}/O${opt}: ${JSON.stringify(record.source_failure)}`);
    const { run } = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const updated of [0, 1]) for (const available of [[0, 0], [1, 0], [0, 1], [1, 1]]) {
      for (const width of [slot, '__proto__', 'first']) for (const rejected of [false, true]) {
        const names = { item: 'match', ident0: 'first', width, height: 'height', ident3: 'third', ident4: 'last' };
        const expected = await observe(original, null, updated, available, names, rejected);
        assert.deepEqual(await observe(run, null, updated, available, names, rejected), expected);
        ++comparisons;
        for (let failure = 1; failure <= expected.trace.length; ++failure) {
          assert.deepEqual(await observe(run, failure, updated, available, names, rejected),
            await observe(original, failure, updated, available, names, rejected));
          ++comparisons;
        }
      }
    }
  }

  // A late index obtained through a property read is an original evaluation
  // event. It still lacks an owned field interval and cannot become a literal.
  const observed = join(build, 'observed.js');
  writeFileSync(observed, program(true));
  for (const opt of [0, 1, 2]) {
    const { record } = decompile(observed, 'observed', 24, opt);
    assert.equal(record.source_status, 3);
    const leaf = record.source_failure.causes.at(-1);
    assert.deepEqual(leaf, { domain: 'abcd::source::EvaluationInputCheck', value: 8 });
  }
  console.log(JSON.stringify({ comparisons }));
} finally {
  rmSync(build, { recursive: true, force: true });
}
