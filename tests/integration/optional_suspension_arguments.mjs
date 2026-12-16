// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(tmpdir(), 'abcd-optional-suspension-'));

async function observe(module, form, mode, fault) {
  const trace = [];
  const marker = {};
  const value = {};
  const event = (name, result) => {
    trace.push(name);
    if (fault === name) throw marker;
    return result;
  };
  const thenable = { get then() {
    event('get then');
    return function (resolve, reject) {
      assert.equal(this, thenable);
      event('then');
      if (mode === 'reject') reject(marker);
      else resolve(value);
    };
  } };
  const encode = result => result === marker ? 'marker' : result === value ? 'value' : result === thenable ? 'thenable' : result;
  const check = function (input, ...args) {
    assert.equal(this, hooks);
    assert.equal(input, value);
    if (args.length) assert.equal(args[0], 7);
    return event('call', mode === 'false' ? false : mode === 'value' ? value : thenable);
  };
  let current = () => assert.fail('method looked up before argument preparation');
  const hooks = {get check() { return event('lookup', current); }};
  const items = {
    get() {
      assert.equal(this, items);
      current = mode === 'missing' ? undefined : mode === 'null' ? null : mode === 'noncallable' ? 0 : check;
      return event('prepare', value);
    },
    add() { assert.equal(this, items); return event('extra', 7); },
  };
  const state = {
    get items() { return event('items', items); },
    get hooks() { return event('hooks', hooks); },
    get key() { return event('key', 'check'); },
    set open(next) { assert.equal(next, false); event('store'); },
    report(result) { assert.equal(this, state); trace.push(['report', encode(result)]); event('reported'); },
    caught(error) { assert.equal(this, state); trace.push(['caught', error === marker ? 'marker' : error.name]); return 'caught'; },
  };
  const run = module.make ? module.make(state) : () => module.run(state);
  let result;
  try {
    if (form === 'yield') {
      const generator = run();
      const first = generator.next();
      trace.push(['yielded', encode(first.value), first.done]);
      result = generator.next(value).value;
    } else if (form === 'sync') result = run();
    else {
      const operation = run();
      trace.push('returned promise');
      queueMicrotask(() => trace.push('external microtask'));
      result = await operation;
    }
    return {trace, result: encode(result)};
  } catch (error) {
    if (error !== marker && !(error instanceof TypeError)) throw error;
    return {trace, failure: error === marker ? 'marker' : error.name};
  }
}

