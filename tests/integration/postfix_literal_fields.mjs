// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-postfix-literal-fields-'));
const load = text => import('data:text/javascript,' + encodeURIComponent(text));
const forms = [
  {count: 1}, {count: 2}, {count: 4}, {count: 8},
  {count: 4, update: '--'}, {count: 4, async: true}, {count: 4, observeIndex: true},
];

function source({count, update = '++', async = false, observeIndex = false}) {
  const fields = Array.from({length: count}, (_, index) => 'p' + index + ': db.get(i' + update + ')');
  const before = async ? 'await observe("before");' : '';
  const catchValue = observeIndex ? 'error, i' : 'error';
  return 'export ' + (async ? 'async ' : '') + 'function run(model, db, observe, input) {\n' +
    '  let i = input;\n  ' + before + '\n' +
    '  try { do { model.accountInfos.push({' + fields.join(', ') + '}); } while (db.goToNextRow()); }\n' +
    '  catch (error) { return observe(' + catchValue + '); }\n  return i;\n}\n';
}

async function observe(run, inputType, failAt, replace) {
  const effects = [];
  const fault = {};
  let row = 0;
  let field = 0;
  function effect(name, value) {
    effects.push(value === undefined ? name : [name, value]);
    if (failAt === name) throw fault;
  }
  const receiver = {};
  function apply(name) {
    return function (value) {
      assert.equal(this, receiver);
      effect(name + row, value);
    };
  }
  Object.defineProperty(receiver, 'push', {configurable: true, get() {
    effect('callee' + row);
    return apply('push');
  }});
  const model = {get accountInfos() {
    effect('receiver' + row);
    return receiver;
  }};
  const db = {
    get get() {
      effect('getter' + row + ':' + field);
      if (replace && row === 0 && field === 0)
        Object.defineProperty(receiver, 'push', {value: apply('replacement'), configurable: true});
      return function (value) {
        assert.equal(this, db);
        effect('field' + row + ':' + field++, value);
        return value;
      };
    },
    goToNextRow() {
      effect('step' + row);
      field = 0;
      return ++row === 1;
    },
  };
  const input = {
    number: 3, string: '3', bigint: 3n,
    object: {[Symbol.toPrimitive](hint) { effect('coerce', hint); return 3; }},
  }[inputType];
  const handler = (value, index) => {
    if (value === 'before') { effect('before'); return; }
    assert.equal(value, fault);
    if (index === input && inputType === 'object') index = 'input object';
    effect('caught', index);
    return 'caught';
  };
  try {
    return {result: await run(model, db, handler, input), effects};
  } catch (error) {
    assert.equal(error, fault);
    return {threw: true, effects};
  }
}

async function checkAccessorFields() {
  const expressions = ['n++', 'n--', '++n', 'n += 1', 'n = 2', 'n'];
  for (const [index, expression] of expressions.entries()) {
    const text = `export function make(n) {
      return function () {
        return {saved: ${expression}, get current() { return n; }, set current(v) { n = v; }};
      };
    }`;
    const fixture = join(directory, 'accessor-' + index + '.js');
    writeFileSync(fixture, text);
    const original = (await load(text)).make;
    for (const opt of [0, 1, 2]) {
      const output = join(directory, 'accessor-' + index + '-' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + opt, '--output=' + abc, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const row = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.equal(row.source_status, 0, JSON.stringify(row.source_failure));
      const recovered = (await load(readFileSync(join(output, row.source), 'utf8'))).make;
      function trace(make, start) {
        const next = make(start);
        const first = next();
        const values = [first.saved, first.current];
        first.current = '11';
        const second = next();
        return [...values, second.saved, second.current, first.current];
      }
      for (const start of [3, '5', 8n]) {
        if (start === 8n && expression === 'n += 1') continue;
        assert.deepEqual(trace(recovered, start), trace(original, start));
      }
      // A failing conversion must leave the captured value available for retry.
      if (expression === 'n++' || expression === 'n--') {
        let reads = 0;
        const fault = new Error();
        const next = recovered({valueOf() { if (++reads === 1) throw fault; return 9; }});
        assert.throws(next, error => error === fault);
        const retry = next();
        assert.deepEqual([retry.saved, retry.current, reads], [9, expression === 'n++' ? 10 : 8, 2]);
      }
    }
  }
}

async function checkIteratorUpdate(optimization) {
  const text = `export function make(n) {
    return async function* (items) {
      const view = {get size() { return n; }};
      for await (const v of items) {
        if (n-- <= 0) continue;
        yield v;
      }
    };
  }`;
  const fixture = join(directory, 'iterator.js');
  const output = join(directory, `iterator-O${optimization}`);
  writeFileSync(fixture, text);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    `--opt-level=${optimization}`, '--output=' + output + '.abc', fixture]);
  execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
  const row = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
  assert.equal(row.source_status, 0, JSON.stringify(row.source_failure));
  const {make} = await load(readFileSync(join(output, row.source), 'utf8'));
  const iterate = make(2);
  const results = [];
  for await (const value of iterate([4, 7, 9])) results.push(value);
  for await (const value of iterate([1])) results.push(value);
  assert.deepEqual(results, [4, 7]);
}

