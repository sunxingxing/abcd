// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-guarded-literal-'));
const options = '{launchMode: mode === undefined ? LaunchMode.DEFAULT : mode, animated}';
const first = '{name, param: source.convert(a, b, c)}';
const variants = {
  siblings: `return receiver.route(${first}, ${options});`,
  optional: `return receiver?.route(${first}, ${options});`,
  computed: `return receiver[key()](${first}, ${options});`,
  nested: `return receiver.route({name, item: ${first}}, ${options});`,
  three: `return receiver.route(${first}, ${options}, {name});`,
  suspend: `receiver = await receiver; return receiver.route(${first}, ${options});`,
  direct: `return receiver.route({name, param: source}, ${options});`,
  construct: `return receiver.route({name, param: new source.Factory(a)}, ${options});`,
  multiple: `return receiver.route(${first}, {launchMode: mode === undefined ? LaunchMode.DEFAULT : mode,
    animated, tail: source.convert(c, b, a)});`,
};

async function observe(make, { early, absent, mode, fail }) {
  const events = [];
  const token = Object.freeze({ fail });
  const datum = Object.freeze({ id: 'datum' });
  const event = name => {
    events.push(name);
    if (fail === name) throw token;
  };
  const receiver = {
    get route() {
      event('getter');
      return function (...args) {
        assert.equal(this, receiver);
        event('call');
        return args;
      };
    },
  };
  const source = {
    get convert() {
      event('convert.get');
      return function (...args) {
        assert.equal(this, source);
        event(`convert:${args.join(',')}`);
        Object.defineProperty(receiver, 'route', { value() { throw Error('re-read method'); } });
        return datum;
      };
    },
    get Factory() {
      event('factory.get');
      return function (value) {
        assert.equal(value, 1);
        event('construct');
        return datum;
      };
    },
  };
  Object.defineProperty(globalThis, 'LaunchMode', { configurable: true, get() {
    event('launch.get');
    return { get DEFAULT() { event('default'); return 42; } };
  } });
  try {
    let pending;
    const call = run => run(absent ? null : receiver, 'route', 1, 2, 3, mode, false,
      () => { event('key'); return 'route'; });
    const run = make(early ? run => { pending = call(run); } : () => {}, source);
    const result = await (early ? pending : call(run));
    const value = result === token ? 'caught token' : result instanceof Error ? result.name :
      JSON.stringify(result, (_, item) => item === source ? 'source identity' : item === datum ? 'datum identity' : item);
    return { value, events };
  } finally {
    delete globalThis.LaunchMode;
  }
}

try {
  for (const [name, body] of Object.entries(variants)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function make(touch, initial) {
      const run = async (receiver, name, a, b, c, mode, animated, key) => {
        try { ${body} } catch (error) { return error; }
      };
      touch(run);
      let source = initial;
      return run;
    }`);
    const original = (await import(pathToFileURL(source))).make;
    for (const level of [0, 1, 2]) {
      const abc = join(directory, `${name}-O${level}.abc`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        `--record-name=${name}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      const output = join(directory, `${name}-O${level}`);
      execFileSync(structure, [abc, output, '--value-source']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const [record] = records.filter(record => record.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name} O${level}: ${JSON.stringify(record?.source_failure)}`);
      const emitted = (await import(pathToFileURL(join(output, record.source)))).make;
      for (const early of [false, true]) {
        for (const mode of [undefined, null, 0, 14]) {
          for (const fail of [null, 'getter', 'key', 'convert.get', 'convert:1,2,3', 'factory.get',
            'construct', 'launch.get', 'default', 'call']) {
            const scenario = { early, mode, fail };
            assert.deepEqual(await observe(emitted, scenario), await observe(original, scenario),
              `${name} O${level}: ${early} / ${String(mode)} / ${fail}`);
          }
        }
      }
      if (name === 'optional') {
        assert.deepEqual(await observe(emitted, { early: true, absent: true }), { value: undefined, events: [] });
      }
    }
  }
} finally {
  rmSync(directory, { recursive: true, force: true });
}
