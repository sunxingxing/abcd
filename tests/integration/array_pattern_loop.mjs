// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const parameters = 'input, extra, bound, start, report, advance, setup, choose';
const unpack = 'let [head, tail] = input;';
const condition = 'i < bound.count && tail !== 9999';
const loop = `for (let i = start(); ${condition}; i = advance(i)) tail = report(head, tail, i);`;
const finish = 'return [head, tail];';
const moduleSource = body => `export function run(${parameters}) { ${body} }`;
const fixtures = {
  straight: moduleSource(unpack + finish),
  'back-edge': moduleSource(`let head, tail, n = bound.count;
    while (n-- > 0) [head, tail] = input;
    ${finish}`),
  'conditional-back-edge': moduleSource(`let head, tail, n = bound.count;
    while (n-- > 0) {
      if (report(n, n === 0)) [head, tail] = input;
      else report(tail, head);
    }
    ${finish}`),
  'observable-tail': moduleSource(`let head, tail, n = bound.count;
    while (n-- > 0) {
      [head, tail] = input;
      report(tail, head);
    }
    ${finish}`),
  for: moduleSource(unpack + loop + finish),
  while: moduleSource(unpack + `let i = start();
    while (${condition}) { tail = report(head, tail, i); i = advance(i); }` + finish),
  closure: `export function make(${parameters}) { return () => {
    ${unpack}${loop}return [head, tail, () => head];
  }; } export function run(${parameters}) { return make(${parameters})(); }`,
  async: `export async function run(${parameters}) { await setup(); ${unpack}${loop}${finish} }`,
  'two-patterns': moduleSource(unpack + 'const [other, ...rest] = extra;' + loop +
    'return [head, tail, other, rest];'),
  'test-prefix': moduleSource(`let i = start(), head, tail; while (true) {
    [head, tail] = input; if (!(i < bound.count)) break;
    report(head, tail, i); i = advance(i);
  } ${finish}`),
  'body-tail': moduleSource(`let i = start(); while (i < bound.count) {
    report(i); ${unpack} i = advance(i, head, tail);
  } return i;`),
  protected: moduleSource(`try { ${unpack}${loop}${finish} } catch (error) { return error; }`),
  'nullish-declare': moduleSource(`const target = choose();
    if (target !== null && target !== undefined) { ${unpack} target(head, tail); }`),
  'nullish-write': moduleSource(`const target = choose(); let head, tail;
    if (target !== null && target !== undefined) { [head, tail] = input; target(head, tail); }`),
  'nullish-scalar': moduleSource(`const target = choose();
    if (target !== null && target !== undefined) target(start());`),
  'carried-header': moduleSource(`for (let [head, tail] = input; head < tail; ++head) {
    report(() => head, tail);
  }`),
  'carried-header-update': moduleSource(`for (let [head, tail] = input; head < tail; head = advance(head)) {
    report(() => head, tail);
  }`),
  'carried-header-default': moduleSource(`for (let [head = 0, tail] = input; head < tail; ++head) {
    report(() => head, tail);
  }`),
  'carried-header-pair': moduleSource(`for (let [head, tail] = input; head < tail; ++head, --tail) {
    report(() => head, () => tail);
  }`),
  'indexed-swap': moduleSource(`const alias = input;
    [alias[extra], input[bound + 1]] = [input[bound + 1], alias[extra]];
    return alias;`),
  'member-swap': moduleSource(`const a = [...input];
    for (let pass = 0; pass < a.length; ++pass) {
      let done = true;
      for (let i = 0; i < a.length - pass - 1; ++i) {
        if (a[i].level > a[i + 1].level) {
          [a[i], a[i + 1]] = [a[i + 1], a[i]];
          done = false;
        }
      }
      if (done) return a;
    }
    return a;`),
};

function observeSwap(run, length, fault) {
  const property = Symbol.iterator;
  const original = Object.getOwnPropertyDescriptor(Array.prototype, property);
  const events = [];
  const marker = new Error('iterator fault');
  const record = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const first = {
    id: 'first',
    get level() {
      // Install the iterator after the input spread, just before the swap.
      Object.defineProperty(Array.prototype, property, {...original, value() {
        record('acquire');
        let next = 0;
        return {
          get next() {
            record('get next');
            return function () {
              const at = next++;
              record('next ' + at);
              return {
                get done() { record('done ' + at); return at >= length; },
                get value() { record('value ' + at); return {id: 'iterated ' + at}; },
              };
            };
          },
          get return() {
            record('get return');
            return () => { record('return'); return {}; };
          },
        };
      }});
      return 2;
    },
  };
  let value, error;
  try {
    value = run([first, {id: 'second', level: 1}]);
  } catch (caught) {
    error = caught;
  } finally {
    Object.defineProperty(Array.prototype, property, original);
  }
  if (error && error !== marker) throw error;
  return {events, value: value?.map(item => item?.id), threw: error === marker};
}

