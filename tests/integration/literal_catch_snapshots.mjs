// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const cases = {
  stable: 'state = first(); return [x, state, next()];',
  completed: 'state = first(); state = [x, state, next()]; return consume(state);',
  twice: 'state = first(); const one = [x, state, next()]; state = next(); return [one, x, next()];',
  nested: 'state = first(); return [[x, state, next()], [state, x]];',
  completedObject: `
    state = {fixed: 7, dynamic: x === null || x === undefined ? '' : x, tail: next()};
    try {
      consume(state);
      state = first();
      next();
    } catch (error) {
      return {state, error};
    }
    return [state];`,
};
const catchCase = (name, body) => `
export function ${name}(first, next, consume, x) {
  let state;
  try { ${body} } catch (error) { return {state, error}; }
}`;
const source = Object.entries(cases).map(([name, body]) => catchCase(name, body)).join('\n');
const crossingSource = catchCase('crossing', 'return [x, state = first(), next()];');
const computedSource = `export function computed(key, other, choice, left, right, tail) {
  let saved;
  try { return {[key]: choice ? (saved = left()) : right(), [other]: tail()}; }
  catch (error) { return [error, saved]; }
}`;
const importedKeysSource = `import {Fields} from './fields.mjs';
export function read(row) {
  try { return {[Fields.Name]: row?.name, [Fields.Tag]: row.tag ?? ''}; }
  catch (error) { return error; }
}
export function update(row, service, caught) {
  return async () => {
    try {
      if (row.title) {
        const value = {[Fields.Name]: row.name ?? '', [Fields.Tag]: row.tag ?? ''};
        await service.write(row.title, value);
      }
    } catch (error) { caught(error); }
  };
}`;
const computedKeyStages = [
  {name: 'computed-conditional', value: 'choose ? left.value : right.value',
    tail: '[Fields.second.name]: right.value', waits: false},
  {name: 'computed-logical', value: 'left.value || right.value',
    tail: 'tail: right.value', waits: false},
  {name: 'computed-after-await', value: 'choose ? left.value : right.value',
    tail: '[Fields.second.name]: right.value', waits: true},
];
const computedKeyStageSource = ({value, tail, waits}) => `
import {Fields} from './fields.mjs';
export ${waits ? 'async ' : ''}function run(prior, left, right, service, choose) {
  let state;
  try {
    ${waits ? 'await ' : ''}service(prior);
    state = {};
    const output = {[Fields.first.name]: ${value}, ${tail}};
    state = prior;
    return service(output);
  } catch (error) {
    return {state, error};
  }
}`;
const objectSnapshotsSource = `
export function flat(input) {
  let state = 0;
  try {
    return {left: input.left, right: (state = 1, input.right), tail: (state = 2, input.tail)};
  } catch (error) {
    return [state, error];
  }
}
export function nested(input) {
  let state = input;
  try {
    return {head: input.head, inner: {left: input.left, right: (state = input.next, input.right)}};
  } catch (error) {
    return [state, error];
  }
}`;
const prunedStageSource = (suspends) => `
export ${suspends ? 'async ' : ''}function run(first, next, consume, x) {
  let opened = false;
  let state;
  try {
    if (opened) { state = first(); return [x, state, next()]; }
    ${suspends ? 'await next(); state = first(); opened = true;' : 'state = next();'}
    return consume(state);
  } catch (error) { return {state, opened, error}; }
}`;
const spreadCases = {
  spread: 'return [...input.values()];',
  mixed: 'return [input.head(), ...input.values(), input.tail()];',
  twice: 'return [...input.values(), ...input.values()];',
  applied: 'return input.emit(input.head(), ...input.values(), input.tail());',
  computed: 'return input[key](...input.values());',
  length: 'return [...input.values(), input.length];',
  cleanup: 'return [...input.values()];',
  loop: 'for (const value of input.outer()) input.emit(value, ...input.values()); return state;',
};
const spreadSource = Object.entries(spreadCases).map(([name, body]) => `
export function ${name}(input, first, key) {
  let state;
  try { state = first(); ${body} } catch (error) { return {state, error}; }
  ${name === 'cleanup' ? 'finally { input.cleanup(); }' : ''}
}`).join('\n');
const crossingSpreadSource = `export function run(input, first) {
  let state;
  try { return [...(state = first()), ...input.values()]; } catch (error) { return {state, error}; }
}`;
const crossingBufferSource = `export function run(input, first) {
  const saved = first();
  let state;
  try { return [7, input.length, ...(state = saved, input.values())]; }
  catch (error) { return {state, error}; }
}`;

