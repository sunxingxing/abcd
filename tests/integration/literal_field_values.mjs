// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-literal-field-values-'));
const cases = {
  array: 'return await receiver.consume([await first(), await next() ?? 0]);',
  promiseAll: 'return await Promise.all([await first(), await next() ?? 0]);',
  catchArray: 'try { return await receiver.consume([await first(), await next() ?? 0]); } catch (error) { return receiver.fail(error); }',
  spread: 'return await receiver.consume({first: await first(), ...(await next() ?? {})});',
  siblings: 'return await receiver.consume([await first(), await next() ?? 0, await first() || 1, (await next())?.value]);',
};

async function observe(run, selected, fault) {
  const trace = [];
  const failure = new Error('sentinel');
  const marker = {};
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw failure;
    return value;
  };
  const object = {get value() { return event('get value', marker); }};
  const first = () => {
    event('first call');
    return Promise.resolve().then(() => event('first settle', marker));
  };
  const next = () => {
    event('next call');
    return Promise.resolve().then(() => event('next settle', selected === 'object' ? object : selected));
  };
  function describe(value) {
    if (value === marker) return '<marker>';
    if (value === object) return '<input object>';
    if (Array.isArray(value)) return value.map(describe);
    if (value !== null && typeof value === 'object')
      return Object.entries(value).map(([key, item]) => [key, describe(item)]);
    return value;
  }
  const receiver = {
    get consume() { return event('get consume', function (value) {
      trace.push(['consume', this === receiver, describe(value)]);
      return Promise.resolve().then(() => event('consume settle', value));
    }); },
    fail(error) { trace.push(['catch', this === receiver, error === failure]); return 'caught'; },
  };
  try { trace.push(['result', describe(await run(receiver, first, next))]); }
  catch (error) { trace.push(['throw', error.name, error === failure]); }
  return trace;
}

function observeStaged(run, input, fault, setter, replace) {
  let trace = '';
  let setterHits = 0;
  const marker = new Error(fault);
  const event = (name, value) => {
    trace += name + ';';
    if (name === fault) throw marker;
    return value;
  };
  const target = {};
  const reference = {configurable: true, get() {
    return event('callee', function (value) { return event(this === target ? 'call' : 'wrong receiver', value); });
  }};
  Object.defineProperties(target, {m: reference, undefined: reference});
  const data = {toJSON() { return event('toJSON', 45); }};
  const request = input === 'null' ? null : input === 'undefined' ? undefined : {
    get eventId() { return event('eventId', 'changed'); },
    get key() { return event('key', 'm'); },
    get options() { return event('options', input === 'missing options' ? null : {get type() { return event('type', 'item'); }}); },
    get value() {
      if (replace) Object.defineProperty(target, 'm', {value() { return event('replacement', 'changed'); }});
      return event('value', data);
    },
  };
  let result, thrown;
  if (setter) Object.defineProperty(Array.prototype, '0', {configurable: true, set() {
    ++setterHits;
    throw new Error('inherited setter');
  }});
  try { result = run(request, () => event('earlier element', 7), target); }
  catch (error) { thrown = [error.name, error === marker]; }
  finally { if (setter) delete Array.prototype[0]; }
  assert.equal(setterHits, 0);
  const inspect = value => {
    if (value === data) return '<original payload>';
    if (Array.isArray(value))
      return value.map((_, i) => {
        const d = Object.getOwnPropertyDescriptor(value, i);
        assert.ok(d?.writable && d.enumerable && d.configurable);
        return inspect(d.value);
      });
    if (value && typeof value === 'object')
      return Object.entries(value).map(([key, child]) => [key, inspect(child)]);
    return value;
  };
  return {result: inspect(result), trace, thrown};
}

