// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'abcd-mixed-catch-saves-'));
const forms = [
  {name: 'object', value: 'first()', nested: false},
  {name: 'array', value: '[first(), first()]', nested: true},
  {name: 'spread', value: '[...first()]', nested: true},
];

function observe(run, nested, failure, closeFailure) {
  const initial = {}, committed = {};
  const primary = new Error(failure), closing = new Error(closeFailure);
  const events = [];
  function event(name, value) {
    events.push(name);
    if (name === failure) throw primary;
    if (name === closeFailure) throw closing;
    return value;
  }
  function iterable(name, items) {
    return {[Symbol.iterator]() {
      event(`${name}:acquire`);
      let index = 0;
      const iterator = {
        get next() {
          return event(`${name}:next-get`, function () {
            assert.equal(this, iterator);
            const i = index++;
            event(`${name}:next:${i}`);
            return {
              get done() { return event(`${name}:done:${i}`, i >= items.length); },
              get value() { return event(`${name}:value:${i}`, items[i]); },
            };
          });
        },
        get return() {
          return event(`${name}:return-get`, function () {
            assert.equal(this, iterator);
            return event(`${name}:close`, {});
          });
        },
      };
      return iterator;
    }};
  }
  const target = {get field() {
    return event('field-get', function ({first}, saved) {
      assert.equal(this, target);
      assert.ok(first);
      assert.equal(saved, committed);
      event('field-call');
    });
  }};
  const inner = iterable('inner', [2, 3, 7]);
  const items = nested ? iterable('outer', [inner, iterable('second', [4])]) : inner;
  const [error, saved, carried] = run(() => initial, target, () => event('first', [1]),
    () => event('make', committed), items, (before, value) => event(`visit:${value}`, before + value));
  assert.ok(error === null || error === primary || error === closing, String(error));
  assert.ok(saved === initial || saved === committed);
  return {events, error: error === primary ? 'primary' : error === closing ? 'closing' : 'none',
    committed: saved === committed, carried};
}

const escapingCatch = `
  catch (error) {
    class Local { item() { return error; } }
    recover(error, Local);
  }
`;
const repeatedCatch = `for (const item of make()) {
  try { visit(item); } ${escapingCatch}
}`;
const catchLifetimes = {
  'captured-catch': `try { for (const item of make()) visit(item); } ${escapingCatch}`,
  'return-through-close': `
    class Local { item() { return 1; } }
    try { for (const item of make(Local)) { if (visit(item)) return 1; } }
    catch (error) { recover(error, Local); }
  `,
  'repeated-catch': repeatedCatch,
};

function observeCatchLifetime(run, fault, closing, returning) {
  const events = [], saved = [];
  const failures = Object.fromEntries(['make', 'acquire', 'next', 'first', 'second', 'recover', 'close']
    .map(name => [name, new Error(name)]));
  const identify = value => {
    if (!(value instanceof Error)) return value;
    return Object.keys(failures).find(name => failures[name] === value) ?? value.name;
  };
  const make = Local => {
    events.push(['make', Local ? new Local().item() : undefined]);
    if (fault === 'make') throw failures.make;
    const iterable = {[Symbol.iterator]() {
      assert.equal(this, iterable);
      events.push('acquire');
      if (fault === 'acquire') throw failures.acquire;
      let at = 0;
      const iterator = {
        next() {
          assert.equal(this, iterator);
          events.push(['next', at]);
          if (fault === 'next') throw failures.next;
          return at < 2 ? {value: at++, done: false} : {done: true};
        },
        get return() {
          events.push('read return');
          if (closing === 'getter') throw failures.close;
          if (closing === 'missing') return undefined;
          return function () {
            assert.equal(this, iterator);
            events.push('close');
            if (closing === 'call') throw failures.close;
            return closing === 'primitive' ? 1 : {};
          };
        },
      };
      return iterator;
    }};
    return iterable;
  };
  const visit = item => {
    events.push(['visit', item]);
    if (fault === 'both' || fault === 'recover' || fault === (item ? 'second' : 'first'))
      throw failures[item ? 'second' : 'first'];
    return returning;
  };
  const recover = (error, Local) => {
    events.push(['recover', identify(error)]);
    saved.push(new Local());
    if (fault === 'recover') throw failures.recover;
  };
  let completion;
  try { completion = ['return', run(make, visit, recover)]; }
  catch (error) {
    if (error instanceof assert.AssertionError) throw error;
    completion = ['throw', identify(error)];
  }
  return {events, completion, captured: saved.map(value => identify(value.item()))};
}

