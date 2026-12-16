// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-cross-block-tdz-'));
const source = `
export function define(flag, log, publish, init, update) {
  if (flag) log('left'); else log('right');
  const read = () => late.value;
  const change = value => { late = value; };
  const wait = async token => { await token; return late.value; };
  publish(read, change, wait);
  let late = init();
  if (update) late = {value: 3};
  return read;
}`;

async function observe(define, flag, fault, update) {
  const events = [];
  const abort = Error('fault');
  const log = value => {
    events.push(value);
    if (fault === 'branch') throw abort;
  };
  function record(action) {
    try { events.push(action()); }
    catch (error) { events.push(error === abort ? 'abort' : error.name); }
  }
  let retained;
  let suspended;
  const publish = (read, change, wait) => {
    events.push('publish');
    retained = [read, change];
    record(read);
    record(() => change({value: 1}));
    suspended = wait(Promise.resolve()).then(
      value => events.push(['resume', value]),
      error => events.push(['resume', error.name]));
    if (fault === 'publish') throw abort;
  };
  const init = () => {
    events.push('init');
    if (fault === 'init') throw abort;
    return {get value() { events.push('get'); return 2; }};
  };
  record(() => define(flag, log, publish, init, update)());
  await suspended;
  if (retained) {
    record(retained[0]);
    record(() => retained[1]({value: 4}));
    record(retained[0]);
  }
  return events;
}

const captureFactory = (control, publish = '', initializeBeforeGuard = false, continuation = '') => `
function spare() { return 0; }
export function setup(options) {
  function read(value) { return seen + current + value; }
  function write(value) { current = value; return options.convert(current + seen); }
  ${publish}
  const left = typeof options.start === 'function';
  const right = typeof options.finish === 'function';
  ${initializeBeforeGuard ? '' : control}
  let seen = 0;
  let current = options.seed();
  ${initializeBeforeGuard ? control : ''}
  ${continuation}
  return {read, write};
}`;
const fallback = 'return {read: spare, write: spare};';
const early = `if (!left && !right) ${fallback}`;
const loop = 'for (let i = 0; options.again(i); ++i) options.visit(i);';
const publish = 'options.publish(read, write);';
const scopeCases = {
  single: captureFactory(`if (!left) ${fallback}`),
  shared: captureFactory(early),
  reversed: captureFactory(`if (left || right) {} else ${fallback}`),
  consecutive: captureFactory(`if (!left) ${fallback} if (!right) ${fallback}`),
  escaped: captureFactory('if (!left && !right) return {read, write};', 'options.publish(read, write);'),
  throwing: captureFactory('if (!left && !right) throw options.stop();', 'options.publish(read, write);'),
  initialized: captureFactory(early, '', true),
  loopSingle: captureFactory(`if (!left) ${fallback}`, '', false, loop),
  loopBefore: captureFactory(`${loop} if (!left && !right) throw options.stop();`, publish),
  loopNestedEscape: captureFactory('if (!left && !right) return {read, write};', publish, false,
    `for (let j = 0; options.again(j); ++j) { ${loop} }`),
  loopContinuing: captureFactory('if (left) options.visit(-1); else options.visit(-2);', publish, false, loop),
  loopCrossRoot: `export function setup(options) {
    for (let i = 0; options.again(i); ++i) options.publish(() => current);
    if (!options.active()) return options.spare;
    let current = options.seed();
    return {read: () => current};
  }`,
  classBeforeGuard: `export function setup(options) {
    class Reader { read() { return value; } }
    if (!options.active()) return options.spare;
    let value = options.seed();
    return new Reader();
  }`,
  loopClass: `export function setup(options) {
    class Reader { read() { return value; } }
    if (!options.active()) return options.spare;
    let value = options.seed();
    ${loop}
    return new Reader();
  }`,
};

