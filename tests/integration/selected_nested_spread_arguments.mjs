// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler, scratch] = process.argv.slice(2);
const directory = mkdtempSync(join(scratch, 'abcd-selected-nested-spread-'));
const variants = [
  { name: 'member', left: 'hooks.first(model.base, model.tail?.tag)', right: 'model.head?.tag, hooks.second(5)' },
  { name: 'imported', left: 'List.first(model.base, model.tail?.tag)', right: 'model.head?.tag, Sink.second(5)', imported: true },
  { name: 'conditional', left: 'model.tail ? hooks.first() : hooks.second(0)', right: 'model.head ? hooks.first() : hooks.second(1)' },
  { name: 'depth', left: 'model.tail?.tag', right: 'model.head?.tag, ...[model.end?.tag]' },
  { name: 'retained', left: 'model.tail?.tag', right: 'model.head?.tag, hooks.second(5)', retained: true },
];

function fixture(variant, move = false) {
  const receiver = variant.imported ? 'Sink' : 'receiver';
  const outer = `${receiver}.save`;
  const inner = `[${variant.right}]`;
  const body = variant.retained
    ? `const spread = ${inner}; hooks.observe(spread); return ${outer}(${variant.left}, ...spread);`
    : move
      ? `const spread = ${inner}; return ${outer}(${variant.left}, ...spread);`
      : `return ${outer}(${variant.left}, ...${inner});`;
  return `${variant.imported ? "import { List, Sink } from './deps.mjs';\n" : ''}` +
    `export function run(receiver, model, hooks) { ${body} }\n`;
}

const load = file => import(pathToFileURL(file));
const iteratorProperty = Object.getOwnPropertyDescriptor(Array.prototype, Symbol.iterator);

async function observe(file, dependency, imported) {
  const { run } = await load(file);
  const rows = [];
  const sites = ['', 'save-get', 'base', 'tail-get', 'tail-value', 'first-call', 'head-value',
    'end-value', 'second-call', 'iterator-get', 'iterator-call', 'iterator-next', 'save-call'];
  for (let state = 0; state < 8; ++state) for (const fault of sites) {
    const trace = [];
    const error = { fault };
    const note = (event, result) => {
      trace.push(event);
      if (event === fault) throw error;
      return result;
    };
    let retained;
    let version = 0;
    const receiver = {
      get save() {
        note('save-get');
        const lookup = version;
        return function(...args) {
          assert.equal(this, receiver);
          return note('save-call', [lookup, args, retained?.length]);
        };
      },
      second(value) {
        assert.equal(this, receiver);
        return note('second-call', value);
      },
    };
    const hooks = {
      first(base, tag) {
        assert.equal(this, hooks);
        return note('first-call', [base, tag]);
      },
      second(value) {
        assert.equal(this, hooks);
        return note('second-call', value);
      },
      observe(array) { retained = array; note('observe'); },
    };
    const value = (name, data) => ({ get tag() { return note(`${name}-value`, data); } });
    const model = {
      get base() { return note('base', 13); },
      get tail() { ++version; return note('tail-get', state & 1 ? value('tail', null) : null); },
      get head() { return state & 2 ? value('head', 0) : undefined; },
      get end() { return state & 4 ? value('end', 'end') : undefined; },
    };
    if (imported) dependency.configure(hooks, receiver);
    let result;
    Object.defineProperty(Array.prototype, Symbol.iterator, { configurable: true, get() {
      note('iterator-get');
      return function () {
        note('iterator-call');
        const iterator = iteratorProperty.value.call(this);
        return { next() { return note('iterator-next', iterator.next()); } };
      };
    } });
    try { result = { value: run(receiver, model, hooks) }; }
    catch (failure) {
      if (failure !== error) throw failure;
      result = { fault };
    } finally { Object.defineProperty(Array.prototype, Symbol.iterator, iteratorProperty); }
    rows.push({ result, trace });
  }
  return rows;
}