async function compareStagedObjects() {
  const payload = '{eventId: request?.eventId, type: request?.options?.type, value: CALL}';
  const row = call => '{header: {name: ""}, payload: ' + payload.replace('CALL', call) + '}';
  const json = row('JSON.stringify(request?.value)');
  const method = row('target[request?.key](request?.value)');
  const bodies = {
    encode: `const content = {contentData: [${json}]}; return JSON.stringify({session: 1, content});`,
    nested: `return {contentData: [[${method}]]};`,
    first: `return {contentData: [first(), ${method}]};`,
    last: `return [${method}, first()];`,
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(bodies)) {
    const source = `export function run(request, first, target) { ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, 'staged-' + name + '.js');
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `staged-${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const observed = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const input of ['null', 'undefined', 'missing options', 'object']) {
        for (const fault of ['', 'eventId', 'options', 'type', 'callee', 'key', 'value', 'call', 'toJSON', 'earlier element']) {
          for (const replace of [false, true]) for (const setter of [false, true]) {
            assert.deepEqual(observeStaged(observed, input, fault, setter, replace),
              observeStaged(expected, input, fault, setter, replace), `${label}/${input}/${fault}/${setter}/${replace}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function compareRetainedLiteralInputs() {
  const right = 'const selected = node.name || "fallback";';
  const variants = {
    array: `${right} return ["start", "tag:" + saved, "name:" + selected, node.value];`,
    object: `let selected; if (node.ready) selected = node.name; else selected = "fallback";
      return {prefix: "start", diag: "tag:" + saved, name: selected, tail: node.value};`,
    nested: `${right} return [{diag: "tag:" + saved, name: selected}, node.value];`,
    computed: `let selected; switch (node.ready) { case 1: selected = node.name; break; default: selected = "fallback"; }
      return {["tag:" + saved]: node.value, name: selected};`,
    loop: `let selected = "initial"; for (let i = 0; i < node.size; i++) selected = node.name;
      return ["start", "tag:" + saved, "name:" + selected, node.value];`,
  };
  function observeRetained(run, ready, fault) {
    const trace = [];
    const failure = {};
    const mark = (event, value) => {
      trace.push(event);
      if (event === fault) throw failure;
      return value;
    };
    const node = {
      get ready() { return mark('ready', ready); },
      get size() { return mark('size', ready); },
      get name() { return mark('name', ready ? 'chosen' : ''); },
      get value() { return mark('value', 17); },
      get saved() {
        return mark('saved getter', {[Symbol.toPrimitive]() { return mark('saved coercion', 'payload'); }});
      },
    };
    try { return {trace, value: run(node)}; }
    catch (error) { assert.equal(error, failure); return {trace, threw: true}; }
  }
  let cases = 0;
  for (const [name, body] of Object.entries(variants)) for (const property of [false, true]) {
    const source = `export function run(node) { const saved = ${property ? 'node.saved' : '"Error"'}; ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const level of [0, 1, 2]) {
      const label = `retained-${name}-${property}-O${level}`;
      const input = join(root, label + '.js'), output = join(root, label), abc = output + '.abc';
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.equal(record.source_status, 0, `${label} ${JSON.stringify(record.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const ready of [0, 1, 2]) {
        const {trace} = observeRetained(expected, ready, null);
        for (const fault of [null, ...new Set(trace)]) {
          assert.deepEqual(observeRetained(actual, ready, fault), observeRetained(expected, ready, fault),
            `${label}/${ready}/${fault}`);
          ++cases;
        }
      }
    }
  }
  return cases;
}

async function compareNestedFieldCalls() {
  const selected = `first ? api.make('a', first?.id || '', tag) : ''`;
  const bodies = {
    array: `await client.submit([${selected}, api.make('b', Number(second?.id), tag), api.make('c', other?.id, tag)]);`,
    object: `try { return await client.submit({a: ${selected}, b: api.make('b', second?.id, tag)}); }
      catch (error) { return error; }`,
  };
  const load = text => import('data:text/javascript,' + encodeURIComponent(text));
  async function observe(run, enabled, value, fault, replace) {
    const trace = [];
    const failure = new Error('original fault');
    const event = (name, result) => {
      trace.push(name);
      if (name === fault) throw failure;
      return result;
    };
    const make = function (label, id, tag) {
      assert.equal(this, api);
      return event(`make ${label}`, [label, id, tag]);
    };
    const api = {get make() { return event('read make', make); }};
    const client = {get submit() {
      return event('read submit', async function (argument) {
        assert.equal(this, client);
        return event('submit', argument);
      });
    }};
    const first = enabled ? {get id() {
      if (replace) {
        Object.defineProperty(client, 'submit', {value: () => assert.fail('late submit lookup')});
        Object.defineProperty(api, 'make', {value: function (label, id, tag) {
          assert.notEqual(label, 'a', 'late first make lookup');
          return make.call(this, label, id, tag);
        }});
      }
      return event('first id', value);
    }} : null;
    const second = {get id() {
      return event('second id', {valueOf() { return event('coerce second id', 12); }});
    }};
    const other = {get id() { return event('other id', 17); }};
    try {
      const result = await run(client, api, first, second, other, 'tag');
      return {trace, result: result === failure ? 'caught' : JSON.stringify(result)};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, rejected: true};
    }
  }
  let comparisons = 0;
  for (const optimization of [1, 2]) for (const [name, body] of Object.entries(bodies)) {
    const source = `export async function run(client,api,first,second,other,tag) { ${body} }`;
    const expected = (await load(source)).run;
    const output = join(root, `nested-field-${name}-O${optimization}`);
    const input = output + '.js';
    const abc = output + '.abc';
    writeFileSync(input, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const actual = (await load(readFileSync(join(output, record.source), 'utf8'))).run;
    for (const enabled of [false, true]) for (const value of ['', 'chosen']) for (const replace of [false, true]) {
      const {trace} = await observe(expected, enabled, value, null, replace);
      for (const fault of [null, ...new Set(trace)]) {
        assert.deepEqual(await observe(actual, enabled, value, fault, replace),
          await observe(expected, enabled, value, fault, replace), `${name}/${enabled}/${value}/${replace}/${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

try {
  let checked = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export async function run(receiver, first, next) { ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 1, 2]) {
      const output = join(root, `${name}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
      const observed = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const selected of [undefined, null, false, 0, '', 'object'])
        for (const fault of [null, 'get consume', 'first call', 'first settle', 'next call', 'next settle', 'get value', 'consume settle']) {
          assert.deepEqual(await observe(observed, selected, fault), await observe(expected, selected, fault),
            `${name}/O${optimization}/${String(selected)}/${fault}`);
          checked++;
        }
    }
  }
  console.log(JSON.stringify({cases: checked, staged: await compareStagedObjects(),
    retained: await compareRetainedLiteralInputs(), nestedFieldCalls: await compareNestedFieldCalls()}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