function observeEarly(setup, left, right, fault) {
  const events = [];
  const marker = {};
  let captured;
  const event = value => {
    events.push(value);
    if (value === fault) throw marker;
  };
  const evaluate = (site, operation) => {
    try { events.push([site, operation()]); }
    catch (error) { events.push([site, error === marker ? 'marker' : error.name]); }
  };
  const exercise = (site, closure) => {
    if (closure?.read) evaluate(`${site}:read`, () => closure.read(1));
    if (closure?.write) evaluate(`${site}:write`, () => closure.write(4));
    if (closure?.read) evaluate(`${site}:reread`, () => closure.read(2));
  };
  try {
    const result = setup({
      get start() { event('start'); return left ? () => {} : false; },
      get finish() { event('finish'); return right ? () => {} : undefined; },
      active() { event('active'); return left; },
      spare: {read: () => 9},
      again(i) { event('again'); return i < 2; },
      visit(i) { event('visit'); events.push(i); },
      publish(read, write) { captured = {read, write}; exercise('publish', captured); event('publish'); },
      seed() { exercise('initializer', captured); event('seed'); return 3; },
      convert(value) { event('convert'); return value + 10; },
      stop() { event('stop'); return marker; },
    });
    exercise('result', result);
  } catch (error) { events.push(['setup', error === marker ? 'marker' : error.name]); }
  exercise('escaped', captured);
  return events;
}

function observeIteration(scan, count, before, fault, closeFault) {
  const events = [];
  const marker = Error('body');
  const iterable = {[Symbol.iterator]() {
    events.push('acquire');
    let index = 0;
    const iterator = {
      get next() {
        events.push('next getter');
        return function () {
          assert.equal(this, iterator);
          events.push('next');
          if (fault === 'next') throw new URIError('next');
          if (index >= count) return {done: true};
          const value = ++index;
          return {done: false, get value() {
            events.push('value');
            if (fault === 'value') throw new RangeError('value');
            return value;
          }};
        };
      },
      get return() {
        events.push('return getter');
        if (closeFault) throw new SyntaxError('close');
        return function () { assert.equal(this, iterator); events.push('close'); return {}; };
      },
    };
    return iterator;
  }};
  const callback = (value, read) => {
    events.push(['body', value, read && read() === callback]);
    if (fault === 'body') throw marker;
  };
  const prelude = before ? (read => {
    events.push('before declaration');
    try { events.push(['prelude result', read() === callback]); }
    catch (error) { events.push(['prelude error', error.name]); }
  }) : undefined;
  try { events.push(['late read', scan(iterable, callback, prelude)() === callback]); }
  catch (error) { events.push(['error', error === marker ? 'body marker' : error.name]); }
  return events;
}