async function recoverModule(input, name, level) {
  const output = join(work, `${name}-O${level}`);
  const abc = output + '.abc';
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    `--opt-level=${level}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record?.source_complete, `${name} O${level}: ${JSON.stringify(record?.source_failure)}`);
  const {run} = await import(pathToFileURL(join(output, record.source)));
  return run;
}

// The catch can flow straight to IteratorClose, with no intervening copy.
// Distinguish the last committed value from the partially computed result.
function observeExit(run, failAt, closing) {
  const events = [];
  const items = {
    *[Symbol.iterator]() {
      try { yield {active: false}; yield {active: true}; }
      finally {
        events.push('close');
        if (closing) throw 'close';
      }
    },
  };
  const visit = value => {
    events.push(value);
    if (events.length === failAt) throw 'visit';
    return events.length;
  };
  try { return [events, 'return', run(items, 7, visit)]; }
  catch (error) { return [events, 'throw', error]; }
}

async function compareCatchExits() {
  for (const result of ['current', 'next']) for (const conditional of [false, true]) {
    const name = 'exit-' + result + '-' + conditional;
    const input = join(work, name + '.mjs');
    const source = `export function run(items, start, visit) {
      let current = start;
      for (const item of items) {
        if (item.active) {
          let next = null;
          try {
            ${conditional ? 'if (current)' : ''} next = visit(current);
            current = visit(next);
          } catch { return ${result}; }
        } else current = visit(item);
      }
      return current;
    }`;
    writeFileSync(input, source);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const level of [0, 1, 2]) {
      const run = await recoverModule(input, name, level);
      for (const fail of [0, 1, 2, 3]) for (const closing of [false, true])
        assert.deepEqual(observeExit(run, fail, closing), observeExit(original, fail, closing),
          `${name} O${level} ${fail}/${closing}`);
    }
  }
}

async function compareCatchLifetimes() {
  const wrap = body => `export function run(make, visit, recover) { ${body} }`;
  const load = source => import('data:text/javascript,' + encodeURIComponent(source));
  let comparisons = 0;
  for (const [name, body] of Object.entries(catchLifetimes)) {
    const source = wrap(body);
    const input = join(work, name + '.mjs');
    writeFileSync(input, source);
    const {run: original} = await load(source);
    for (const level of [0, 1, 2]) {
      const run = await recoverModule(input, name, level);
      for (const fault of ['none', 'make', 'acquire', 'next', 'first', 'second', 'both', 'recover'])
        for (const closing of ['normal', 'missing', 'getter', 'call', 'primitive'])
          for (const returning of [false, true]) {
            assert.deepEqual(observeCatchLifetime(run, fault, closing, returning),
              observeCatchLifetime(original, fault, closing, returning), `${name} O${level} ${fault}/${closing}/${returning}`);
            ++comparisons;
          }
    }
  }
  const {run: original} = await load(wrap(repeatedCatch));
  const merged = 'let shared; ' + repeatedCatch.replace('class Local', 'shared = error; class Local')
    .replace('return error;', 'return shared;');
  const {run: mutated} = await load(wrap(merged));
  const observe = run => observeCatchLifetime(run, 'both', 'normal', false);
  assert.notDeepEqual(observe(mutated), observe(original));
  console.log(JSON.stringify({catchLifetimeComparisons: comparisons, detectedMutations: 1}));
}

async function checkBreakRelays() {
  async function observeBreak(run, route, fault) {
    const trace = [], saved = [];
    const failure = {};
    const values = [{c: true}, {[route]: true}, {}];
    const event = name => {
      trace.push(name);
      if (name === fault) throw failure;
    };
    let cursor = 0;
    const iterator = {
      next() {
        event('next');
        return {done: cursor === values.length, value: values[cursor++]};
      },
      get return() {
        event('lookup');
        return function () { assert.equal(this, iterator); event('close'); return {}; };
      },
    };
    function visit(value) {
      if (typeof value === 'function') { saved.push(value); return; }
      if (value === failure) { event('catch'); return; }
      if (typeof value === 'number') { event(value); return value; }
      event('visit');
      return fault === 'reject' ? Promise.reject(failure) : Promise.resolve();
    }
    try { trace.push(await run({[Symbol.iterator]: () => iterator}, visit)); }
    catch (error) { assert.equal(error, failure); trace.push('escaped'); }
    return [trace, saved.map(read => values.indexOf(read()))];
  }
  for (const capture of [false, true]) {
    const code = `export async function run(items, visit) {
      for (const item of items) {
        ${capture ? 'visit(() => item);' : ''}
        try {
          if (item.a) break;
          if (item.b) { await visit(item); break; }
          if (item.c) continue;
          if (item.d) { visit(1); break; }
          await visit(item);
        } catch (error) { visit(error); break; }
      }
      return visit(0);
    }`;
    const load = async source => (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    const original = await load(code);
    const input = join(work, `relay-${capture}.js`);
    writeFileSync(input, code);
    for (const level of [0, 1, 2]) {
      const out = join(work, `relay-${capture}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, capture ? 5 : 0, JSON.stringify(record.source_failure));
      const emitted = await load(readFileSync(join(out, record.source ?? record.approximate_source)));
      for (const route of ['a', 'b', 'c', 'd', 'normal']) {
        for (const fault of ['', 'lookup', 'close', 'visit', 'reject', 1]) {
          assert.deepEqual(await observeBreak(emitted, route, fault), await observeBreak(original, route, fault),
            `capture=${capture}/O${level}/${route}/${fault}`);
        }
      }
    }
  }
}

try {
  await checkBreakRelays();
  await compareCatchExits();
  await compareCatchLifetimes();
  for (const {name, value, nested} of forms) {
    const body = `for (const value of ${nested ? 'group' : 'items'}) {
      carried = visit(carried, value);
      if (carried === 5) break;
    }`;
    const input = join(work, `${name}.mjs`);
    writeFileSync(input, `export function run(init, target, first, make, items, visit) {
      let saved = init();
      let carried = 0;
      try {
        target.field({first: ${value}}, saved = make());
        ${nested ? `for (const group of items) { ${body} }` : body}
      } catch (error) { return [error, saved, carried]; }
      return [null, saved, carried];
    }`);
    const {run: original} = await import(pathToFileURL(input));
    for (const level of [0, 1, 2]) {
      const out = join(work, `${name}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name} O${level}: ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      for (const fail of ['', 'field-get', 'first', 'make', 'field-call', 'outer:next:1', 'inner:acquire',
        'inner:next-get', 'inner:next:0', 'inner:next:1', 'inner:done:1', 'inner:value:1', 'visit:2', 'visit:3']) {
        for (const close of ['', 'inner:return-get', 'inner:close', 'outer:close']) {
          assert.deepEqual(observe(run, nested, fail, close), observe(original, nested, fail, close),
            `${name} O${level} ${fail} ${close}`);
        }
      }
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