async function checkLiveModuleFields() {
  const fields = ['seed', 'seed.value', 'seed.read(k())', 'o ? seed : k', 'o && seed.value',
    'o ? seed.read(k()) : seed.value', 'o > 0 ? seed : k',
    'o > 0 ? seed.read(k()) : o < 0 ? k() : seed.value'];
  for (const [index, field] of fields.entries()) {
    const body = `return {x: ${field}, get size() { return 1; }};`;
    const source = `
      export function run(o, k) { ${body} }
      export function caught(o, k) { try { ${body} } catch (error) { return {x: error.name}; } }
      export let early;
      try { early = run(true, () => 1).x; } catch (error) { early = error.name; }
      export const protectedRead = caught(true, () => 1).x;
      export const skipped = caught(false, 3).x;
      export let seed = {value: 2, read(k) { return this.value + k; }};
      export function replace(next) { seed = next; }
    `;
    const fixture = join(directory, 'module-' + index + '.js');
    writeFileSync(fixture, source);
    const observe = module => {
      const results = [module.early, module.protectedRead, module.skipped];
      for (const value of [4, 8]) {
        const seed = {value, read(k) { assert.equal(this, seed); return this.value + k; }};
        module.replace(seed);
        for (const run of [module.run, module.caught]) {
          const result = run(true, () => 5);
          for (const n of [-1, 0, 1]) for (const fail of [0, 1, 2]) {
            let reads = 0;
            const input = {valueOf() {
              results.push('test');
              if (++reads === fail) throw new RangeError();
              return n;
            }};
            const callback = () => { results.push('call'); return 5; };
            try {
              const {x} = run(input, callback);
              results.push(x === seed ? 'live' : x === callback ? 'callback' : x);
            } catch (error) { results.push('escaped', error.name); }
          }
          results.push(result.x === seed ? 'live' : result.x, result.size);
        }
      }
      return results;
    };
    const expected = observe(await load(source));
    assert.deepEqual(expected.slice(0, 2), ['ReferenceError', 'ReferenceError']);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, 'module-' + index + '-' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + opt, '--output=' + abc, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row.source_status, 0, JSON.stringify({field, opt, failure: row.source_failure}));
      const emitted = readFileSync(join(output, row.source), 'utf8');
      assert.deepEqual(observe(await load(emitted)), expected, JSON.stringify({field, opt}));
    }
  }
}

async function checkFieldReceivers() {
  const calls = ['o.db.read(k())', 'o.db[k](k())', '(0, o.db.read)(k())'];
  function trace(run, fault) {
    const events = [];
    const error = {};
    const log = event => {
      events.push(event);
      if (event === fault) throw error;
    };
    const db = {get read() {
      log('lookup');
      return function(value) {
        log(this === db ? 'member' : this === undefined ? 'detached' : 'wrong receiver');
        return value + 1;
      };
    }};
    const o = {get db() { log('base'); return db; }};
    const k = () => {
      log('argument');
      Object.defineProperty(db, 'read', {value() { log('replacement'); }});
      return 7;
    };
    k[Symbol.toPrimitive] = () => { log('key'); return 'read'; };
    const result = run(o, k);
    return [events, result === error ? 'caught' : result.x];
  }
  for (const [index, call] of calls.entries()) {
    const source = `export function run(o, k) {
      try { return {x: ${call}, get size() { return 1; }}; }
      catch (error) { return error; }
    }`;
    const fixture = join(directory, 'receiver-' + index + '.js');
    writeFileSync(fixture, source);
    const original = (await load(source)).run;
    for (const opt of [0, 1, 2]) {
      const output = join(directory, 'receiver-' + index + '-' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + opt, '--output=' + abc, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row.source_status, 0, JSON.stringify(row.source_failure));
      const recovered = (await load(readFileSync(join(output, row.source), 'utf8'))).run;
      for (const fault of ['', 'base', 'key', 'lookup', 'argument', 'member', 'detached'])
        assert.deepEqual(trace(recovered, fault), trace(original, fault), JSON.stringify({call, opt, fault}));
    }
  }
}

try {
  await checkLiveModuleFields();
  await checkFieldReceivers();
  for (const optimization of [1, 2]) await checkIteratorUpdate(optimization);
  await checkAccessorFields();
  let comparisons = 0;
  for (const [index, form] of forms.entries()) {
    const text = source(form);
    const fixture = join(directory, 'case-' + index + '.js');
    writeFileSync(fixture, text);
    const original = (await load(text)).run;
    for (const opt of [0, 1, 2]) {
      const stem = index + '-O' + opt;
      const abc = join(directory, stem + '.abc');
      const output = join(directory, stem);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--record-name=postfix_fields', '--opt-level=' + opt, '--output=' + abc, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      const explicit = form.observeIndex && !row.source_complete;
      assert.equal(row.source_status, explicit ? 5 : 0, JSON.stringify({index, opt, row}));
      const emitted = readFileSync(join(output, row.source ?? row.approximate_source), 'utf8');
      if (explicit) assert.match(emitted, /Reflect\.apply/);
      const recovered = (await load(emitted)).run;
      const faults = [undefined, 'receiver0', 'callee0', 'coerce', 'step0', 'push0',
        'replacement1', 'before'];
      for (let field = 0; field < form.count; ++field)
        faults.push('getter0:' + field, 'field0:' + field, 'field1:' + field);
      for (const input of ['number', 'string', 'bigint', 'object']) for (const replace of [false, true]) {
        for (const failAt of faults) {
          const args = [input, failAt, replace];
          assert.deepEqual(await observe(recovered, ...args), await observe(original, ...args),
            JSON.stringify({index, opt, args}));
          ++comparisons;
        }
      }
    }
  }
  console.log(comparisons + ' postfix field order and exception comparisons');
} finally {
  rmSync(directory, {recursive: true, force: true});
}
