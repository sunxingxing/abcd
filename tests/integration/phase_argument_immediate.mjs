// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'abcd-phase-argument-immediate-'));
const selection = 'item.list && item.list?.length > 0 ? item.list[0].value : inputs.fallback';
const argument = `item.one || item.two || item.three || item.four || (${selection})`;
const shapes = [
  {name: 'call', level: 2, result: `receiver.convert(${argument})`},
  {name: 'field', level: 2, result: `{first: inputs.label, detail: receiver.convert(${argument}), last: inputs.end()}`},
  {name: 'single', level: 0, result: `receiver.convert(${selection})`},
  {name: 'single', level: 2, result: `receiver.convert(${selection})`},
  {name: 'getter', level: 0, result: 'receiver.convert(item.one || item.list[index].value)',
    before: 'const index = inputs.index;'},
  {name: 'getter', level: 2, result: 'receiver.convert(item.one || item.list[index].value)',
    before: 'const index = inputs.index;'},
];

async function observe(run, kind, fail) {
  const events = [];
  const thrown = new Error(fail);
  function event(name, value) {
    events.push(name);
    if (name === fail) throw thrown;
    return value;
  }
  const receiver = {
    get convert() {
      return event('reference', function (value) {
        assert.equal(this, receiver);
        return event('call', value + '!');
      });
    },
  };
  const item = {};
  for (const name of ['one', 'two', 'three', 'four']) {
    Object.defineProperty(item, name, {get: () => event(name, kind === name ? name : '')});
  }
  const list = {get length() { return event('length', kind === 'empty' ? 0 : 1); },
    get 0() { return event('index', {get value() { return event('value', 'element'); }}); }};
  let reads = 0;
  Object.defineProperty(item, 'list', {get() {
    ++reads;
    return event(`list${reads}`, kind === 'absent' || (kind === 'vanishes' && reads === 2) ? null : list);
  }});
  const inputs = {
    get index() { return event('readIndex', 0); },
    get fallback() { return event('fallback', 'fallback'); },
    get label() { return event('label', 'label'); },
    end() { return event('end', 'end'); },
    async consume(value) { await Promise.resolve(); return event('consume', value); },
    fail(error) {
      return event('catch', error === thrown ? 'injected' : error.name);
    },
  };
  return {result: await run(receiver, item, inputs), events};
}

function observeSelectedArm(run, enabled, existing, fail) {
  const events = [];
  const fault = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fail) throw fault;
    return value;
  };
  const target = {get send() {
    return event('get send', function (value) {
      assert.equal(this, target);
      return event('send', value);
    });
  }};
  const p = {
    get value() { return event('before', 3); },
    get enabled() { return event('enabled', enabled); },
    get existing() { return event('existing', existing); },
    get list() {
      return event('list', [{ready: false}, {ready: true, get len() { return event('len', 5); }}]);
    },
    get base() { return event('base', 7); },
    get after() { return event('after', 11); },
    fail(error) { assert.equal(error, fault); return event('catch', 'caught'); },
  };
  const prior = {valueOf() { return event('max', 2); }};
  const result = run(target, p, prior);
  return {events, result};
}

async function recover(input, name, level) {
  const out = join(work, `${name}-O${level}`);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
    `--opt-level=${level}`, `--output=${out}.abc`, input]);
  execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.equal(record?.source_complete, true, `${name} O${level} ${JSON.stringify(record?.source_failure)}`);
  return (await import(pathToFileURL(join(out, record.source)))).run;
}

