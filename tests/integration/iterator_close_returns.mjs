// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const variants = {
  // Close failures can resume the indexed loop. Successful closes must
  // return immediately, even when the handler has a path to the latch.
  indexedReturn: `export function select(groups, make) {
    for (let k = 0; k < groups.length; ++k) {
      try {
        for (const item of groups[k]) if (item) return;
      } catch (error) { make(error); }
    }
  }`,
  indexedValue: `export function select(groups, make) {
    for (let k = 0; k < groups.length; ++k) {
      try {
        for (const item of groups[k]) if (item) return make(item);
        make(k);
      } catch (error) {}
    }
  }`,
  two: `export function select(groups, make) {
    for (const group of groups) for (const item of group) if (item) return make(item);
  }`,
  explicitUndefined: `export function select(groups) {
    for (const group of groups) for (const item of group) if (item) return undefined;
  }`,
  discarded: `export function select(groups, make) {
    for (const group of groups) for (const item of group) if (item) return void make(item);
  }`,
  copiedUndefined: `export function select(groups, make) {
    for (const group of groups) for (const item of group) {
      if (!item) continue;
      const saved = void make(item);
      return saved;
    }
  }`,
  mixed: `export function select(groups, make) {
    for (const group of groups) for (const item of group) if (item) {
      return item === 'discard' ? undefined : make(item);
    }
  }`,
  three: `export function select(groups, make) {
    for (const outer of groups) for (const group of outer)
      for (const item of group) if (item) return make(item);
  }`,
  copied: `export function select(groups, make) {
    for (const group of groups) for (const item of group) {
      if (item) {
        const result = make(item);
        const saved = result;
        return saved;
      }
    }
  }`,
  protected: `export function select(groups, make) {
    try {
      for (const group of groups) for (const item of group) if (item) return make(item);
    } catch (error) {
      return error;
    }
  }`,
  literalObject: `export function select(items, make) {
    for (const item of items) if (item) {
      return item === 'plain' ? {kind: 0} : {kind: 1, value: make(item)};
    }
  }`,
  literalArray: `export function select(items, make) {
    for (const item of items) if (item) {
      return item === 'plain' ? [0] : [1, make(item)];
    }
  }`,
  literalRetained: `export function select(items, make, observe) {
    for (const item of items) if (item) {
      const result = item === 'plain' ? {kind: 0} : {kind: 1, value: make(item)};
      observe(result);
      return result;
    }
  }`,
};

function trace(select, scenario, name) {
  const events = [];
  const failures = new Map();
  let result;
  let selected;
  let observed;
  const make = value => {
    events.push(['make', value]);
    if (scenario.makeThrows) {
      const failure = new Error('make');
      failures.set(failure, 'make');
      throw failure;
    }
    result = {value};
    return result;
  };
  const wrap = (role, values, mode) => ({[Symbol.iterator]() {
    events.push(['open', role]);
    let index = 0;
    const iterator = {next() {
      assert.equal(this, iterator);
      events.push(['next', role, index]);
      return index < values.length ? {done: false, value: values[index++]} : {done: true};
    }};
    Object.defineProperty(iterator, 'return', {get() {
      events.push(['get return', role]);
      const fail = () => {
        const failure = new Error(role);
        failures.set(failure, role);
        throw failure;
      };
      if (mode === 'getter') return fail();
      if (mode === 'missing') return undefined;
      return function () {
        assert.equal(this, iterator);
        events.push(['close', role]);
        if (mode === 'call') return fail();
        if (mode === 'primitive') return 7;
        return {};
      };
    }});
    return iterator;
  }});
  const groups = [wrap('earlier', [false, false], 'call'),
    wrap('inner', scenario.noMatch ? [false] : [false, scenario.item ?? 'match', 'unused'], scenario.inner)];
  const literal = name.startsWith('literal');
  const input = name.startsWith('indexed') ? [...groups, wrap('later', [false], 'success')] :
    literal ? groups[1] :
    wrap('outer', name === 'three' ? [wrap('middle', groups, scenario.middle)] : groups, scenario.outer);
  let completion;
  try {
    selected = select(input, make, value => {
      events.push(['observe', value.kind]);
      observed = value;
    });
    if (literal && selected !== undefined) {
      const array = Array.isArray(selected);
      assert.equal(array, name === 'literalArray');
      const kind = array ? selected[0] : selected.kind;
      const value = array ? selected[1] : selected.value;
      assert.equal(value, result);
      if (name === 'literalRetained') assert.equal(selected, observed);
      completion = ['literal', kind, value?.value];
    } else {
      completion = selected === undefined ? ['undefined'] : selected === result ? ['value', result.value]
        : ['caught', failures.get(selected) ?? selected.name];
    }
  } catch (error) {
    completion = ['throw', failures.get(error) ?? error.name];
  }
  return {completion, events};
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-iterator-close-return-'));
let compared = 0;
try {
  for (const [name, source] of Object.entries(variants)) {
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const level of [0, 1, 2]) {
      const out = join(scratch, `${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}/O${level}: ${JSON.stringify(record)}`);
      const actual = await import(pathToFileURL(join(out, record.source)));
      const modes = ['success', 'missing', 'getter', 'call', 'primitive'];
      const middleModes = name === 'three' ? ['success', 'call'] : ['missing'];
      const literal = name.startsWith('literal');
      for (const inner of modes) for (const outer of literal || name.startsWith('indexed') ? ['missing'] : modes) {
        for (const middle of middleModes) for (const makeThrows of [false, true]) {
          const scenario = {inner, outer, middle, makeThrows};
          assert.deepEqual(trace(actual.select, scenario, name), trace(expected.select, scenario, name),
            `${name}/O${level} ${JSON.stringify(scenario)}`);
          compared++;
          if (name === 'mixed') {
            const discard = {...scenario, item: 'discard'};
            assert.deepEqual(trace(actual.select, discard, name), trace(expected.select, discard, name),
              `${name}/O${level} ${JSON.stringify(discard)}`);
            compared++;
          }
          if (literal) {
            const plain = {...scenario, item: 'plain'};
            assert.deepEqual(trace(actual.select, plain, name), trace(expected.select, plain, name),
              `${name}/O${level} ${JSON.stringify(plain)}`);
            compared++;
          }
        }
      }
      const scenario = {inner: 'call', outer: 'call', middle: 'call', noMatch: true};
      assert.deepEqual(trace(actual.select, scenario, name), trace(expected.select, scenario, name));
      compared++;
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} nested iterator return behavior comparisons`);
