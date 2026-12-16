// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const provider = 'export let receiver; export function install(value) { receiver = value; }';
const bodies = {
  conditional: 'const token = input.flag ? input.left() : input.right(); input.note(); return receiver.store(token ?? "");',
  constant: 'const token = input.flag ? 0 : input.right(); input.note(); return receiver.store(token ?? "");',
  optional: 'const token = input.get()?.value; input.note(); return receiver.store(token ?? "");',
  chain: 'const token = input.flag ? input.left() : input.right(); input.note(); return receiver.store(token ?? "").then(input.next);',
  switch: 'let token; switch(input.flag) { case 0: token = input.left(); break; default: token = input.right(); } input.note(); return receiver.store(token ?? "");',
  inside: 'return receiver.store((input.flag ? input.left() : input.right()) ?? "");',
};

function observe(load, install, flag, token, fault) {
  const events = [];
  const failure = new Error('sentinel');
  const at = (site, value) => {
    events.push(site);
    if (site === fault) throw failure;
    return value;
  };
  const input = {
    get flag() { return at('flag', flag); },
    left() { return at('left', token); },
    right() { return at('right', token); },
    get() { return at('get', token == null ? token : {get value() { return at('value', token); }}); },
    note() { at('note'); },
    get next() { return at('next', value => at('callback', value)); },
  };
  const receiver = {
    get store() {
      at('property');
      // Any evaluation of the input after the member read sees this update.
      // A value already saved at its own selection must keep its old value.
      const old = token;
      token = 'after property read';
      return function (argument) {
        assert.equal(this, receiver);
        const result = {argument, before: old};
        Object.defineProperty(result, 'then', {
          get() {
            return at('then', function (next) {
              assert.equal(this, result);
              return at('continued', next(argument));
            });
          },
        });
        return at('store', result);
      };
    },
  };
  install(receiver);
  const value = load(input, error => ['caught', error === failure]);
  return {value, events};
}

async function observeCondition(make, generator, initial, enabled, fault) {
  const state = make(initial);
  const events = [];
  const failure = new Error('sentinel');
  const at = (site, value) => {
    events.push(site);
    if (site === fault) throw failure;
    return value;
  };
  const probe = {
    outerName() { return at('key', 'outer'); },
    get outer() {
      return at('callee', function (argument) {
        assert.equal(this, probe);
        return at('call', argument);
      });
    },
    get enabled() { return at('enabled', enabled); },
    get before() {
      at('before');
      state.replace('new value');
      Object.defineProperty(probe, 'outer', {value() { return at('replacement'); }});
    },
    get whenTrue() { return at('true arm'); },
    whenFalse(value) { return at('false arm', value); },
    caught(value, error) { return at('catch', [value, error === failure]); },
  };
  const result = state.run(probe);
  const value = generator ? [result.next(), result.next()] : await result;
  return {value, events, saved: state.read()};
}

async function checkConditionPrefixes(root) {
  let compared = 0;
  for (const mode of ['generator', 'async']) for (const computed of [false, true]) {
    const generator = mode === 'generator';
    const callee = computed ? 'probe[probe.outerName()]' : 'probe.outer';
    const decision = 'probe.enabled && (snapshot = saved, probe.before, snapshot === null)';
    const argument = `(${decision}) ? (probe.whenTrue, undefined) : probe.whenFalse(saved)`;
    const expression = `${callee}(${argument})`;
    const body = generator ? `yield ${expression}; return saved;` : `return ${expression};`;
    const name = `condition-prefix-${mode}-${computed ? 'computed' : 'named'}`;
    const fixture = join(root, name + '.mjs');
    writeFileSync(fixture, `export function make(initial) {
      let saved = initial;
      ${generator ? 'function*' : 'async function'} run(probe) {
        try { let snapshot; ${body} } catch (error) { return probe.caught(saved, error); }
      }
      return {run, read() { return saved; }, replace(value) { saved = value; }};
    }`);
    const original = (await import(pathToFileURL(fixture))).make;
    for (const opt of [0, 1, 2]) {
      const output = join(root, name + '-O' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).make;
      for (const initial of [null, undefined, 'old value']) for (const enabled of [false, true]) {
        for (const fault of [null, 'key', 'callee', 'enabled', 'before', 'true arm', 'false arm', 'call']) {
          assert.deepEqual(await observeCondition(actual, generator, initial, enabled, fault),
            await observeCondition(original, generator, initial, enabled, fault), `${name}/O${opt}/${fault}`);
          ++compared;
        }
      }
    }
  }
  return compared;
}