async function checkSelectedLiteralArms() {
  // The shared constant is also an incoming edge value. The selected member
  // call and its enclosing literal must account for the same original reads.
  const choice = 'p.enabled ? Math.max(prior, (p.existing ? offset : p.list.find(x => x.ready).len) + p.base) : offset';
  const literals = {object: `{ before: p.value, length: ${choice}, after: p.after }`,
    array: `[p.value, ${choice}, p.after]`};
  let comparisons = 0;
  for (const [kind, literal] of Object.entries(literals)) {
    const input = join(work, `selected-arm-${kind}.mjs`);
    writeFileSync(input, `export function run(target, p, prior) {
      try { let offset = 0; return target.send(${literal}); }
      catch (e) { return p.fail(e); }
    }`);
    const original = (await import(pathToFileURL(input))).run;
    for (const level of [0, 1, 2]) {
      const recovered = await recover(input, `selected-arm-${kind}`, level);
      for (const enabled of [false, true]) for (const existing of [false, true]) {
        const {events} = observeSelectedArm(original, enabled, existing);
        assert.equal(events.includes('list'), enabled && !existing);
        assert.deepEqual(events.slice(0, 2), ['get send', 'before']);
        for (const fail of [undefined, ...events]) {
          assert.deepEqual(observeSelectedArm(recovered, enabled, existing, fail),
            observeSelectedArm(original, enabled, existing, fail), JSON.stringify({kind, level, enabled, existing, fail}));
          ++comparisons;
        }
      }
    }
  }
  console.log(`Selected literal arms: ${comparisons} behavioral comparisons`);
}

async function observeAwaited(run, n, mode) {
  const events = [];
  const fault = new Error(mode);
  const target = {
    get send() {
      events.push('get send');
      if (mode === 'getter') throw fault;
      return function (value) { events.push(['send', this === target, value]); };
    },
  };
  const reader = {
    read(seed, options) {
      events.push(['read', this === reader, seed, options.n]);
      if (mode === 'throw') throw fault;
      return Promise.resolve().then(() => {
        events.push('resume');
        Object.defineProperty(target, 'send', {value(value) { events.push(['replacement', value]); }});
        if (mode === 'reject') throw fault;
        return options.n;
      });
    },
  };
  const make = () => {
    events.push('make');
    return mode === 'absent' ? null : reader;
  };
  try {
    events.push(['result', await run(target, make, 'seed', n)]);
  } catch (error) {
    assert.equal(error, fault);
    events.push('caught');
  }
  return events;
}

async function checkAwaitedArguments() {
  const bodies = {
    fallback: 'target.send(await make()?.read(seed, {n: n || 42}));',
    nullish: 'target.send(await make()?.read(seed, {n: n ?? 4}));',
    copied: 'const limit = 42; target.send(await make()?.read(seed, {n: n || limit}));',
    // An earlier await must observe the replacement installed before send is read.
    prior: 'const value = await make()?.read(seed, {n: n || 42}); target.send(value);',
  };
  for (const [name, body] of Object.entries(bodies)) {
    const input = join(work, name + '.mjs');
    writeFileSync(input, `export async function run(target, make, seed, n) { ${body} }`);
    const original = (await import(pathToFileURL(input))).run;
    for (const level of [0, 1, 2]) {
      const recovered = await recover(input, name, level);
      for (const n of [null, 0, 7]) for (const mode of ['normal', 'absent', 'getter', 'throw', 'reject']) {
        assert.deepEqual(await observeAwaited(recovered, n, mode), await observeAwaited(original, n, mode),
          JSON.stringify({name, level, n, mode}));
      }
    }
  }
}

try {
  for (const {name, level, result, before = ''} of shapes) {
    const input = join(work, `${name}-O${level}.mjs`);
    writeFileSync(input, `export async function run(receiver, item, inputs) {
      try { ${before} const row = ${result}; return await inputs.consume(row); }
      catch (error) { return inputs.fail(error); }
    }`);
    const original = (await import(pathToFileURL(input))).run;
    const recovered = await recover(input, name, level);
    for (const kind of ['one', 'two', 'three', 'four', 'absent', 'vanishes', 'empty', 'element']) {
      for (const fail of ['', 'reference', 'list2', 'length', 'index', 'value', 'fallback', 'call', 'consume', 'readIndex']) {
        const expected = await observe(original, kind, fail);
        const actual = await observe(recovered, kind, fail);
        assert.deepEqual(actual, expected, JSON.stringify({name, level, kind, fail}));
      }
    }
  }
  await checkSelectedLiteralArms();
  await checkAwaitedArguments();
} finally {
  rmSync(work, {recursive: true, force: true});
}
