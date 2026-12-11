// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-nested-checked-argument-'));
const cases = {
  nested: 'outer.run(take ? choices.a : choices.b, literal, checked.make(left, right))',
  middle: 'outer.run(take ? choices.a : choices.b, middle(), checked.make(left, right))',
  double: 'outer.run(take ? choices.a : choices.b, literal, checked.make(checked.make(left, right), right))',
  both: 'checked.emit(take ? choices.a : choices.b, literal, another.make(left, right))',
  direct: 'outer.run(take ? choices.a : choices.b, literal, checked)',
  reversed: 'outer.run(checked.make(left, right), literal, take ? choices.a : choices.b)',
};
const load = async (source, name = 'factory') =>
  (await import(`data:text/javascript,${encodeURIComponent(source)}`))[name];

function published(name, source, opt, api = 18) {
  const input = join(directory, `${name}.js`);
  const output = join(directory, `${name}-O${opt}`);
  const abc = `${output}.abc`;
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
    `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const row = records.find(record => record.planned_source?.endsWith(`/${name}.mjs`));
  assert.ok(row?.source_complete, `${name}/O${opt}: ${JSON.stringify(row?.source_failure)}`);
  return readFileSync(join(output, row.source), 'utf8');
}

function observe(factory, name, take, ready, fault, replace) {
  const events = [];
  const marker = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw marker;
    return value;
  };
  const outer = {};
  const checked = {};
  const another = {};
  const receiver = name === 'both' ? checked : outer;
  const member = name === 'both' ? 'emit' : 'run';
  Object.defineProperty(receiver, member, {configurable: true, get() {
    return event('outer get', function(first, second, third) {
      assert.equal(this, receiver);
      return event('outer call', [first, second, third === checked ? 'checked' : third]);
    });
  }});
  for (const owner of [checked, another]) Object.defineProperty(owner, 'make', {get() {
    return event('inner get', function(left, right) {
      assert.equal(this, owner);
      return event('inner call', `${left}:${right}`);
    });
  }});
  const choices = {};
  for (const side of ['a', 'b']) Object.defineProperty(choices, side, {get() {
    if (replace) Object.defineProperty(receiver, member, {value() { return event('replacement'); }});
    return event(`choice ${side}`, side);
  }});
  const caught = error => {
    assert.ok(error === marker || error instanceof ReferenceError, String(error));
    return event(error === marker ? 'caught injected error' : 'caught TDZ', null);
  };
  const run = factory(outer, take, choices, 'literal', 'left', 'right',
    () => event('middle', 'middle'), checked, another, ready, caught);
  return {value: run(), events};
}

function observeJoin(create, early, take, fault, replace) {
  const events = [];
  const marker = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw marker;
    return value;
  };
  const owner = {}, state = {}, hooks = {};
  const number = (label, value) => ({valueOf() { return event(label, value); }});
  Object.defineProperty(owner, 'max', {configurable: true, get() {
    return event('lookup', function(left, result) {
      assert.equal(this, owner);
      return event('invoke', [left, result]);
    });
  }});
  Object.defineProperty(hooks, 'flag', {get() {
    if (replace) Object.defineProperty(owner, 'max', {value() { return event('replacement'); }});
    return event('flag', take);
  }});
  Object.defineProperty(state, 'scale', {get() {
    return event('scale', number('coerce scale', 3));
  }});
  hooks.alt = () => event('alternate', number('coerce alternate', 5));
  hooks.caught = error => {
    assert.ok(error === marker || error instanceof ReferenceError);
    return event(error === marker ? 'caught injected error' : 'caught TDZ', null);
  };
  let value;
  try {
    const expose = run => { if (early) value = run(11, number('coerce current', 2)); };
    const run = create(owner, hooks, state, expose);
    if (!early) value = run(11, number('coerce current', 2));
  } catch (error) {
    assert.equal(error, marker);
    value = 'outer throw';
  }
  return {events, value};
}

function observePredicate(setup, early, take, fault, replace) {
  const trace = [];
  const marker = {};
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const owner = {}, cache = {}, target = {};
  Object.defineProperty(owner, 'open', {configurable: true, get() {
    return event('outer lookup', function(value) {
      assert.equal(this, owner);
      return event('outer call', value === target ? 'target' : value === cache ? 'cache' : value);
    });
  }});
  const predicate = value => {
    assert.equal(value, target);
    return event('predicate call', take);
  };
  Object.defineProperty(cache, 'has', {get() {
    if (replace) Object.defineProperty(owner, 'open', {value() { return event('replacement'); }});
    return event('inner lookup', function(value) {
      assert.equal(this, cache);
      return predicate(value);
    });
  }});
  const caught = error => {
    assert.ok(error === marker || error instanceof ReferenceError);
    return event(error === marker ? 'caught injected error' : 'caught TDZ', null);
  };
  let result;
  const expose = run => { if (early) result = run(); };
  const run = setup(owner, predicate, cache, target, expose, 'left', 'right', caught);
  if (!early) result = run();
  return {trace, result};
}

try {
  let comparisons = 0;
  for (const [name, expression] of Object.entries(cases)) {
    const source = `export function factory(outer, take, choices, literal, left, right, middle, value, other, ready, caught) {
      function run() { try { return ${expression}; } catch (error) { return caught(error); } }
      if (!ready) return run;
      let checked = value;
      let another = other;
      return run;
    }`;
    const original = await load(source);
    if (name === 'middle') {
      assert.deepEqual(observe(original, name, true, false, undefined, true).events,
        ['outer get', 'choice a', 'middle', 'caught TDZ']);
      assert.deepEqual(observe(original, name, false, true, undefined, true).events,
        ['outer get', 'choice b', 'middle', 'inner get', 'inner call', 'outer call']);
    }
    for (const opt of [0, 2]) {
      const recovered = await load(published(name, source, opt));
      const faults = [undefined, 'outer get', 'choice a', 'choice b', 'middle', 'inner get', 'inner call', 'outer call'];
      for (const take of [false, true]) for (const ready of [false, true]) {
        for (const fault of faults) for (const replace of [false, true]) {
          const args = [name, take, ready, fault, replace];
          assert.deepEqual(observe(recovered, ...args), observe(original, ...args), JSON.stringify([opt, ...args]));
          ++comparisons;
        }
      }
    }
  }
  const conditional = 'hooks.flag ? current : alternate';
  const joins = {
    'checked-suffix': `(${conditional}) * state.scale`,
    'checked-first': `state.scale * (${conditional})`,
    'retained-choice': 'choice * state.scale',
  };
  for (const [name, expression] of Object.entries(joins)) {
    const retained = name === 'retained-choice' ? `const choice = ${conditional};` : '';
    const source = `export function create(owner, hooks, initial, expose) {
      const run = (left, current) => {
        try {
          const alternate = hooks.alt();
          ${retained}
          return owner.max(left, ${expression});
        } catch (error) {
          return hooks.caught(error);
        }
      };
      expose(run);
      let state = initial;
      return run;
    }`;
    const original = await load(source, 'create');
    if (name === 'checked-suffix') {
      assert.deepEqual(observeJoin(original, true, true, undefined, true),
        {events: ['alternate', 'lookup', 'flag', 'caught TDZ'], value: null});
      assert.deepEqual(observeJoin(original, false, true, undefined, true), {
        events: ['alternate', 'lookup', 'flag', 'scale', 'coerce current', 'coerce scale', 'invoke'],
        value: [11, 6],
      });
    } else if (name === 'checked-first') {
      assert.deepEqual(observeJoin(original, true, true, undefined, true),
        {events: ['alternate', 'lookup', 'caught TDZ'], value: null});
    }
    for (const opt of [0, 2]) {
      const recovered = await load(published(name, source, opt, 24), 'create');
      const faults = [undefined, 'alternate', 'lookup', 'flag', 'scale',
        'coerce current', 'coerce alternate', 'coerce scale', 'invoke'];
      for (const early of [false, true]) for (const take of [false, true]) {
        for (const fault of faults) for (const replace of [false, true]) {
          const args = [early, take, fault, replace];
          assert.deepEqual(observeJoin(recovered, ...args), observeJoin(original, ...args),
            JSON.stringify([name, opt, ...args]));
          ++comparisons;
        }
      }
    }
  }
  const predicates = {
    'checked-predicate': ['cache.has(target) ? cache : target', 'let cache = initial; expose(run);'],
    'retained-predicate-arms': ['cache.has(target) ? left : right', 'let cache = initial; expose(run);'],
    'plain-predicate': ['predicate(target) ? cache : target', 'let cache = initial; expose(run);'],
    'late-predicate-receiver': ['cache.has(target) ? target : cache', 'expose(run); let cache = initial;'],
  };
  for (const [name, [argument, initialization]] of Object.entries(predicates)) {
    const source = `export function setup(owner, predicate, initial, eventual, expose, left, right, caught) {
      function bind() {
        const run = () => {
          try { return owner.open(${argument}); } catch (error) { return caught(error); }
        };
        ${initialization}
        return run;
      }
      const run = bind();
      let target = eventual;
      return run;
    }`;
    const original = await load(source, 'setup');
    if (name === 'checked-predicate') {
      assert.deepEqual(observePredicate(original, true, true, undefined, true),
        {trace: ['outer lookup', 'inner lookup', 'caught TDZ'], result: null});
      assert.deepEqual(observePredicate(original, false, false, undefined, true),
        {trace: ['outer lookup', 'inner lookup', 'predicate call', 'outer call'], result: 'target'});
    } else if (name === 'late-predicate-receiver') {
      assert.deepEqual(observePredicate(original, true, true, undefined, true),
        {trace: ['outer lookup', 'caught TDZ'], result: null});
    }
    for (const opt of [0, 2]) {
      const recovered = await load(published(name, source, opt, 24), 'setup');
      const faults = [undefined, 'outer lookup', 'inner lookup', 'predicate call', 'outer call'];
      for (const early of [false, true]) for (const take of [false, true]) {
        for (const fault of faults) for (const replace of [false, true]) {
          const args = [early, take, fault, replace];
          assert.deepEqual(observePredicate(recovered, ...args), observePredicate(original, ...args),
            JSON.stringify([name, opt, ...args]));
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} checked argument comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
