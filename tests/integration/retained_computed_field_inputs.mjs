// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-retained-field-inputs-'));
const fixtures = [
  ['earlier_key', 'const key = x ? t.keyA() : t.keyB(); return {[key]: y ? t.left() : t.right()};'],
  ['earlier_value', 'const value = x ? t.left() : t.right(); return {[y ? t.keyA() : t.keyB()]: value};'],
  ['intervening_effect', `const key = x ? t.keyA() : t.keyB();
    if (y) t.observe();
    return {head: t.head(), tail: input?.tail, [key]: t.right()};`],
  ['local', 'return {[x ? t.keyA() : t.keyB()]: y ? t.left() : t.right()};'],
];
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

function observe(run, x, y, present, fail) {
  const events = [];
  const token = {};
  const event = (label, value) => {
    events.push(label);
    if (fail === label) throw token;
    return value;
  };
  const key = (label, value) => ({
    [Symbol.toPrimitive](hint) {
      assert.equal(hint, 'string');
      return event(`coerce ${label}`, value);
    },
  });
  const t = {
    keyA() { return event('key A', key('A', 'field')); },
    keyB() { return event('key B', key('B', '__proto__')); },
    left() { return event('left', 11); },
    right() { return event('right', 13); },
    observe() { event('observe'); },
    head() { return event('head', 17); },
  };
  const input = present ? {get tail() { return event('tail', 19); }} : null;
  try {
    const result = run(x, y, t, input);
    assert.equal(Object.getPrototypeOf(result), Object.prototype);
    const properties = Reflect.ownKeys(result).map(name => [name, Object.getOwnPropertyDescriptor(result, name)]);
    return {events, properties};
  } catch (error) {
    assert.equal(error, token);
    return {events, threw: true};
  }
}

let comparisons = 0;
try {
  for (const [name, body] of fixtures) {
    const source = `export function run(x, y, t, input) { ${body} }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row =>
        row.planned_source?.endsWith(`/${name}.mjs`) || row.planned_source?.endsWith(`/${name}.ets`));
      assert.equal(record?.source_complete, true, `${output}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const x of [false, true]) for (const y of [false, true]) for (const present of [false, true]) {
        const {events} = observe(original, x, y, present);
        for (const fail of [undefined, ...events]) {
          assert.deepEqual(observe(recovered, x, y, present, fail), observe(original, x, y, present, fail),
            `${name}/O${opt}/${x}/${y}/${present}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Retained computed field inputs: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
