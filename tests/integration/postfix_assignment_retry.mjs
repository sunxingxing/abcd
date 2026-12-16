// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const update = 'const r = o.run(i++);';
const write = 'const x = n + 1; o.position = x;';
const finish = 'o.observe(i, r); return x;';
const variants = {
  later: `${update} ${write} ${finish}`,
  prior: `${write} ${update} ${finish}`,
  computed: `const r = o[o.key](i--); ${write} ${finish}`,
  caught: `try { ${update} ${write} ${finish} } catch (error) { return error; }`,
  indexed: `${update} ${write} const data = o.data; data[i++] = o.write(data, i); ${finish}`,
};
const fixtures = {
  ...variants,
  // The exit test commits even on its false edge. The selected argument
  // must observe the new value without repeating conversion or lookup.
  afterDecrement: 'while (i-- > 0) { if (i > 2) return i; } return o.run(i < 0 ? i : 0);',
  afterIncrement: 'while (i++ < 2) { if (i < 0) return i; } return o.run(i >= 2 ? i : 0);',
  bodyOnly: 'while (i > 0) { i--; if (i > 2) return i; } return o.run(i < 0 ? i : 0);',
  literal: `${update} return [r, i];`,
};
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));

function observe(run, input, options) {
  const events = [];
  const fault = Symbol('original abrupt completion');
  const at = (site, value) => {
    events.push(site);
    if (site === options.stop) throw fault;
    return value;
  };
  const receiver = {};
  const data = new Proxy({}, {set(object, property, value) {
    at(['write element', property, value]);
    return Reflect.set(object, property, value);
  }});
  const inputValue = input === 'coercible' ? {[Symbol.toPrimitive]() {
    at('index conversion');
    if (options.replace) Object.defineProperty(receiver, 'run', {value() { return at('replacement'); }});
    return 3;
  }} : input;
  const amount = {[Symbol.toPrimitive]() { return at('amount conversion', 10); }};
  Object.defineProperties(receiver, {
    key: {get() { return at('key read', {[Symbol.toPrimitive]() { return at('key conversion', 'run'); }}); }},
    run: {configurable: true, get() {
      return at('member read', options.noncallable ? 9 : function (oldValue) {
        at(this === receiver ? 'member call' : 'wrong member receiver');
        events.push(['old value', oldValue]);
        return oldValue;
      });
    }},
    position: {set(value) { at('setter'); events.push(['position', value, this === receiver]); }},
    data: {get() { return at('data read', data); }},
    write: {value(array, index) { at('rhs call'); events.push(['rhs', this === receiver, array === data, index]); return 91; }},
    observe: {value(next, result) { at('observe'); events.push(['later values', this === receiver, next, result]); }},
  });
  const report = value => value === fault ? 'original throw' : value instanceof TypeError ? 'TypeError' : value;
  try {
    return {events, returned: report(run(receiver, inputValue, amount))};
  } catch (error) {
    assert.ok(error === fault || error instanceof TypeError);
    return {events, threw: report(error)};
  }
}

function observeConditionalPostfix(factory, value, failure) {
  const events = [], marker = {};
  const step = (name, result) => {
    events.push(name);
    if (name === failure) throw marker;
    return result;
  };
  const owner = {
    get next() {
      return step('getter', function (argument) {
        assert.equal(this, owner);
        return step('invoke', argument);
      });
    },
  };
  const initial = value === 'coercible' ? {[Symbol.toPrimitive]() {
    // Argument evaluation may change the property after its original read.
    if (failure === 'replace') Object.defineProperty(owner, 'next', {
      value(argument) { assert.equal(this, owner); return step('replacement', argument); },
    });
    return step('convert', 4n);
  }} : value;
  const choose = (argument, old) => step('select', {argument, old});
  const key = () => step('key', 'next');
  const run = factory(owner, choose, initial, key);
  for (const [argument, enabled] of [[1, false], [2, true], [3, false], [4, true]]) {
    try { events.push(['return', run(argument, enabled)]); }
    catch (error) {
      assert.ok(error === marker || error instanceof TypeError);
      events.push(['throw', error === marker ? 'marker' : error.name]);
    }
  }
  return events;
}