async function checkIterationReads() {
  const start = 'const read = () => late;', declaration = 'let late = callback;';
  const loop = 'for (const item of iterable) late(item);';
  const fixtures = {
    direct: `${start} ${declaration} ${loop} return read;`,
    separated: `${start} for (const item of iterable) callback(item); ${declaration} ${loop} return read;`,
    early: `${start} if (prelude) prelude(read); ${declaration} ${loop} return read;`,
    scope: `if (prelude) { ${start} ${declaration} ${loop} return read; } return callback;`,
    update: `${start} ${declaration} for (const item of iterable) {late(item, read); late = read();} return read;`,
    initialized: `${declaration} ${start} ${loop} return read;`,
  };
  for (const [name, body] of Object.entries(fixtures)) {
    const input = join(directory, `iteration-${name}.js`);
    const text = `export function scan(iterable, callback, prelude) { ${body} }`;
    writeFileSync(input, text);
    const {scan: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    if (name === 'early') assert.ok(observeIteration(original, 1, true).some(
      event => event[0] === 'prelude error' && event[1] === 'ReferenceError'));
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `iteration-${name}-${api}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      const {scan} = await import('data:text/javascript,' + encodeURIComponent(recovered));
      for (const count of [0, 1, 3]) for (const before of [false, true])
        for (const fault of [undefined, 'next', 'value', 'body']) for (const closeFault of [false, true])
          assert.deepEqual(observeIteration(scan, count, before, fault, closeFault),
            observeIteration(original, count, before, fault, closeFault), `${label}/${count}/${before}/${fault}/${closeFault}`);
    }
  }
}

const firstStaticField = 'static first = provider.read().flag() ? low : provider.read().param("first", other);';
const staticFields = {
  single: firstStaticField,
  multiple: `${firstStaticField}
    static second = provider.read().flag() ? other : provider.read().param("second", low);
    static combined = "values: " + this.first + "/" + this.second;`,
  inverse: 'static first = provider.read().flag() ? provider.read().param("positive", low) : other;',
};

function observeStaticFields(define, flags, fault) {
  const trace = [];
  const marker = {};
  const step = (name, payload) => {
    trace.push([name, payload]);
    if (fault === name) throw marker;
  };
  let offset = 0;
  const receiver = {
    flag() { assert.equal(this, receiver); step('flag'); return flags[offset++]; },
    param(name, fallback) { assert.equal(this, receiver); step('param', [name, fallback]); return fallback * 3; },
  };
  const provider = {
    get low() { step('low'); return 17; },
    get other() { step('other'); return 41; },
    read() { assert.equal(this, provider); step('read'); return receiver; },
  };
  try {
    const klass = define(provider);
    return {trace, fields: ['first', 'second', 'combined'].map(key => Object.getOwnPropertyDescriptor(klass, key))};
  } catch (error) {
    if (error !== marker) throw error;
    return {trace, aborted: true};
  }
}

async function checkConditionalStaticFields() {
  for (const [name, elements] of Object.entries(staticFields)) {
    const code = `export function define(provider) {
      const low = provider.low;
      const other = provider.other;
      class Definition { ${elements} }
      return Definition;
    }\n`;
    const input = join(directory, `phi-fields-${name}.js`);
    writeFileSync(input, code);
    const {define: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const output = join(directory, `phi-fields-${name}-${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record)}`);
      const {define: emitted} = await import(pathToFileURL(join(output, record.source)));
      for (const first of [false, true]) for (const second of [false, true]) {
        const flags = [first, second];
        const observations = observeStaticFields(original, flags).trace.map(([event]) => event);
        for (const fault of [undefined, ...new Set(observations)])
          assert.deepEqual(observeStaticFields(emitted, flags, fault), observeStaticFields(original, flags, fault),
            `${output}/${flags}/${fault}`);
      }
    }
  }
}

try {
  await checkConditionalStaticFields();
  await checkIterationReads();
  const input = join(directory, 'input.js');
  const reference = join(directory, 'reference.mjs');
  writeFileSync(input, source);
  writeFileSync(reference, source);
  const expected = (await import(pathToFileURL(reference))).define;
  for (const level of [0, 1, 2]) {
    const out = join(directory, 'O' + level);
    const abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = (await import(pathToFileURL(emitted))).define;
    let cases = 0;
    for (const flag of [false, true]) {
      for (const fault of [undefined, 'branch', 'publish', 'init']) {
        for (const update of [false, true]) {
          assert.deepEqual(await observe(actual, flag, fault, update),
            await observe(expected, flag, fault, update), `O${level}/${flag}/${fault}/${update}`);
          ++cases;
        }
      }
    }
    console.log(`O${level}: ${cases} capture and TDZ comparisons`);
  }
  let comparisons = 0;
  for (const [name, text] of Object.entries(scopeCases)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, text);
    const {setup: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    if (name === 'escaped' || name === 'loopNestedEscape') assert.ok(observeEarly(original, false, false).some(
      entry => Array.isArray(entry) && entry[0] === 'result:read' && entry[1] === 'ReferenceError'));
    for (const api of [17, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', `--record-name=${name}`,
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const {setup: emitted} = await import(pathToFileURL(join(output, record.source)));
      for (const left of [false, true]) for (const right of [false, true]) {
        const faults = [undefined, 'start', 'finish', 'active', 'publish', 'seed', 'convert', 'stop'];
        if (name.startsWith('loop')) faults.push('again', 'visit');
        for (const fault of faults) {
          assert.deepEqual(observeEarly(emitted, left, right, fault), observeEarly(original, left, right, fault),
            `${label}/${left}/${right}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} early-exit capture and TDZ comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
