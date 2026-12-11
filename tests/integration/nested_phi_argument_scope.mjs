// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-phi-argument-scope-'));
const selected = (slot, property) =>
  `(a === null || a === void 0 || (${slot} = a.b) === null || ${slot} === void 0 ? void 0 : ${slot}.${property})`;
const first = selected('first', 'c');
const second = `${selected('second', 'd')} || {}`;
const cases = {
  expanded: `return receiver.m(${first}, ${second});`,
  asymmetric: `return receiver.m(${first}, a?.b?.d || {});`,
  three: `return receiver.m(${first}, ${second}, ${selected('third', 'e')});`,
  saved: `const value = ${first}; const result = receiver.m(value, ${second}); return [result, value];`,
};
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

function observe(run, scenario, fault, replace) {
  const events = [];
  const error = new RangeError(fault);
  let reads = 0;
  const step = (site, value) => {
    events.push(site);
    if (site === fault) throw error;
    return value;
  };
  const receiver = {get m() {
    return step('member', function(...values) {
      assert.equal(this, receiver);
      return step('call', values);
    });
  }, fail(caught) {
    assert.equal(caught, error);
    return step('catch', 'caught');
  }};
  const parameter = {get b() {
    const ordinal = ++reads;
    if (replace && ordinal > 1)
      Object.defineProperty(receiver, 'm', {value() { return step('replacement'); }});
    if (scenario === 'early null' && ordinal === 1) return step('b1', null);
    if (scenario === 'later null' && ordinal === 2) return step('b2', null);
    if (scenario === 'later undefined' && ordinal === 3) return step('b3', undefined);
    return step(`b${ordinal}`, {
      get c() { return step(`c${ordinal}`, ordinal); },
      get d() { return step(`d${ordinal}`, scenario === 'falsy' ? 0 : ordinal); },
      get e() { return step(`e${ordinal}`, ordinal); },
    });
  }};
  const value = scenario === 'null' ? null : scenario === 'undefined' ? undefined : parameter;
  return {result: run(receiver, value), events};
}

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(receiver, a) {
      let first, second, third;
      try { if (a?.b?.c) { ${body} } }
      catch (error) { return receiver.fail(error); }
    }`;
    const original = await load(source);
    if (name === 'expanded') {
      assert.deepEqual(observe(original, 'present', undefined, true), {
        result: [2, 3], events: ['b1', 'c1', 'member', 'b2', 'c2', 'b3', 'd3', 'call'],
      });
      assert.deepEqual(observe(original, 'present', 'c2', false).events,
        ['b1', 'c1', 'member', 'b2', 'c2', 'catch']);
    }
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 2]) {
      const output = join(directory, `${name}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--record-name=${name}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source?.endsWith(`/${name}.mjs`));
      assert.ok(row?.source_complete, `${name}/O${level}: ${JSON.stringify(row?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, row.source), 'utf8'));
      for (const scenario of ['present', 'null', 'undefined', 'early null', 'later null', 'later undefined', 'falsy']) {
        for (const fault of [undefined, 'member', 'b1', 'c2', 'b3', 'd3', 'e4', 'call']) {
          for (const replace of [false, true]) {
            assert.deepEqual(observe(recovered, scenario, fault, replace), observe(original, scenario, fault, replace),
              `${name}/O${level} ${scenario} ${fault} ${replace}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} nested Phi argument comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