async function observeRetainedOperand(module, captured, initial, enabled, fault) {
  const events = [];
  const failure = new Error('sentinel');
  const at = (site, value) => {
    events.push(site);
    if (site === fault) throw failure;
    return value;
  };
  let current = initial;
  let field = 'before callee';
  const host = {
    get dispatch() {
      at('callee');
      current = 'changed by callee';
      field = 'after callee';
      return function (...operands) {
        at('invoke');
        const result = [this === host, operands];
        return fault === 'reject' ? Promise.reject(failure) : Promise.resolve(result);
      };
    },
  };
  const origin = () => {
    at('origin');
    return current == null ? current : {get flag() { return at('flag', current); }};
  };
  const input = {
    get allow() { return at('allow', enabled); },
    get field() { return at('field', field); },
    handle(error, value) { return at('catch', [error === failure, value]); },
  };
  const value = captured
    ? await module.make(host)('first', 'second', origin, input)
    : await module.run(host, 'first', 'second', origin, input);
  return {value, events};
}

async function checkRetainedOperands(root) {
  let compared = 0;
  for (const captured of [false, true]) for (const conditionalTest of [false, true]) {
    const condition = conditionalTest ? '(published && input.allow ? true : false)' : '!!published';
    const name = 'retained-operands-' + Number(captured) + '-' + Number(conditionalTest);
    const fixture = join(root, name + '.mjs');
    const params = ['first', 'second', 'origin', 'input'];
    if (!captured) params.unshift('host');
    const implementation = `async function run(${params.join(', ')}) {
      let observed = first;
      try {
        const published = origin()?.flag;
        observed = second;
        return await host.dispatch(first, second, ${condition} ? published : "", input.field ?? "");
      } catch (error) { return input.handle(error, observed); }
    }`;
    writeFileSync(fixture, captured
      ? `export function make(host) { return ${implementation}; }`
      : `export ${implementation}`);
    const original = await import(pathToFileURL(fixture));
    for (const opt of [0, 1, 2]) {
      const output = join(root, name + '-O' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const emitted = await import(pathToFileURL(join(output, record.source)));
      for (const initial of [null, undefined, false, 0, 'old value']) for (const enabled of [false, true]) {
        for (const fault of [null, 'origin', 'flag', 'callee', 'allow', 'field', 'invoke', 'reject']) {
          assert.deepEqual(await observeRetainedOperand(emitted, captured, initial, enabled, fault),
            await observeRetainedOperand(original, captured, initial, enabled, fault), `${name}/O${opt}/${fault}`);
          ++compared;
        }
      }
    }
  }
  return compared;
}

async function observeEagerArgument(run, item, value, fault) {
  const trace = [], token = {};
  const at = (site, result) => {
    trace.push(site);
    if (site === fault) throw token;
    return result;
  };
  const receiver = {
    get draw() {
      return at('draw.get', function (...args) {
        assert.equal(this, receiver);
        return at('draw.call', { finish() { return at('finish', args); } });
      });
    },
  };
  const data = {
    get value() {
      Object.defineProperty(receiver, 'draw', {
        value(...args) {
          assert.equal(this, receiver);
          return at('draw.replaced', { finish() { return at('finish', args); } });
        },
      });
      return at('value', value);
    },
    get mode() { return at('mode', 2); },
  };
  const input = {
    ready: true,
    get items() { return at('items', [item === 'none' ? null : { data: item === 'empty' ? null : data }]); },
    get index() { return at('index', 0); },
  };
  const host = {
    component() { return at('component', receiver); },
    caught(error) { assert.equal(error, token); return at('catch', 'caught'); },
  };
  try {
    return { trace, result: await run(host, input) };
  } catch (error) {
    assert.equal(error, token);
    return { trace, fault };
  }
}

async function checkEagerArguments(root) {
  const data = 'input.items[input.index]?.data';
  const comparison = `${data}?.value === 4`;
  const mode = `${data}?.mode`;
  const call = 'host.component().draw';
  const variants = {
    comparison: `const result = ${call}(${comparison}, ${mode}); return result.finish();`,
    nested: `const result = ${call}(Number(${mode}), ${comparison}, ${mode}); return result.finish();`,
    saved: `const value = ${comparison}; const result = ${call}(value, ${mode}); return result.finish();`,
    protected: `let value;
      try { value = ${comparison}; } catch (error) { return host.caught(error); }
      const result = ${call}(value, ${mode}); return result.finish();`,
  };
  let compared = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export async function run(host, input) {
      if (!input.ready) return null;
      ${body}
    }`;
    const fixture = join(root, `eager-argument-${name}.mjs`);
    writeFileSync(fixture, source);
    const original = (await import(pathToFileURL(fixture))).run;
    for (const opt of [0, 1, 2]) {
      const output = join(root, `eager-argument-${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const item of ['none', 'empty', 'present']) for (const value of [4, 0, '4', null]) {
        for (const fault of [null, 'component', 'draw.get', 'items', 'index', 'value', 'mode', 'draw.call', 'finish']) {
          assert.deepEqual(await observeEagerArgument(actual, item, value, fault),
            await observeEagerArgument(original, item, value, fault), `${name}/O${opt}/${item}/${fault}`);
          ++compared;
        }
      }
    }
  }
  return compared;
}

