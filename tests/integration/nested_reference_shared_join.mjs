// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-nested-reference-shared-join-'));
const siblings = 'state.a?.v, state.a?.w';
const chain = `state.source?.convert(${siblings})?.first('a').second('b')`;
const source = body => `export function run(out, Box, state) { ${body} }`;
const cases = {
  constructor: `return out.push(new Box(2, state.kind, ${chain}));`,
  direct: `return out.push(${chain});`,
  moreSiblings: `return out.push(new Box(2, state.kind, ${chain.replace(siblings, `${siblings}, state.a?.x, state.a?.y`)}));`,
  retained: `if (state.skip) return; out.push(new Box(2, state.kind, ${chain})); return out;`,
  requiredCall: `return out.push(new Box(2, state.kind, ${chain.replace('?.first', '.first')}));`,
};
const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

function observe(run, shape, fault) {
  const events = [];
  const sentinel = {};
  const at = (event, value) => {
    events.push(event);
    if (event === fault) throw sentinel;
    return value;
  };
  const out = {get push() {
    return at('push read', function(value) {
      return at('push call', [this === out, value]);
    });
  }};
  const tail = {get second() {
    return at('second read', function(value) {
      return at('second call', [this === tail, value]);
    });
  }};
  const converted = {get first() {
    return at('first read', function(value) {
      at('first call', events.push([this === converted, value]));
      return tail;
    });
  }};
  const receiver = {get convert() {
    return at('convert read', function(...args) {
      events.push([this === receiver, args]);
      return at('convert call', shape === 'null result' ? null : converted);
    });
  }};
  const item = {get v() { return at('v', 3); }, get w() { return at('w', 4); },
    get x() { return at('x', 5); }, get y() { return at('y', 6); }};
  const state = {
    get kind() { return at('kind', 'label'); },
    get source() { return at('source', shape === 'no source' ? null : receiver); },
    get a() {
      if (fault === 'replace members') {
        Object.defineProperty(out, 'push', {value: () => at('replacement push')});
        Object.defineProperty(receiver, 'convert', {value: () => at('replacement convert')});
      }
      return at('a', shape === 'no item' ? undefined : item);
    },
    get skip() { return at('skip', shape === 'skip'); },
  };
  const Box = function(...args) { return at('construct', [new.target === Box, args]); };
  try {
    const value = run(out, Box, state);
    return {events, value: value === out ? 'out' : value};
  } catch (error) {
    return {events, error: error === sentinel ? 'sentinel' : error.name};
  }
}

try {
  const direct = await load(source(cases.direct));
  const lateLookup = await load(source(`const value = ${chain}; return out.push(value);`));
  assert.notDeepEqual(observe(direct, 'present', 'replace members'), observe(lateLookup, 'present', 'replace members'));
  assert.equal(observe(await load(source(cases.requiredCall)), 'null result').error, 'TypeError');
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const original = source(body);
    const expected = await load(original);
    const path = join(root, `${name}.js`);
    writeFileSync(path, original);
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-api${api}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, path]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const shape of ['present', 'no source', 'null result', 'no item', 'skip']) {
        const faults = [null, 'replace members', ...new Set(observe(expected, shape).events.filter(event => typeof event === 'string'))];
        for (const fault of faults) {
          assert.deepEqual(observe(actual, shape, fault), observe(expected, shape, fault), `${output}/${shape}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} nested member argument comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