async function observe(run, iterations, length, fault, close) {
  const events = [];
  const failure = {}, closeFailure = {};
  const note = (name, ...args) => {
    events.push([name, ...args]);
    if (events.length === fault) throw failure;
  };
  const iterable = name => ({[Symbol.iterator]() {
    note('iterator:' + name);
    let position = 0;
    const iterator = {
      get next() {
        note('get:next');
        return function () {
          const index = position++;
          note('next', this === iterator, index);
          return {get done() { note('done', index); return index >= length; },
            get value() { note('value', index); return index + 1; }};
        };
      },
      get return() {
        note('get:return');
        if (close === 'getter') throw closeFailure;
        if (close === 'null') return null;
        return function () {
          note('return', this === iterator);
          if (close === 'call') throw closeFailure;
          return close === 'primitive' ? 0 : {};
        };
      },
    };
    return iterator;
  }});
  const classify = value => value === failure ? 'failure' : value === closeFailure ? 'close failure' :
    value instanceof Error ? value.name : value;
  try {
    let value = await run(iterable('input'), iterable('extra'), {get count() { note('test'); return iterations; }},
      () => { note('start'); return 0; }, (...args) => { note('report', ...args); return args[1]; },
      (index, ...rest) => { note('advance', index, ...rest); return index + 1; },
      async () => { note('setup'); await Promise.resolve(); note('resume'); },
      () => { note('choose'); return [null, undefined, (...args) => note('call', ...args)][iterations]; });
    if (Array.isArray(value)) value = value.map(item => typeof item === 'function' ? item() : item);
    return {events, value: classify(value)};
  } catch (error) {
    return {events, error: classify(error)};
  }
}

function observeCarriedHeader(run, values, fault, close) {
  const events = [];
  const captures = [];
  const marker = {};
  const mark = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const iterable = {[Symbol.iterator]() {
    mark('acquire');
    let index = 0;
    const iterator = {
      get next() {
        return mark('get next', function () {
          assert.equal(this, iterator);
          const at = index++;
          mark(`next ${at}`);
          return {get done() { return mark(`done ${at}`, at >= values.length); },
            get value() { return mark(`value ${at}`, values[at]); }};
        });
      },
      get return() {
        return mark('get return', close === 'missing' ? undefined : function () {
          assert.equal(this, iterator);
          return mark('return', close === 'primitive' ? 0 : {});
        });
      },
    };
    return iterator;
  }};
  try {
    run(iterable, null, null, null, (read, end) => {
      mark(`report ${read()} / ${typeof end === 'function' ? end() : end}`);
      captures.push(read);
      if (typeof end === 'function') captures.push(end);
    }, value => mark('advance', value + 1));
    return {events, captures: captures.map(read => read())};
  } catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {events, captures: captures.map(read => read()), error: error === marker ? 'marker' : error.name};
  }
}