async function compareConditionalPostfix(scratch) {
  const variants = [
    ['named', 'owner.next', 'index++'],
    ['indexed', 'owner[key()]', 'index--'],
  ];
  let comparisons = 0;
  for (const [name, callee, update] of variants) {
    const source = `export function run(owner, choose, initial, key) {
      let index = initial;
      return (argument, enabled) => ${callee}(enabled ? choose(argument, ${update}) : argument);
    }`;
    const {run: original} = await asModule(source);
    const input = join(scratch, `selected-${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const label = `selected-${name}-API${api}-O${opt}`;
      const output = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await asModule(readFileSync(join(output, record.source)));
      for (const value of [-0, 2n, '5', 'coercible', Symbol('invalid numeric input')]) {
        for (const failure of ['', 'key', 'getter', 'convert', 'select', 'invoke', 'replace']) {
          assert.deepEqual(observeConditionalPostfix(actual, value, failure),
            observeConditionalPostfix(original, value, failure), `${label} ${failure}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareConstructorPostfix(scratch) {
  const variants = {
    increment: 'return owner.send(new Record(index++, item?.name ?? "", item));',
    decrement: 'return owner[owner.key](new Record(index--, item?.name ?? "", item));',
    protected: `try { return owner.send(new Record(index++, item?.name ?? "", item)); }
      catch (error) { return owner.caught(error); }`,
    bypass: `const old = index++;
      if (item === null) return owner.skip();
      return owner.send(new Record(old, item.name ?? "", item));`,
  };
  const run = (create, initial, fail) => {
    const trace = [];
    const error = new Error(fail);
    const mark = (event, value) => {
      trace.push(event);
      if (event === fail) throw error;
      return value;
    };
    let rebound = false;
    const owner = {
      get send() {
        return mark('method lookup', function(record) {
          assert.equal(this, owner);
          return mark('method call', record);
        });
      },
      get key() { return mark('key', 'send'); },
      skip() { return mark('skip', 'skipped'); },
      caught(caught) {
        assert.ok(caught === error || caught instanceof TypeError);
        return mark('catch', caught === error ? 'marker' : 'TypeError');
      },
    };
    const first = initial === 'coercible' ? { [Symbol.toPrimitive](hint) {
      assert.equal(hint, 'number');
      if (!rebound) {
        rebound = true;
        Object.defineProperty(owner, 'send', { value(record) {
          assert.equal(this, owner);
          return mark('replacement', record);
        }});
      }
      return mark('conversion', 4n);
    }} : initial;
    const marker = { get name() { return mark('name', 0); } };
    const missing = { get name() { return mark('name', undefined); } };
    const Record = new Proxy(function() {}, { construct(target, [old, name, item], constructor) {
      assert.equal(constructor, Record);
      return mark('construct', { old, name, item: item === marker ? 'present' : item === missing ? 'missing' : null });
    }});
    const update = create(owner, Record, first);
    const outcomes = [];
    for (const item of [null, marker, missing, marker]) {
      try { outcomes.push(update(item)); }
      catch (caught) {
        assert.ok(caught === error || caught instanceof TypeError);
        outcomes.push(caught === error ? 'thrown marker' : 'thrown TypeError');
      }
    }
    return { trace, outcomes };
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const text = `export function create(owner, Record, initial) {
      let index = initial;
      return item => { ${body} };
    }`;
    const { create: original } = await asModule(text);
    const input = join(scratch, `constructor-postfix-${name}.js`);
    writeFileSync(input, text);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const output = join(scratch, `constructor-postfix-${name}-${api}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output}: ${JSON.stringify(record?.source_failure)}`);
      const { create: recovered } = await asModule(readFileSync(join(output, record.source), 'utf8'));
      for (const value of [-0, 1n, 'coercible', Symbol('index')]) {
        for (const fault of ['', 'method lookup', 'conversion', 'name', 'construct', 'method call']) {
          assert.deepEqual(run(recovered, value, fault), run(original, value, fault), `${name}/${api}/O${opt}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkShortCircuitUpdates(scratch) {
  const forms = {
    either: 'a[k++].read() || a[k++].read()',
    both: 'a[k++].read() && a[k++].read()',
    nested: 'a.length < 2 || (a[k++].read() & 7) != 1 || (a[k++].read() & 7) != 2',
    // Falsy values can bypass the right operand and still reach return k.
    coalesce: 'a[k++].read() ?? a[k++].read()',
  };
  async function observe(run, first, second, fault) {
    const trace = [], marker = {};
    function note(site) {
      trace.push(site);
      if (site === fault) throw marker;
    }
    const input = {[Symbol.toPrimitive]() { note('convert'); return 0; }};
    const a = [first, second].map((value, index) => ({
      read() { note(index); return value; },
    }));
    try { return {trace, result: await run(a, input, note)}; }
    catch (error) { assert.equal(error, marker); return {trace, threw: true}; }
  }
  for (const [name, test] of Object.entries(forms)) {
    const source = `export async function run(a, k, note) {
      await note("start");
      if (${test}) return -1;
      return k;
    }`;
    const original = await asModule(source);
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, name + opt);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_causes ?? record.source_failure));
      const actual = await asModule(readFileSync(join(output, record.source)));
      for (const first of [0, 1, null, undefined]) for (const second of [0, 2])
        for (const fault of [null, 'convert', 0, 1])
          assert.deepEqual(await observe(actual.run, first, second, fault),
            await observe(original.run, first, second, fault), name + opt);
    }
  }
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-postfix-assignment-retry-'));
let compared = 0;
try {
  console.log(`${await compareConstructorPostfix(scratch)} constructor postfix comparisons`);
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(o, i, n) { ${body} }`;
    const original = (await asModule(source)).run;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const version of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `${name}-api${version}-O${opt}`;
      const output = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${version}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = (await asModule(readFileSync(join(output, record.source)))).run;
      for (const value of [2, -0, 3n, '4', 'coercible', Symbol('invalid numeric input')]) {
        for (const options of [{}, {replace: true}, {noncallable: true}]) {
          const expected = observe(original, value, options);
          assert.deepEqual(observe(recovered, value, options), expected, label);
          ++compared;
          const sites = new Set(expected.events.filter(event => typeof event === 'string'));
          for (const stop of sites) {
            assert.deepEqual(observe(recovered, value, {...options, stop}),
              observe(original, value, {...options, stop}), `${label} ${stop}`);
            ++compared;
          }
        }
      }
    }
  }
  const original = (await asModule(`export function run(o, i, n) { ${variants.later} }`)).run;
  for (const wrong of ['const r = (0, o.run)(i++);', 'const old = i++; const r = o.run(old);', 'const r = o.run(++i);']) {
    const mutated = (await asModule(`export function run(o, i, n) { ${wrong} ${write} ${finish} }`)).run;
    assert.notDeepEqual(observe(mutated, 'coercible', {replace: true}), observe(original, 'coercible', {replace: true}));
  }
  await checkShortCircuitUpdates(scratch);
  console.log(`${compared} postfix and assignment rollback comparisons`);
  console.log(`${await compareConditionalPostfix(scratch)} conditional postfix comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
