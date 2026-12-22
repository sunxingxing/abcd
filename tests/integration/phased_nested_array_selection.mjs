// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {basename, dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const selected = '[input.field, ...(list?.map(x => x.id) ?? [])]';
const bare = '[input.field, ...list.map(x => x.id)]';
const selectedElement = '{rows: [...list.map(x => x.id), {n: flag || input.field}]}';
const cases = {
  spreadChoice: [`return [tag, ...(input.field === 11 && flag
    ? [7, 9, input.other ? 'a' : 'b'] : [])];`, [0, 1, 2], false],
  indexedCall: [`return [input.field, tag, (list?.label ?? 'fallback').toString(),
    flag ? input.other : tag];`, [0, 1, 2], true],
  savedNullishRead: [`return [{text: 'item:' + input.field +
    (list?.label ?? input.other) + '!'}, tag];`, [0, 1, 2], true],
  nested: [`return target.consume([tag, ${selected}]);`, [1, 2], true],
  distinct: [`return target.consume([flag ? input.other : tag, ${selected}]);`, [1, 2], true],
  flat: [`return target.consume(${selected});`, [1, 2], true],
  separate: [`const inner = ${selected}; return target.consume([tag, inner]);`, [1, 2], true],
  unconditional: [`return target.consume([tag, ${bare}]);`, [0, 1, 2], false],
  element: [`return target.consume(${selectedElement});`, [0, 1, 2], false],
  elementFields: [`return target.consume({title: input.field,
    rows: [...list.map(x => x.id), {n: flag || tag, m: flag && input.other}]});`, [0, 1, 2], false],
  savedElement: [`const saved = ${selectedElement}; return target.consume(saved);`, [0, 1, 2], false],
};

function fixture(body) {
  return `export function run(target, tag, input, list, fail, flag) {
    try { ${body} } catch (error) { return fail(error); }
  }`;
}

function observe(run, state, flag, failure) {
  const events = [], marker = {};
  const event = (name, value) => {
    events.push(name);
    if (failure === name) throw marker;
    return value;
  };
  const value = {get id() { return event('id read', 19); }};
  const iterable = {[Symbol.iterator]() {
    event('iterator acquisition');
    let done = false;
    return {next() {
      event('iterator step');
      if (done) return {done: true};
      done = true;
      return {get done() { return event('done read', false); },
        get value() { return event('value read', 19); }};
    }};
  }};
  const list = {get label() {
    return event('label read', state === 'empty result' ? null : flag ? 0 : false);
  }, get map() {
    event('map lookup');
    return function (callback) {
      assert.equal(this, list);
      event('map call');
      assert.equal(callback(value), 19);
      return state === 'empty result' ? null : iterable;
    };
  }};
  const target = {get consume() {
    return event('callee lookup', function (result) {
      assert.equal(this, target);
      return event('callee call', result);
    });
  }};
  const input = {
    get field() {
      Object.defineProperty(target, 'consume', {value() { return event('replacement'); }});
      return event('inner field', 11);
    },
    get other() { return event('outer selection', 13); },
  };
  const result = run(target, 7, input, state === 'absent' ? null : list,
    error => event('catch', error), flag);
  if (events.includes('catch')) assert.equal(result, marker);
  return {events, result: result === marker ? 'caught' : result};
}

// The callee is a live import. Rebinding it during argument evaluation
// distinguishes the original snapshot from a lookup delayed until invocation.
function observeImportedCallees(run, set, preferred, text, fault) {
  const events = [], marker = {}, token = {};
  const event = name => {
    events.push(name);
    if (name === fault) throw marker;
  };
  const expand = name => function (value) {
    assert.equal(this, undefined);
    event(name);
    return {
      [Symbol.iterator]() {
        event(name + ' iterator');
        let done = false;
        return {next() {
          event(name + ' next');
          if (done) return {done: true};
          done = true;
          return {done: false, value};
        }};
      },
    };
  };
  const convert = function (value) {
    assert.equal(this, undefined);
    event('convert');
    return value === 'duplicate' ? token : value.toUpperCase();
  };
  set(expand('first expand'), convert);
  const input = {
    get first() { event('first'); set(expand('second expand'), convert); return preferred ? token : ''; },
    get second() { event('fallback'); return 'fallback value'; },
    get third() { event('third'); set(expand('late expand'), expand('late convert')); return text; },
  };
  const value = run(input, error => {
    assert.equal(error, marker);
    event('caught');
  });
  return {events, value: value.map(item => item === token ? 'token' : item)};
}