const root = mkdtempSync(join(tmpdir(), 'abcd-retained-phase-selection-'));
try {
  const retainedOperands = await checkRetainedOperands(root);
  writeFileSync(join(root, 'receiver.mjs'), provider);
  const originalProvider = await import(pathToFileURL(join(root, 'receiver.mjs')));
  let compared = 0;
  for (const [name, body] of Object.entries(bodies)) {
    const source = `import {receiver} from "./receiver.mjs";
      export function load(input, recover) { try { ${body} } catch (error) { return recover(error); } }`;
    const fixture = join(root, name + '.ts');
    const original = join(root, name + '.mjs');
    writeFileSync(fixture, source);
    writeFileSync(original, source);
    const expected = (await import(pathToFileURL(original))).load;
    for (const opt of name === 'inside' ? [1, 2] : [0, 1, 2]) {
      const output = join(root, name + '-O' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const generated = join(output, record.source);
      const binding = join(dirname(generated), 'receiver.mjs');
      writeFileSync(binding, provider);
      const {install} = await import(pathToFileURL(binding));
      const actual = (await import(pathToFileURL(generated))).load;
      for (const flag of [0, 1]) for (const token of [null, undefined, 0, false, 'token']) {
        for (const fault of [null, 'flag', 'left', 'right', 'get', 'value', 'note', 'property', 'store', 'then', 'next', 'callback']) {
          assert.deepEqual(observe(actual, install, flag, token, fault),
            observe(expected, originalProvider.install, flag, token, fault), `${name}/O${opt}/${fault}`);
          ++compared;
        }
      }
    }
  }
  console.log(JSON.stringify({compared, retainedOperands, conditionPrefixes: await checkConditionPrefixes(root),
    eagerArguments: await checkEagerArguments(root)}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