// The pinned compiler puts the cleanup copies on the two return paths inside
// their original try ranges. A throw from either copy follows its encoded
// catch entry, including the last cleanup copy on the rethrow path.
function compiledCleanup(input, first) {
  let state;
  try {
    try {
      state = first();
      const result = [...input.values()];
      input.cleanup();
      return result;
    } catch (error) {
      const result = {state, error};
      input.cleanup();
      return result;
    }
  } catch (error) {
    input.cleanup();
    throw error;
  }
}

function observe(fn, value, failure, inheritedSetter) {
  const error = new Error('original exception');
  let events = '', calls = 0, setterCalls = 0, consumed, result;
  function observeEvent(name) {
    events += `${name} `;
    if (name === failure) throw error;
  }
  const first = () => { observeEvent('first'); return value; };
  const next = () => { observeEvent(`next${++calls}`); return calls; };
  const consume = array => { consumed = array; observeEvent('consume'); return array; };
  const original = Object.getOwnPropertyDescriptor(Array.prototype, '0');
  try {
    if (inheritedSetter) Object.defineProperty(Array.prototype, '0', {
      configurable: true, set() { ++setterCalls; },
    });
    result = fn(first, next, consume, 19);
  } finally {
    if (inheritedSetter) {
      if (original) Object.defineProperty(Array.prototype, '0', original);
      else delete Array.prototype[0];
    }
  }
  assert.equal(setterCalls, 0);
  if (!Array.isArray(result)) {
    assert.equal(result.error, error);
    return {events, state: result.state, same: consumed !== undefined && result.state === consumed};
  }
  return {events, result, descriptors: Object.getOwnPropertyDescriptors(result), same: result === consumed};
}

function observeObject(fn, fault) {
  const error = new Error('initializer');
  const events = [];
  const next = {};
  const input = new Proxy({}, {get(target, key) {
    events.push(key);
    if (key === fault) throw error;
    return key === 'next' ? next : key;
  }});
  const result = fn(input);
  if (!Array.isArray(result)) return {events, result};
  const [state, caught] = result;
  assert.equal(caught, error);
  return {events, state: state === input ? 'input' : state === next ? 'next' : state};
}

async function observePrunedStage(run, fault) {
  const events = [];
  const marker = new Error('stage fault');
  const at = (name, value) => {
    events.push(name);
    if (fault === name) throw marker;
    return value;
  };
  const result = await run(
    () => at('first', 17),
    () => at('next', fault === 'resume' ? Promise.reject(marker) : 23),
    state => at('consume', state),
    41,
  );
  if (result && typeof result === 'object') {
    assert.equal(result.error, marker);
    const {state, opened} = result;
    return {events, state, opened};
  }
  return {events, result};
}

