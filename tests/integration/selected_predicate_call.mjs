// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [structure, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'abcd-selected-predicate-call-'));
const numeric = 'item?.kind === undefined || isNaN(item?.kind) ? -1 : item?.kind';
const short = 'flag || isNaN(item?.kind) ? -1 : fallback()';
const choose = 'outer.check(item?.kind ?? 0)';
const selected = 'item?.kind ?? 1';
const cases = new Map([
  ['direct', `try { return target.emit(${numeric}); } catch (error) { return caught(error); }`],
  ['short', `try { return target.emit(${short}); } catch (error) { return caught(error); }`],
  ['nested', `try { return outer.report(first(), target.emit(${numeric})); } catch (error) { return caught(error); }`],
  ['unprotected', `return target.emit(${numeric});`],
  ['eager', `return target.emit(${choose} ? ${selected} : 2);`],
  ['negated', `return target.emit(!${choose} ? ${selected} : flag ? first() : fallback());`],
  // A separately evaluated predicate may replace emit before its lookup.
  ['prior', `const keep = ${choose}; return target.emit(keep ? ${selected} : 2);`],
]);

async function observe(source, state, flag, replace, fault) {
  const trace = [];
  const marker = {};
  const signal = event => {
    trace.push(event);
    if (fault === event) throw marker;
  };
  const context = vm.createContext({});
  const detail = {[Symbol.toPrimitive]() {
    signal('coerce');
    return state === 'NaN' ? NaN : 7;
  }};
  let test = arg => { signal('test'); return Number.isNaN(Number(arg)); };
  Object.defineProperty(context, 'isNaN', {get() {
    signal('read-test');
    return test;
  }});
  const target = {get emit() {
    signal('read-emit');
    return function (arg) {
      assert.equal(this, target);
      signal('emit');
      return arg === detail ? 'detail' : arg;
    };
  }};
  const outer = {get check() {
    signal('read-check');
    return function (value) {
      assert.equal(this, outer);
      signal('check');
      return value === detail && flag;
    };
  }, get report() {
    signal('read-report');
    return function (first, result) {
      assert.equal(this, outer);
      signal('report');
      return [first, result];
    };
  }};
  let reads = 0;
  const item = state === 'null' ? null : {get kind() {
    signal(`read-kind-${++reads}`);
    if (replace) {
      Object.defineProperty(target, 'emit', {value() { return 'replacement emit'; }, configurable: true});
      Object.defineProperty(outer, 'check', {value() { signal('replacement-check'); return false; }, configurable: true});
      if (trace.includes('read-test')) test = () => { signal('replacement-test'); return true; };
    }
    return state === 'undefined' ? undefined : detail;
  }};
  const module = new vm.SourceTextModule(source, {context});
  await module.link(() => { throw Error('unexpected import'); });
  await module.evaluate();
  try {
    const result = module.namespace.run(target, item, flag, outer,
      () => { signal('first'); return 1; }, () => { signal('fallback'); return 2; }, error => {
        assert.equal(error, marker);
        signal('catch');
        return 'caught';
      });
    return {result: structuredClone(result), trace};
  } catch (error) {
    assert.equal(error, marker);
    return {thrown: true, trace};
  }
}

try {
  let comparisons = 0;
  for (const [name, body] of cases) {
    const original = `export function run(target, item, flag, outer, first, fallback, caught) { ${body} }`;
    const js = join(dir, `${name}.js`);
    writeFileSync(js, original);
    for (const api of [17, 24]) for (const opt of [0, 1, 2]) {
      const label = `${name}-api${api}-O${opt}`;
      const abc = join(dir, `${label}.abc`);
      const output = join(dir, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, js]);
      execFileSync(structure, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${name}.mjs`));
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(records)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const state of ['null', 'undefined', 'NaN', 'number']) for (const flag of [false, true]) {
        for (const replace of [false, true]) {
          const {trace} = await observe(original, state, flag, replace);
          for (const fault of [null, ...new Set(trace)]) {
            assert.deepEqual(await observe(recovered, state, flag, replace, fault),
              await observe(original, state, flag, replace, fault), `${label}/${state}/${flag}/${replace}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Predicate invocation: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(dir, {recursive: true, force: true});
}
