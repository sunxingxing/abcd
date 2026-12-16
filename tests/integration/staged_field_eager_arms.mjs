// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'staged-field-arms-'));
const two = 'mode === kind ? ping(0) : ping(1) + color?.render(16) + color?.render(8)';
const fixtures = {
  'two': 'return {background: mode === kind ? ping(0) : "#" + color?.render(16) + color?.render(8), ...extra};',
  'effectful-prefix': `return {background: ${two}, ...extra};`,
  'one': 'return {background: mode === kind ? ping(0) : ping(1) + color?.render(16), ...extra};',
  'three': 'return {background: mode === kind ? ping(0) : ping(1) + color?.render(16) + color?.attr + color?.render(8), ...extra};',
  'nested': `return {style: {display: "flex", padding: mode === kind ? ping(value) : ping(value + delta), background: ${two}, ...extra}, children: children()};`,
  'computed': `return {[key()]: ${two}, ...extra};`,
  'before-allocation': `const background = ${two}; return {background, ...extra};`,
  'unrelated-effect': `return mode === kind ? ping(0) : (ping(2), ping(1) + color?.render(16) + color?.render(8));`,
};

function source(body) {
  return `export function run(mode, kind, color, ping, value, delta, extra, children, key) { ${body} }\n`;
}
async function load(text) {
  return (await import('data:text/javascript;charset=utf-8,' + encodeURIComponent(text))).run;
}
function describe(value) {
  if (value === null || typeof value !== 'object') return value;
  return Reflect.ownKeys(value).map(key => {
    const {value: field, writable, enumerable, configurable} = Object.getOwnPropertyDescriptor(value, key);
    return [key, describe(field), writable, enumerable, configurable];
  });
}
function observe(run, sameKind, colorKind, overwrite, fault) {
  const trace = [];
  const error = new Error('injected');
  function step(event, value) {
    trace.push(event);
    if (fault === event) throw error;
    return value;
  }
  let lookups = 0;
  const color = {
    get render() {
      step(`lookup ${++lookups}`);
      return function (radix) {
        assert.equal(this, color);
        return step(`call ${radix}`, String(radix));
      };
    },
    get attr() { return step('attr', '-'); },
  };
  const extra = Object.create(null, {
    background: {enumerable: overwrite, get() { return step('spread background', 'overridden'); }},
    ['__proto__']: {enumerable: true, get() { return step('spread proto', 71); }},
  });
  const ping = input => step(`ping ${input}`, input === 1 ? {
    [Symbol.toPrimitive]() { return step('coerce prefix', '#'); },
  } : input);
  try {
    const value = run(sameKind ? 0 : 1, 0, [color, null, undefined][colorKind], ping,
      3, 1, extra, () => step('children', ['leaf']), () => ({
        [Symbol.toPrimitive]() { return step('key', 'background'); },
      }));
    return {trace, result: describe(value), ordinary: typeof value !== 'object' ||
      Object.getPrototypeOf(value) === Object.prototype};
  } catch (caught) {
    assert.equal(caught, error);
    return {trace, threw: true};
  }
}

try {
  let comparisons = 0;
  for (const level of [0, 1, 2]) for (const [name, body] of Object.entries(fixtures)) {
    const path = join(directory, `O${level}-${name}`);
    const text = source(body);
    writeFileSync(path + '.js', text);
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${path}.abc`, path + '.js']);
    execFileSync(engine, [path + '.abc', path, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(path, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, `O${level} ${name}: ${JSON.stringify(record?.source_failure)}`);
    const original = await load(text);
    const recovered = await load(readFileSync(join(path, record.source), 'utf8'));
    for (const sameKind of [false, true]) for (const colorKind of [0, 1, 2]) for (const overwrite of [false, true]) {
      for (const fault of [null, 'ping 0', 'ping 1', 'ping 2', 'ping 3', 'ping 4', 'coerce prefix',
        'lookup 1', 'lookup 2', 'call 16', 'call 8', 'attr', 'spread background', 'spread proto', 'children', 'key']) {
        assert.deepEqual(observe(recovered, sameKind, colorKind, overwrite, fault),
          observe(original, sameKind, colorKind, overwrite, fault),
          JSON.stringify({level, name, sameKind, colorKind, overwrite, fault}));
        ++comparisons;
      }
    }
  }
  assert.equal(comparisons, 4608);
  console.log(`${comparisons} execution comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