function observeSpread(fn, mode, fault, shadowIterator) {
  const error = new Error('original exception');
  const state = {saved: true, [Symbol.iterator]() { return {next: () => ({done: true})}; }};
  let events = '', arraysIterated = 0;
  const at = (event, value) => {
    events += `${event} `;
    if (fault === event) throw error;
    return value;
  };
  const values = {
    get [Symbol.iterator]() {
      return at('iterator-get', mode === 'noniterable' ? undefined : function () {
        assert.equal(this, values);
        let n = 0;
        return at('iterator-call', {
          get next() {
            return at('next-get', function () {
              const index = n++;
              return at(`next${index}`, {
                get done() { return at(`done${index}`, mode === 'empty' || index === 2); },
                get value() { return at(`value${index}`, index === 0 ? -0 : NaN); },
              });
            });
          },
          return() { return at('close', {}); },
        });
      });
    },
  };
  const input = {
    head() { assert.equal(this, input); return at('head', 7); },
    tail() { assert.equal(this, input); return at('tail', 9); },
    cleanup() { assert.equal(this, input); at('cleanup', undefined); },
    outer() {
      let done = false;
      return {[Symbol.iterator]() {
        return at('outer-iterator', {
          next() {
            const result = at('outer-next', {done, value: 13});
            done = true;
            return result;
          },
          return() { return at('outer-close', {}); },
        });
      }};
    },
    get length() { return at('length', 11); },
    get values() { return at('values-get', function () {
      assert.equal(this, input);
      Object.defineProperty(input, 'emit', {get() { throw new Error('member was reread'); }});
      return at('values-call', values);
    }); },
    get emit() { return at('member', function (...args) {
      assert.equal(this, input);
      return at('call', args);
    }); },
  };
  const key = {[Symbol.toPrimitive]() { return at('key', 'emit'); }};
  const original = Object.getOwnPropertyDescriptor(Array.prototype, Symbol.iterator);
  let result, thrown;
  try {
    if (shadowIterator) Object.defineProperty(Array.prototype, Symbol.iterator, {
      configurable: true, get() { ++arraysIterated; throw error; },
    });
    result = fn(input, () => at('first', state), key);
  } catch (failure) {
    thrown = failure;
  } finally {
    if (shadowIterator) Object.defineProperty(Array.prototype, Symbol.iterator, original);
  }
  assert.equal(arraysIterated, 0);
  if (thrown) { assert.equal(thrown, error); return {events, thrown: true}; }
  if (Array.isArray(result)) return {events, result, properties: Object.getOwnPropertyDescriptors(result)};
  if (result === state) return {events, returned: 'state'};
  assert.ok(result.error === error || result.error instanceof TypeError);
  assert.ok(result.state === undefined || result.state === state);
  return {events, error: result.error === error ? 'original' : 'TypeError', initialized: result.state === state};
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-literal-catch-'));
const fieldsModule = 'export const Fields = {};';
async function loadImportedKeys(path, text) {
  const fields = join(dirname(path), 'fields.mjs');
  writeFileSync(fields, fieldsModule);
  writeFileSync(path, text);
  return {source: await import(pathToFileURL(path)), fields: (await import(pathToFileURL(fields))).Fields};
}
async function observeImportedKeys({source, fields}, fault, name) {
  const events = [];
  const marker = new Error('field failed');
  const record = (event, value) => {
    events.push(event);
    if (event === fault) throw marker;
    return value;
  };
  for (const key of ['Name', 'Tag']) Object.defineProperty(fields, key, {
    configurable: true, get() { return record(`key:${key}`, key); },
  });
  const row = {
    get title() { return record('title', 'id'); },
    get name() { return record('name', name); },
    get tag() { return record('tag', undefined); },
  };
  let saved, error;
  const service = {get write() {
    return record('reference', function(id, value) {
      assert.equal(this, service);
      saved = record('write', {id, value});
    });
  }};
  await source.update(row, service, caught => { error = caught; })();
  assert.ok(error === undefined || error === marker);
  return {events, saved, caught: error === marker};
}
async function observeComputedKeyStage({source, fields}, fault, choose) {
  const events = [];
  const error = new Error('stage failure');
  const prior = {previous: true};
  const mark = (event, value) => {
    events.push(event);
    if (event === fault) throw error;
    return value;
  };
  for (const key of ['first', 'second']) {
    Object.defineProperty(fields, key, {
      configurable: true, get() {
        return mark(key, {get name() { return mark(`${key}.name`, key); }});
      },
    });
  }
  const left = {get value() { return mark('left', choose ? 3 : 0); }};
  const right = {get value() { return mark('right', 5); }};
  const service = value => mark(value === prior ? 'before' : 'after', value);
  const result = await source.run(prior, left, right, service, choose);
  if (events.includes(fault)) {
    assert.equal(result.error, error);
    if (fault === 'before') assert.equal(result.state, undefined);
    else if (fault === 'after') assert.equal(result.state, prior);
    else assert.deepEqual(result.state, {});
    return {events, caught: true};
  }
  return {events, result};
}
function decompile(name, text, api, optimize) {
  const input = join(directory, `${name}.js`);
  const output = join(directory, `${name}-api${api}-O${optimize}`);
  const abc = `${output}.abc`;
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    `--target-api-version=${api}`, `--opt-level=${optimize}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--value-source']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  return {output, row: manifest.records.find(record => record.source_status !== 2)};
}

try {
  const oracle = await import('data:text/javascript,' + encodeURIComponent(source));
  const crossingOracle = await import('data:text/javascript,' + encodeURIComponent(crossingSource));
  const objectOracle = await import('data:text/javascript,' + encodeURIComponent(objectSnapshotsSource));
  const spreadOracle = await import('data:text/javascript,' + encodeURIComponent(spreadSource));
  const crossingSpreads = [
    // ArrayInitializationError::kSharedOperand and kCatchStaging, respectively.
    {label: 'crossing-spread', text: crossingSpreadSource, before: 'first', cause: 11},
    {label: 'crossing-buffer', text: crossingBufferSource, before: 'length', cause: 12},
  ];
  const importedKeysOracle = await loadImportedKeys(join(directory, 'keys-oracle.mjs'), importedKeysSource);
  let comparisons = 0, spreadComparisons = 0, objectComparisons = 0, prunedComparisons = 0;
  let computedKeyComparisons = 0;
  for (const api of [12, 18]) for (const optimize of [0, 1, 2]) {
    const importedKeys = decompile('imported-keys', importedKeysSource, api, optimize);
    assert.ok(importedKeys.row?.source_complete, JSON.stringify(importedKeys.row));
    const importedSource = join(importedKeys.output, importedKeys.row.source);
    const importedActual = await loadImportedKeys(join(dirname(importedSource), 'keys-recovered.mjs'),
      readFileSync(importedSource, 'utf8'));
    for (const fault of [undefined, 'key:Name', 'name', 'key:Tag', 'tag', 'reference', 'write']) {
      for (const name of [null, 'present']) assert.deepEqual(
        await observeImportedKeys(importedActual, fault, name),
        await observeImportedKeys(importedKeysOracle, fault, name));
    }
    for (const fixture of computedKeyStages) {
      const text = computedKeyStageSource(fixture);
      const {row, output} = decompile(fixture.name, text, api, optimize);
      assert.ok(row?.source_complete, JSON.stringify(row));
      const oracle = await loadImportedKeys(
        join(directory, `${fixture.name}-oracle-${api}-${optimize}.mjs`), text);
      const recovered = join(output, row.source);
      const actual = await loadImportedKeys(join(dirname(recovered), 'stage-recovered.mjs'),
        readFileSync(recovered, 'utf8'));
      for (const choose of [false, true]) {
        for (const fault of [undefined, 'before', 'first', 'first.name', 'left', 'right', 'second',
          'second.name', 'after']) {
          assert.deepEqual(await observeComputedKeyStage(actual, fault, choose),
            await observeComputedKeyStage(oracle, fault, choose), `${fixture.name} API${api} O${optimize} ${fault}`);
          ++computedKeyComparisons;
        }
      }
    }
    const computed = decompile('computed-catch', computedSource, api, optimize);
    assert.ok(computed.row);
    if (!computed.row.source_complete) {
      assert.equal(computed.row.source_failure?.class, 'unproved', JSON.stringify(computed.row));
      assert.equal(computed.row.source_failure?.evaluation?.input_check, 8, JSON.stringify(computed.row));
    }
    const {output, row} = decompile('literals', source, api, optimize);
    assert.ok(row?.source_complete && row.method_positions, JSON.stringify(row));
    const actual = await import(pathToFileURL(join(output, row.source)).href);
    for (const name of Object.keys(cases)) {
      for (const value of [undefined, 0, -0, NaN, null, {value: 7}]) {
        for (const failure of [undefined, 'first', 'next1', 'next2', 'next3', 'consume']) {
          for (const setter of [false, true]) {
            assert.deepEqual(observe(actual[name], value, failure, setter),
              observe(oracle[name], value, failure, setter), `${name} API${api} O${optimize} ${failure}`);
            ++comparisons;
          }
        }
      }
    }

    // The state update splits the original throws into two different snapshots.
    const crossing = decompile('crossing', crossingSource, api, optimize);
    const value = {value: 7};
    assert.equal(observe(crossingOracle.crossing, value, 'first', true).state, undefined);
    assert.equal(observe(crossingOracle.crossing, value, 'next1', true).state, value);
    if (crossing.row?.source_complete) {
      const recovered = await import(pathToFileURL(join(crossing.output, crossing.row.source)).href);
      for (const fault of [undefined, 'first', 'next1']) {
        assert.deepEqual(observe(recovered.crossing, value, fault, true),
          observe(crossingOracle.crossing, value, fault, true));
      }
    } else {
      const literalStagedStorage = 8; // EvaluationInputCheck::kLiteralStagedStorage
      assert.equal(crossing.row?.source_failure?.evaluation?.input_check,
        literalStagedStorage, JSON.stringify(crossing.row));
    }

    const objects = decompile('object-snapshots', objectSnapshotsSource, api, optimize);
    assert.ok(objects.row?.source_complete, JSON.stringify(objects.row));
    const objectActual = await import(pathToFileURL(join(objects.output, objects.row.source)).href);
    for (const [name, keys] of [['flat', ['left', 'right', 'tail']], ['nested', ['head', 'left', 'next', 'right']]]) {
      for (const fault of [undefined, ...keys]) {
        assert.deepEqual(observeObject(objectActual[name], fault), observeObject(objectOracle[name], fault),
          `${name} API${api} O${optimize} ${fault}`);
        ++objectComparisons;
      }
    }

    for (const suspends of [false, true]) {
      const name = suspends ? 'async-pruned-stage' : 'pruned-stage';
      const text = prunedStageSource(suspends);
      const oracle = await import('data:text/javascript,' + encodeURIComponent(text));
      const pruned = decompile(name, text, api, optimize);
      assert.ok(pruned.row?.source_complete, JSON.stringify(pruned.row));
      const actual = await import(pathToFileURL(join(pruned.output, pruned.row.source)).href);
      const faults = suspends ? [undefined, 'next', 'resume', 'first', 'consume'] : [undefined, 'next', 'consume'];
      for (const fault of faults) {
        assert.deepEqual(await observePrunedStage(actual.run, fault), await observePrunedStage(oracle.run, fault),
          `${name} API${api} O${optimize} ${fault}`);
        ++prunedComparisons;
      }
    }

    const spreads = decompile('spreads', spreadSource, api, optimize);
    assert.ok(spreads.row?.source_complete && spreads.row.method_positions, JSON.stringify(spreads.row));
    const spreadActual = await import(pathToFileURL(join(spreads.output, spreads.row.source)).href);
    for (const name of Object.keys(spreadCases)) for (const mode of ['filled', 'empty', 'noniterable']) {
      for (const fault of [undefined, 'first', 'head', 'tail', 'member', 'key', 'values-get', 'values-call',
        'iterator-get', 'iterator-call', 'next-get', 'next0', 'next1', 'done0', 'value0', 'length', 'call', 'cleanup',
        'outer-iterator', 'outer-next']) {
        const expected = name === 'cleanup' && fault === 'cleanup' ? compiledCleanup : spreadOracle[name];
        for (const shadow of [false, true]) {
          assert.deepEqual(observeSpread(spreadActual[name], mode, fault, shadow),
            observeSpread(expected, mode, fault, shadow), `${name} API${api} O${optimize} ${mode} ${fault}`);
          ++spreadComparisons;
        }
      }
    }
    for (const {label, text, before, cause} of crossingSpreads) {
      const original = await import('data:text/javascript,' + encodeURIComponent(text));
      const {row, output} = decompile(label, text, api, optimize);
      assert.equal(observeSpread(original.run, 'filled', before, true).initialized, false);
      assert.equal(observeSpread(original.run, 'filled', 'values-get', true).initialized, true);
      if (row?.source_complete) {
        const recovered = await import(pathToFileURL(join(output, row.source)).href);
        for (const fault of [undefined, before, 'values-get']) {
          assert.deepEqual(observeSpread(recovered.run, 'filled', fault, true),
            observeSpread(original.run, 'filled', fault, true));
        }
      } else {
        assert.ok(row?.source_failure?.causes.some(entry =>
          entry.domain === 'abcd::source::ArrayInitializationError' && entry.value === cause),
        JSON.stringify(row));
      }
    }
  }
  console.log(`${comparisons} native literal catch comparisons and four crossing snapshot checks`);
  console.log(`${spreadComparisons} native spread catch comparisons`);
  console.log(`${objectComparisons} staged object catch comparisons`);
  console.log(`${computedKeyComparisons} computed key catch comparisons`);
  console.log(`${prunedComparisons} catch comparisons with unreachable stage boundaries`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
