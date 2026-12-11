// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const first = '{ id: 1, params: [x, y, offset + (source.value ?? "")], suffix: "A" }';
const second = '{ id: 2, params: [x, offset + (source.value ?? "")], suffix: "B" }';
const selection = `flag ? ${first} : ${second}`;
const withoutSelection = text => text.replaceAll('(source.value ?? "")', 'source.value');
const bodies = {
  fields: `registry.get().use({ message: ${selection} });`,
  single: `registry.get().use({ message: flag ? ${first} : ${withoutSelection(second)} });`,
  array: `registry.get().use([${selection}]);`,
  plain: `registry.get().use({ message: ${withoutSelection(selection)} });`,
  observed: `const saved = ${selection}; registry.observe(saved); registry.get().use({ message: saved });`,
  mixed: `const saved = flag
    ? { id: 1, params: [x, y, offset + (source.value ?? "")] }
    : { id: 2, params: [offset + (source.value ?? "")] };
    registry.observeUnused(saved); registry.observeUnused(saved);
    registry.get().use({ message: ${selection} });`,
};
const module = body => `export function run(registry, source, flag, offset, x, y) {
  try { ${body} } catch (error) { registry.fallback(error); }
}`;
const load = async text => (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).run;

function observe(run, flag, kind, replace, failAt) {
  const trace = [];
  const failure = {};
  const retained = [];
  const separate = [];
  const event = (name, value) => {
    trace.push(name);
    if (trace.length === failAt) throw failure;
    return value;
  };
  const receiver = {};
  const method = name => function (input) {
    event(name);
    assert.equal(this, receiver);
    const message = Array.isArray(input) ? input[0] : input.message;
    assert.deepEqual(Object.keys(message), ['id', 'params', 'suffix']);
    assert.equal(message.id, flag ? 1 : 2);
    if (retained.length) assert.equal(message, retained[0]);
    trace.push(message);
  };
  let current = method('call');
  Object.defineProperty(receiver, 'use', { get() { return event('member', current); } });
  const registry = {
    get() { assert.equal(this, registry); return event('receiver', receiver); },
    observe(value) { event('observe'); retained.push(value); },
    observeUnused(value) {
      event('observe separate');
      if (separate.length) assert.equal(value, separate[0]);
      else separate.push(value);
      trace.push(value);
    },
    fallback(error) { assert.equal(error, failure); event('catch'); },
  };
  const input = {
    get value() {
      event('value');
      if (replace) current = method('replacement');
      if (kind === 'object') return { [Symbol.toPrimitive]() { return event('right coercion', 2); } };
      if (kind === 'null') return null;
      return kind === 'zero' ? 0 : 'tail';
    },
  };
  const offset = { [Symbol.toPrimitive]() { return event('left coercion', 11); } };
  run(registry, input, flag, offset, 'x', 'y');
  return trace;
}