function observeLiteralCall(make, member, early, fault) {
  const trace = [];
  const marker = {};
  const event = (name, result) => {
    trace.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const invoke = function (...values) {
    assert.equal(this, member ? hooks : undefined);
    return event('call', values);
  };
  const hooks = {
    get invoke() { return event('lookup', invoke); },
    fail(error) {
      if (error === marker) return event('caught', 'injected');
      if (error instanceof ReferenceError) return event('TDZ', 'uninitialized');
      throw error;
    },
  };
  function Entry(value) {
    assert.equal(new.target, Entry);
    this.value = event('construct', value);
  }
  const iterable = name => ({
    [Symbol.iterator]() {
      event(name + ' iterator');
      // The method reference must already be evaluated before this getter.
      Object.defineProperty(hooks, 'invoke', {value() { assert.fail('repeated method lookup'); }});
      let done = false;
      return {next() {
        event(name + ' next');
        const result = {done, value: name};
        done = true;
        return result;
      }};
    },
  });
  let result;
  const run = make(invoke, Entry, hooks, iterable('first'), iterable('second'), exposed => {
    if (early) result = exposed(7);
  });
  if (!early) result = run(7);
  return {result: Array.isArray(result) ? [result[0].value, result[1]] : result, trace};
}

function observeSelectedArguments(run, receiverForm, configure, state, fault) {
  const trace = [];
  const marker = {};
  const effect = (event, value) => {
    trace.push(event);
    if (event === fault) throw marker;
    return value;
  };
  function original(...args) {
    assert.equal(this, receiverForm === 'member' ? receiver : undefined);
    return effect('call', args);
  }
  let current = original;
  const receiver = { get consume() { return effect('lookup', current); } };
  Object.defineProperty(globalThis, 'selectedArgumentSink', {
    configurable: true, get() { return effect('lookup', current); },
  });
  if (configure) configure(current);
  const replace = () => {
    current = () => assert.fail('callee was read again after its arguments');
    if (configure) configure(current);
  };
  const hooks = {
    get first() { return effect('first', 1); },
    get last() { replace(); return effect('last', 9); },
    choose() { replace(); return effect('choose', state === 1 ? 12 : 0); },
    left() { return effect('left', 3); },
    right() { return effect('right', 7); },
  };
  const value = state === 2 ? undefined : { get tag() { replace(); return effect('tag', 5); } };
  const tail = {
    [Symbol.iterator]() {
      effect('iterator');
      let index = 0;
      return { next() {
        const done = index++ === 2;
        return { get done() { return effect('done', done); },
          get value() { return effect('value', index); } };
      } };
    },
  };
  try { return { trace, result: run(receiverForm === 'member' ? receiver : original, hooks, value, tail) }; }
  catch (error) {
    if (error !== marker) throw error;
    return { trace, fault };
  } finally { delete globalThis.selectedArgumentSink; }
}

try {
  let cases = 0;
  for (const variant of variants) {
    for (const opt of [0, 1, 2]) {
      const name = `${variant.name}-O${opt}`;
      const work = join(directory, name);
      mkdirSync(work);
      const dependency = join(work, 'deps.mjs');
      writeFileSync(dependency, 'export let List, Sink;\n' +
        'export function configure(list, sink) { List = list; Sink = sink; }\n');
      const imports = await load(dependency);
      const input = join(work, 'main.mjs');
      writeFileSync(input, fixture(variant));
      const abc = join(work, 'input.abc');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      const output = join(work, 'export');
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}: ${JSON.stringify(record)}`);
      const recovered = join(work, 'recovered.mjs');
      writeFileSync(recovered, readFileSync(join(output, record.source)));
      const expected = await observe(input, imports, variant.imported);
      const actual = await observe(recovered, imports, variant.imported);
      for (const [index, row] of actual.entries()) assert.deepEqual(row, expected[index], `${name} scenario ${index}`);
      if (!variant.retained) {
        const mutant = join(work, 'moved.mjs');
        writeFileSync(mutant, fixture(variant, true));
        assert.notDeepEqual(await observe(mutant, imports, variant.imported), expected);
      }
      cases += expected.length;
    }
  }
  for (const member of [false, true]) for (const opt of [0, 1, 2]) {
    const name = `literal-${member ? 'member' : 'value'}-spread-O${opt}`;
    const input = join(directory, name + '.mjs');
    const source = `export function make(invoke, Entry, hooks, first, second, expose) {
      const run = value => {
        try { return [new Entry(value), ${member ? 'hooks.invoke' : 'invoke'}(...a, ...b)]; }
        catch (error) { return hooks.fail(error); }
      };
      expose(run);
      let a = first, b = second;
      return run;
    }`;
    writeFileSync(input, source);
    const abc = join(directory, name + '.abc');
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    const output = join(directory, name);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name}: ${JSON.stringify(record?.source_failure)}`);
    const {make: actual} = await load(join(output, record.source));
    const {make: expected} = await load(input);
    for (const early of [false, true]) for (const fault of [undefined, 'construct', 'lookup',
      'first iterator', 'first next', 'second iterator', 'second next', 'call']) {
      assert.deepEqual(observeLiteralCall(actual, member, early, fault),
        observeLiteralCall(expected, member, early, fault), `${name}/${early}/${fault}`);
      ++cases;
    }
  }
  const selectedArguments = [
    ['boolean', 'hooks.first, hooks.choose() || 0, ...tail, hooks.last'],
    ['ternary', 'hooks.first, hooks.choose() ? hooks.left() : hooks.right(), ...tail, hooks.last'],
    ['optional', 'hooks.first, ...tail, value?.tag, hooks.last'],
  ];
  const callees = [['parameter', 'callee'], ['global', 'selectedArgumentSink'],
    ['imported', 'sink'], ['member', 'callee.consume']];
  let selectedCases = 0;
  for (const [form, callee] of callees) for (const [selection, args] of selectedArguments)
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const name = `selected-call-${form}-${selection}-${api}-O${opt}`;
      const work = join(directory, name);
      mkdirSync(work);
      const input = join(work, 'input.mjs');
      const deps = join(work, 'deps.mjs');
      writeFileSync(deps, 'export let sink; export function configure(value) { sink = value; }\n');
      const prefix = form === 'imported' ? `import { sink } from '${pathToFileURL(deps).href}';\n` : '';
      writeFileSync(input, prefix + `export function run(callee, hooks, value, tail) { return ${callee}(${args}); }\n`);
      const abc = join(work, 'input.abc');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      const output = join(work, 'export');
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}: ${JSON.stringify(record?.source_failure)}`);
      const { run: actual } = await load(join(output, record.source));
      const { run: expected } = await load(input);
      const configure = form === 'imported' ? (await load(deps)).configure : undefined;
      for (const state of [0, 1, 2]) for (const fault of [undefined, 'lookup', 'first', 'choose',
        'left', 'right', 'iterator', 'done', 'value', 'tag', 'last', 'call']) {
        assert.deepEqual(observeSelectedArguments(actual, form, configure, state, fault),
          observeSelectedArguments(expected, form, configure, state, fault), `${name}/${state}/${fault}`);
        ++selectedCases;
      }
    }
  cases += selectedCases;
  console.log(`${selectedCases} selected argument behavior comparisons`);
  console.log(`${cases} behavior comparisons`);
} finally {
  rmSync(directory, { recursive: true, force: true });
}