function observeCarriedCommit(defer) {
  let state, pending, index = 0;
  const observed = [];
  const input = {[Symbol.iterator]() {
    return {
      next() {
        observed.push(state);
        return {value: index++ === 0 ? undefined : 1, done: false};
      },
      return() {
        observed.push(state);
        return {};
      },
    };
  }};
  if (defer) {
    [pending, ,] = input;
    state = [pending];
  } else {
    [({set value(value) { state = [value]; }}).value, ,] = input;
  }
  return observed;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-array-pattern-loop-'));
try {
  let comparisons = 0;
  for (const [name, source] of Object.entries(fixtures)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-API${api}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name}/${api}/${level} ${JSON.stringify(record?.source_failure)}`);
      if (name === 'nullish-scalar') assert.match(readFileSync(join(output, record.source), 'utf8'), /\?\.\(/);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      if (name.startsWith('carried-header')) {
        const emitted = readFileSync(join(output, record.source), 'utf8');
        const setters = [...emitted.matchAll(/set value\((\w+)\) \{ (\w+ = \[\1\]);/g)];
        assert.equal(setters.length, name === 'carried-header-pair' ? 2 : 1);
        const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
        for (const setter of setters) {
          const write = setter.index + setter[0].lastIndexOf(setter[2]);
          assert.ok(positions.some(site => site.origin_kind === 'instruction' &&
            site.begin[0] === write && site.end[0] === write + setter[2].length), setter[2]);
        }
        for (const values of [[], [undefined], [undefined, 2], [0, 3], [null, 2], [1, 2, 3]]) {
          for (const close of ['plain', 'missing', 'primitive']) {
            for (const fault of [null, 'acquire', 'get next', 'next 0', 'next 1', 'done 1',
              'value 0', 'value 1', 'get return', 'return', 'report 1 / 3', 'advance']) {
              assert.deepEqual(observeCarriedHeader(actual, values, fault, close),
                observeCarriedHeader(expected, values, fault, close), `${name}/${api}/${level}/${fault}/${close}`);
              ++comparisons;
            }
          }
        }
        continue;
      }
      if (name === 'indexed-swap') {
        const trace = (run, right, fault) => {
          const events = [], data = [1, 2], failure = {};
          const proxy = new Proxy(data, {
            get(target, key) { events.push(['get', key]); return target[key]; },
            set(target, key, value) {
              events.push(['set', key, value]);
              if (events.length === fault) throw failure;
              target[key] = value;
              return true;
            },
          });
          try { assert.equal(run(proxy, 0, right - 1), proxy); }
          catch (error) { assert.equal(error, failure); }
          return {events, data};
        };
        for (const right of [0, 1]) for (const fault of [undefined, 3, 4]) {
          assert.deepEqual(trace(actual, right, fault), trace(expected, right, fault));
          ++comparisons;
        }
        continue;
      }
      if (name === 'member-swap') {
        const emitted = readFileSync(join(output, record.source), 'utf8');
        const swap = /^ *\[([^,\n]+), ([^\n]+)\] = \[/m.exec(emitted);
        assert.ok(swap, 'native member swap');
        const first = swap.index + swap[0].indexOf('[') + 1;
        const second = first + swap[1].length + ', '.length;
        const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
        for (const [begin, target] of [[first, swap[1]], [second, swap[2]]])
          assert.ok(positions.some(site => site.origin_kind === 'instruction' &&
            site.begin[0] === begin && site.end[0] === begin + target.length), target);
        for (const values of [[], [7], [3, 1, 2], [2, 2, 1], [5, 4, 3, 2, 1]]) {
          const input = values.map((value, id) => ({level: value, id}));
          assert.deepEqual(actual(input), expected(input));
          ++comparisons;
        }
        for (const length of [0, 1, 2, 3])
          for (const fault of [undefined, 'get next', 'next 1', 'done 0', 'value 1', 'get return', 'return']) {
            assert.deepEqual(observeSwap(actual, length, fault), observeSwap(expected, length, fault),
              `member swap/${api}/${level}/${length}/${fault}`);
            ++comparisons;
          }
        assert.deepEqual(observeSwap(actual, 2).value, ['iterated 0', 'iterated 1']);
        continue;
      }
      for (const iterations of [0, 1, 2]) for (const length of [0, 1, 3])
        for (const close of ['plain', 'null', 'getter', 'call', 'primitive']) {
          const trace = await observe(expected, iterations, length, undefined, close);
          for (let fault = 0; fault <= trace.events.length; ++fault) {
            assert.deepEqual(await observe(actual, iterations, length, fault, close),
              await observe(expected, iterations, length, fault, close),
              `${name}/${api}/${level}/${iterations}/${length}/${fault}/${close}`);
            ++comparisons;
          }
        }
    }
  }
  const importBody = async body => (await import('data:text/javascript;base64,' +
    Buffer.from(moduleSource(body)).toString('base64'))).run;
  const beforeTest = await importBody(unpack + loop + finish);
  const afterTest = await importBody(`let head, tail;
    for (let i = start(); i < bound.count; i = advance(i)) {
      [head, tail] = input; tail = report(head, tail, i);
    } ${finish}`);
  assert.notDeepEqual(await observe(beforeTest, 0, 3, 0, 'plain'), await observe(afterTest, 0, 3, 0, 'plain'));
  assert.deepEqual(observeCarriedCommit(false), [undefined, [undefined], [undefined]]);
  assert.deepEqual(observeCarriedCommit(true), [undefined, undefined, undefined]);
  console.log(JSON.stringify({comparisons, detectedMutations: 2}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