async function checkStagedNamedFields(directory) {
  const selected = 'state !== oldState ? oldState : undefined';
  const payload = 'payload: input.manager.convert({x: input.read(), y: input.read()})';
  const fields = `${payload}, ...input.extra(), kind: input.kind`;
  const variants = {
    bare: `return {...input.extra(), oldState: ${selected}};`,
    nested: `return {${fields}, oldState: ${selected}};`,
    spreadFirst: `return {...input.extra(), ${payload}, oldState: ${selected}};`,
    independent: `const saved = ${selected}; return {${fields}, oldState: saved};`,
    explicitArm: `return {${fields}, oldState: state !== oldState ? input.read() : undefined};`,
  };
  const sourceFor = body => `export function run(input, state, oldState) { ${body} }`;
  const reversed = await load(sourceFor(`return {oldState: ${selected}, ...input.extra()};`));
  function observeNamedField(run, current, previous, failAt) {
    const trace = [];
    const failure = {};
    const event = (name, value) => {
      trace.push(name);
      if (trace.length === failAt) throw failure;
      return value;
    };
    const spread = { first: 1, get oldState() { return event('spread value', 'spread'); } };
    const manager = {
      get convert() { return event('callee', function (value) {
        assert.equal(this, manager);
        return event('call', value);
      }); },
    };
    const input = {
      get manager() { return event('manager', manager); },
      get kind() { return event('kind', 'kind'); },
      read() { assert.equal(this, input); return event('read', trace.length); },
      extra() { assert.equal(this, input); return event('spread source', spread); },
    };
    try {
      const result = run(input, current, previous);
      return {trace, properties: Reflect.ownKeys(result).map(key =>
        [key, Object.getOwnPropertyDescriptor(result, key)])};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, threw: true};
    }
  }
  assert.notDeepEqual(observeNamedField(reversed, 1, 2, 0),
    observeNamedField(await load(sourceFor(variants.bare)), 1, 2, 0));
  let count = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = sourceFor(body);
    const original = await load(source);
    const input = join(directory, `named-${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const label = `named-${name}-${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.equal(record?.source_status, 0, JSON.stringify({ label, record }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      const shared = {};
      for (const [current, previous] of [[1, 1], [1, 2], [NaN, NaN], [0, -0],
        [1, shared], [shared, shared], [1, undefined]]) {
        const { trace } = observeNamedField(original, current, previous, 0);
        for (let at = 0; at <= trace.length; ++at) {
          assert.deepEqual(observeNamedField(actual, current, previous, at),
            observeNamedField(original, current, previous, at), `${label}/${at}`);
          ++count;
        }
      }
    }
  }
  return count;
}

async function checkLoopArmTransports(directory) {
  const fallback = '{id: 1, params: [], label: "fallback"}';
  const selected = `item.guide?.color ?? (item.guide?.buttonText ? "" : ${fallback})`;
  const call = value => `api.push({color: ${value}})`;
  const forms = {
    loop: `for (const item of items) { ${call(selected)}; }`,
    returnFromLoop: `for (const item of items) { return ${call(selected)}; }`,
    nested: `for (const group of items) { for (const item of group) { ${call(selected)}; } }`,
    protected: `try { for (const item of items) { ${call(selected)}; } }
      catch (error) { return api.caught(error); }`,
    enumeration: `for (const key in items) { const item = items[key]; ${call(selected)}; }`,
    independentEffect: `for (const item of items) { ${call(
      selected.replace(fallback, `(api.effect(), ${fallback})`))}; }`,
  };
  async function observe(run, name, state, failAt) {
    const trace = [];
    const failure = {};
    const event = (label, value) => {
      trace.push(label);
      if (trace.length === failAt) throw failure;
      return value;
    };
    const results = [];
    const original = function (value) {
      assert.equal(this, api);
      event('call push');
      results.push(value);
      return results.length;
    };
    const api = {
      get push() { return event('read push', original); },
      effect() { event('independent effect'); },
      caught(error) { assert.equal(error, failure); return event('catch', 'caught'); },
    };
    const guide = {
      get color() { return event('read color', state === 'keep' ? 0 : null); },
      get buttonText() { return event('read button', state === 'button' ? 'text' : ''); },
    };
    const item = {
      get guide() {
        Object.defineProperty(api, 'push', { configurable: true, get() {
          return event('read replacement push', original);
        }});
        return event('read guide', state === 'missing' ? undefined : guide);
      },
    };
    const iterable = {
      [Symbol.iterator]() {
        event('get iterator');
        let count = 0;
        return {
          next() { return event('next', {done: count++ >= 2, value: item}); },
          return() { return event('close', {}); },
        };
      },
    };
    const items = name === 'enumeration' ? {first: item, second: item} :
      name === 'nested' ? [iterable] : iterable;
    try {
      const result = await run(api, items);
      const colors = results.map(value => value.color);
      if (typeof colors[0] === 'object' && colors.length === 2) {
        assert.notEqual(colors[0], colors[1]);
        assert.notEqual(colors[0].params, colors[1].params);
      }
      return {trace, results, result};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, results, threw: true};
    }
  }
  let checked = 0;
  for (const [name, body] of Object.entries(forms)) {
    const source = `export async function run(api, items) { ${body} }`;
    const original = await load(source);
    const input = join(directory, `loop-arm-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 2]) {
      const label = `loop-arm-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'independentEffect' && level === 2) {
        // This arm's call still needs its own effect owner.
        assert.equal(record?.source_status, 3, label);
        assert.ok(record.source_failure?.call_reference, label);
        continue;
      }
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const state of ['keep', 'button', 'fallback', 'missing']) {
        const {trace} = await observe(original, name, state, 0);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(await observe(actual, name, state, fault), await observe(original, name, state, fault),
            `${label}/${state}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

const directory = mkdtempSync(join(build, 'abcd-selected-native-literal-arms-'));
try {
  const loopArmTransports = await checkLoopArmTransports(directory);
  const stagedNamedFields = await checkStagedNamedFields(directory);
  let cases = 0, mutantsDetected = 0;
  const lateLookup = `function late(registry, argument) { registry.get().use(argument); }
    ${module(bodies.fields.replace('registry.get().use(', 'late(registry, '))}`;
  const mutated = await load(lateLookup);
  for (const [name, body] of Object.entries(bodies)) {
    const source = module(body);
    const original = await load(source);
    const path = join(directory, `${name}.js`);
    writeFileSync(path, source);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(directory, `${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, path]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const executable = records.filter(record => record.source_status !== 2);
      assert.equal(executable.length, 1, `${name}/${api}/O${level}`);
      const [record] = executable;
      assert.equal(record.source_status, 0, JSON.stringify({ name, api, level, record }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const flag of [true, false]) for (const kind of ['object', 'null', 'zero', 'string']) {
        for (const replace of [false, true]) {
          const trace = observe(original, flag, kind, replace, 0);
          const last = trace.findIndex(value => value === 'call' || value === 'replacement') + 1;
          assert.ok(last > 0);
          for (let at = 0; at <= last; ++at) {
            assert.deepEqual(observe(actual, flag, kind, replace, at), observe(original, flag, kind, replace, at),
              `${name}/${api}/O${level}/${flag}/${kind}/${replace}/${at}`);
            ++cases;
          }
          if (name === 'fields' && JSON.stringify(observe(mutated, flag, kind, replace, 0)) !== JSON.stringify(trace))
            ++mutantsDetected;
        }
      }
    }
  }
  assert.ok(mutantsDetected > 0);
  console.log(JSON.stringify({ cases, mutantsDetected, stagedNamedFields, loopArmTransports }));
} finally {
  rmSync(directory, { recursive: true, force: true });
}