async function checkImportedCallees(directory) {
  const source = join(directory, 'imported-callees.mjs');
  const dependency = 'spread-dependency.mjs';
  const bindings = `export let expand, convert;
    export function set(nextExpand, nextConvert) { expand = nextExpand; convert = nextConvert; }`;
  const fixture = `import {expand, convert} from './${dependency}';
    export function run(input, report) {
      let result = [];
      try {
        result.push(...expand(input.first || input.second));
        result.push(...expand(convert(input.third || '')));
        result = [...new Set(result)];
      } catch (error) {
        report(error);
      }
      return result;
    }`;
  writeFileSync(source, fixture);
  writeFileSync(join(directory, dependency), bindings);
  const importFile = path => import(pathToFileURL(path));
  const {run: original} = await importFile(source);
  const {set: setOriginal} = await importFile(join(directory, dependency));
  const {run: delayed} = await asModule(fixture
    .replace(`'./${dependency}'`, JSON.stringify(pathToFileURL(join(directory, dependency)).href))
    .replace('result.push(...expand(input.first || input.second));',
      'const value = input.first || input.second; result.push(...expand(value));'));
  assert.notDeepEqual(observeImportedCallees(delayed, setOriginal, true, 'duplicate'),
    observeImportedCallees(original, setOriginal, true, 'duplicate'));

  let compared = 0;
  for (const opt of [0, 1, 2]) {
    const output = join(directory, `imported-callees-O${opt}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
      `--opt-level=${opt}`, `--output=${output}.abc`, source]);
    execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `imported callees O${opt}: ${JSON.stringify(record?.source_failure)}`);
    const recoveredPath = join(output, record.source);
    const importedPath = join(dirname(recoveredPath), dependency);
    writeFileSync(importedPath, bindings);
    const {run: recovered} = await importFile(recoveredPath);
    const {set: setRecovered} = await importFile(importedPath);
    for (const preferred of [true, false]) for (const text of ['', 'duplicate', 'message']) {
      const {events} = observeImportedCallees(original, setOriginal, preferred, text);
      for (const fault of new Set([undefined, ...events])) {
        assert.deepEqual(observeImportedCallees(recovered, setRecovered, preferred, text, fault),
          observeImportedCallees(original, setOriginal, preferred, text, fault),
          `imported callees O${opt}: ${preferred} / ${text} / ${fault}`);
        ++compared;
      }
    }
  }
  console.log(`${compared} imported callee behavior comparisons`);
}

async function observeNestedImportedCall(run, set, flag, present, fault) {
  const events = [], marker = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  set(function (input) {
    assert.equal(this, undefined);
    return event('original call', input ?? 'absent');
  });
  const input = present ? {get parameters() {
    set(() => event('replacement call', 'replacement'));
    return event('argument read', 'payload');
  }} : null;
  const target = {get consume() {
    return event('lookup', function ({wants}) {
      assert.equal(this, target);
      return event('consume', wants[0] === input ? 'same input' : wants[0]);
    });
  }};
  const result = await run(target, flag, input, error => {
    assert.equal(error, marker);
    return event('catch', 'caught');
  });
  return {events, result};
}

async function checkNestedImportedCall(directory) {
  const filename = 'nested-imported-call.mjs', dependency = 'nested-import-dependency.mjs';
  const source = join(directory, filename);
  const fixture = `import {make} from './${dependency}';
    export async function run(target, flag, input, report) {
      try { return await target.consume({wants: [flag ? make(input?.parameters) : input]}); }
      catch (error) { return report(error); }
    }`;
  const bindings = name => `import {run} from './${name}';
    export const events = [];
    export const early = run({
      get consume() { events.push('lookup'); return () => events.push('consume'); }
    }, true, {
      get parameters() { events.push('argument read'); }
    }, error => error.name);
    export let make;
    export function set(fn) { make = fn; }`;
  writeFileSync(source, fixture);
  const loadBindings = async (path, name) => {
    writeFileSync(path, bindings(name));
    const module = await import(pathToFileURL(path));
    assert.equal(await module.early, 'ReferenceError');
    assert.deepEqual(module.events, ['lookup']);
    return module.set;
  };
  const setOriginal = await loadBindings(join(directory, dependency), filename);
  const {run: original} = await import(pathToFileURL(source));
  const {run: delayed} = await asModule(fixture
    .replace(`'./${dependency}'`, JSON.stringify(pathToFileURL(join(directory, dependency)).href))
    .replace('make(input?.parameters)', '((value) => make(value))(input?.parameters)'));
  const originalOrder = await observeNestedImportedCall(original, setOriginal, true, true);
  assert.deepEqual(originalOrder, {events: ['lookup', 'argument read', 'original call', 'consume'], result: 'payload'});
  assert.notDeepEqual(await observeNestedImportedCall(delayed, setOriginal, true, true), originalOrder);

  let compared = 0;
  for (const opt of [0, 1, 2]) {
    const output = join(directory, `nested-imported-call-O${opt}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${opt}`, `--output=${output}.abc`, source]);
    execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `nested imported call O${opt}: ${JSON.stringify(record?.source_failure)}`);
    const recoveredPath = join(output, record.source);
    const setRecovered = await loadBindings(join(dirname(recoveredPath), dependency), basename(recoveredPath));
    const {run: recovered} = await import(pathToFileURL(recoveredPath));
    for (const flag of [true, false]) for (const present of [true, false]) {
      const {events} = await observeNestedImportedCall(original, setOriginal, flag, present);
      for (const fault of [undefined, ...events]) {
        assert.deepEqual(await observeNestedImportedCall(recovered, setRecovered, flag, present, fault),
          await observeNestedImportedCall(original, setOriginal, flag, present, fault),
          `nested imported call O${opt}: ${flag} / ${present} / ${fault}`);
        ++compared;
      }
    }
  }
  console.log(`${compared} nested imported call behavior comparisons and two cyclic TDZ checks`);
}

const directory = mkdtempSync(join(process.cwd(), 'abcd-phased-nested-array-'));
let compared = 0;
try {
  const {run: nested} = await asModule(fixture(cases.nested[0]));
  const {run: separate} = await asModule(fixture(cases.separate[0]));
  assert.notDeepEqual(observe(nested, 'present', true), observe(separate, 'present', true));
  // The field getter replaces consume. Only a completed argument built
  // before the member read should observe the replacement.
  const {run: element} = await asModule(fixture(cases.element[0]));
  const {run: savedElement} = await asModule(fixture(cases.savedElement[0]));
  assert.equal(observe(element, 'present', false).events.at(-1), 'callee call');
  assert.equal(observe(savedElement, 'present', false).events.at(-1), 'replacement');
  for (const [name, [body, options, canSkip]] of Object.entries(cases)) {
    const text = fixture(body);
    const {run: original} = await asModule(text);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, text);
    for (const opt of options) {
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name} O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await asModule(readFileSync(join(output, record.source)));
      for (const state of canSkip ? ['present', 'absent', 'empty result'] : ['present']) {
        for (const flag of [true, false]) {
          const {events} = observe(original, state, flag);
          for (const failure of new Set([undefined, ...events])) {
            assert.deepEqual(observe(recovered, state, flag, failure), observe(original, state, flag, failure),
              `${name} O${opt} ${state} ${flag} ${failure}`);
            ++compared;
          }
        }
      }
    }
  }
  console.log(`${compared} nested array selection behavior comparisons`);
  await checkImportedCallees(directory);
  await checkNestedImportedCall(directory);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