async function checkSavedOptionalResults() {
  const access = 'receiver?.run?.({code: input.code, kind: (saved = input.kind), tag})';
  const cases = {
    handlerRead: `try {
      saved = input.before;
      const out = await ${access};
      return out ? input.yes(out) : input.no();
    } catch (error) { return input.report(error, saved); }`,
    handlerChange: `try {
      saved = input.before;
      const out = await ${access};
      saved = input.after;
      if (out) return input.yes(out);
      return input.no();
    } catch (error) { return input.report(error, saved); }`,
    nested: `try {
      if (input.live) {
        saved = input.before;
        try {
          const out = await ${access};
          saved = input.after;
          return out ? input.yes(out) : input.no();
        } catch (error) { return input.report(error, saved); }
      }
      return tag;
    } catch (error) { return input.rethrow(error, saved); }`,
    retained: `try {
      let out = tag;
      if (input.active) {
        saved = input.before;
        out = await ${access};
        saved = input.after;
      }
      input.yes(out);
      return out;
    } catch (error) { return input.report(error, saved); }`,
  };
  const traceRun = async (run, mode, fault) => {
    const trace = [], marker = {};
    const event = (name, result) => {
      trace.push(name);
      if (name === fault) throw marker;
      return result;
    };
    const receiver = mode === 'absent' ? null : {get run() {
      event('lookup');
      if (mode === 'null') return null;
      if (mode === 'undefined') return undefined;
      if (mode === 'noncallable') return 0;
      return function (arg) {
        trace.push(['call', this === receiver, {...arg}]);
        return event('invoke', {get then() {
          event('then lookup');
          return (resolve, reject) => {
            event('await');
            if (mode === 'reject') reject(marker);
            else resolve(mode === 'false' ? false : 'done');
          };
        }});
      };
    }};
    const input = {
      get active() { return event('active', mode !== 'inactive'); },
      get live() { return event('live', mode !== 'inactive'); },
      get before() { return event('before', 'before value'); },
      get code() {
        Object.defineProperty(receiver, 'run', {value: () => event('replacement')});
        return event('code', 42);
      },
      get kind() { return event('kind', 'from argument'); },
      get after() { return event('after', 'after value'); },
      yes(value) { trace.push(['yes', this === input, value]); return event('yes'); },
      no() { return event('no', 'skipped'); },
      report(error, value) {
        trace.push(['caught', error === marker ? 'marker' : error.name, value]);
        return event('reported', 'handled');
      },
      rethrow(error, value) {
        trace.push(['outer handler', error === marker ? 'marker' : error.name, value]);
        return 'handled outside';
      },
    };
    try { return {trace, result: await run(receiver, input, 'tag')}; }
    catch (error) {
      if (error !== marker && !(error instanceof TypeError)) throw error;
      return {trace, thrown: error === marker ? 'marker' : error.name};
    }
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export async function run(receiver, input, tag) { let saved = tag; ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(work, `saved-optional-${name}.mjs`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(work, `saved-optional-${name}-O${opt}`), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'))
        .records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure ?? record?.source_printing)}`);
      const {run: recovered} = await import(pathToFileURL(join(output, record.source)));
      for (const mode of ['present', 'absent', 'null', 'undefined', 'noncallable', 'false', 'reject', 'inactive']) {
        for (const fault of [null, 'active', 'live', 'before', 'lookup', 'code', 'kind', 'invoke',
          'then lookup', 'await', 'after', 'yes', 'no', 'reported']) {
          assert.deepEqual(await traceRun(recovered, mode, fault), await traceRun(original, mode, fault),
            `${name}/O${opt}/${mode}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  console.log(`${await checkSavedOptionalResults()} saved optional result behavior comparisons`);
  const cases = [
    ['return', 'async function', 'return await state.hooks.check?.(value);'],
    ['branch', 'async function', 'const extra = state.items.add(); if (!(await state.hooks.check?.(value, extra))) state.open = false;'],
    ['computed', 'async function', 'const result = await state.hooks[state.key]?.(value); state.report(result); return result;'],
    ['protected', 'async function', 'try { return await state.hooks.check?.(value); } catch (error) { return state.caught(error); }'],
    ['yield', 'function*', 'const result = yield state.hooks.check?.(value); state.report(result); return result;'],
    ['sync', 'function', 'return state.hooks.check?.(value);'],
  ];
  let comparisons = 0;
  for (const [form, callable, body] of cases) for (const captured of [false, true])
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${form}-${captured}-${api}-O${opt}`;
      const statements = `const value = state.items.get(); ${body}`;
      const source = captured
        ? `export function make(state) { return ${callable} run() { ${statements} }; }`
        : `export ${callable} run(state) { ${statements} }`;
      const input = join(work, `${label}.mjs`);
      const abc = join(work, `${label}.abc`);
      const output = join(work, label);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure ?? record?.source_printing)}`);
      const expected = await import(pathToFileURL(input));
      const actual = await import(pathToFileURL(join(output, record.source)));
      for (const mode of ['missing', 'null', 'noncallable', 'value', 'false', 'thenable', 'reject'])
        for (const fault of [undefined, 'items', 'prepare', 'extra', 'hooks', 'key', 'lookup', 'call', 'get then', 'then', 'store', 'reported']) {
          assert.deepEqual(await observe(actual, form, mode, fault), await observe(expected, form, mode, fault),
            `${label}/${mode}/${fault}`);
          ++comparisons;
        }
    }
  console.log(`${comparisons} optional suspension behavior comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
