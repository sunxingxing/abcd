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

function observeConstruction(factory, {early, ready, select, begin, fault, replace}) {
  const events = [];
  const marker = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const owner = {
    get accept() {
      return event('outer lookup', function(value) {
        assert.equal(this, owner);
        return event('outer call', value);
      });
    },
    skip(item) { return event('skip', item); },
  };
  const service = {
    eligible(item) { assert.equal(this, service); return event('eligible', {enabled: item === 'item'}); },
    get project() {
      return event('inner lookup', function(item) {
        assert.equal(this, service);
        return event('inner call', item);
      });
    },
  };
  function Construct(...values) {
    assert.equal(new.target, Construct);
    event('construct');
    this.values = values;
  }
  const types = {get Result() { return event('constructor lookup', Construct); }};
  const hooks = {
    ready() { return event('ready', ready); },
    pre() {
      if (replace) Object.defineProperty(owner, 'accept', {value() { return event('replacement'); }});
      return event('pre', 'first');
    },
    begin() { return event('begin', begin); },
    get flag() { return event('flag', select); },
    get otherFlag() { return event('other flag', true); },
    get value() { return event('value', 'last'); },
    project(value) { assert.equal(this, hooks); assert.equal(value, service); return event('project', 'inner'); },
    fail(error) {
      assert.equal(error, marker);
      return event('caught');
    },
  };
  const invoke = run => {
    try {
      const result = run('item', 'saved');
      return result instanceof Construct ? result.values : result;
    } catch (error) {
      if (error === marker) return 'threw marker';
      if (error instanceof ReferenceError) return 'threw TDZ';
      throw error;
    }
  };
  let result;
  const run = factory(owner, Construct, hooks, types, service, exposed => {
    if (early) result = invoke(exposed);
  }, 'fallback');
  if (!early) result = invoke(run);
  return {events, result};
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

// An early invocation must only observe the uninitialized key on paths
// that evaluate it. Keep lookup, key coercion, and the later argument ordered.
function observeKey(factory, missing, fault) {
  const events = [], marker = {};
  function step(name, result) {
    events.push(name);
    if (fault === name) throw marker;
    return result;
  }
  const key = {[Symbol.toPrimitive]() { return step('key', 'field'); }};
  const row = {get field() {
    return step('field', missing === 'item' ? null : {get label() { return step('label', 5); }});
  }};
  const input = {
    get head() { return step('head', missing === 'head' ? null : row); },
    get tail() { return step('tail', 9); },
  };
  const host = {get send() {
    return step('lookup', function(...args) {
      assert.equal(this, host);
      return step('call', args.map(value => value === key ? 'same key' : value));
    });
  }};
  function report(error) {
    events.push(error === marker ? 'fault' : error.name);
  }
  const invoke = factory(host, input, key, report, callback => events.push(callback()));
  events.push(invoke());
  return events;
}

async function checkKeys() {
  let count = 0;
  for (const [name, args] of Object.entries({
    guardedKey: 'input?.head[key]?.label, input.tail',
    repeatedKey: 'key, input?.head[key]?.label, input.tail',
    optionalKey: 'input.head?.[key]?.label, input.tail',
  })) {
    const source = `export function factory(host, input, initial, report, expose) {
      const invoke = () => {
        try { return host.send(${args}); } catch (error) { report(error); }
      };
      expose(invoke);
      const key = initial;
      return invoke;
    }`;
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const actual = await load(published(name, source, opt));
      for (const missing of ['none', 'head', 'item']) {
        for (const fault of [undefined, 'lookup', 'head', 'key', 'field', 'label', 'tail', 'call']) {
          assert.deepEqual(observeKey(actual, missing, fault), observeKey(original, missing, fault),
            JSON.stringify([name, opt, missing, fault]));
          ++count;
        }
      }
    }
  }
  return count;
}

try {
  let comparisons = await checkKeys();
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
    for (const opt of [0, 1, 2]) {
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
    for (const opt of [0, 1, 2]) {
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
    for (const opt of [0, 1, 2]) {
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
  const constructions = [
    ['checked-receiver-operand', 'C', 'service.project(item)', 'hooks.flag'],
    ['selected-constructor-operands', 'types.Result', 'service.project(item)', '!!(hooks.flag && hooks.otherFlag)'],
    ['checked-value-operand', 'C', 'hooks.project(service)', 'hooks.flag'],
  ];
  for (const [name, constructor, inner, predicate] of constructions) {
    const source = `export function factory(owner, C, hooks, types, init, expose, rawFallback) {
      const fallback = rawFallback;
      const run = (item, kept) => {
        if (!hooks.ready(item) || !service.eligible(item).enabled) return owner.skip(item);
        try {
          return owner.accept(new ${constructor}(hooks.pre(), hooks.begin() ?? fallback, kept, ${inner},
            (${predicate}) ? hooks.value : undefined));
        } catch (error) { return hooks.fail(error); }
      };
      expose(run);
      let service = init;
      return run;
    }`;
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const actual = await load(published(name, source, opt));
      const faults = [undefined, 'ready', 'eligible', 'outer lookup', 'constructor lookup', 'pre', 'begin',
        'inner lookup', 'inner call', 'project', 'flag', 'other flag', 'value', 'construct', 'outer call'];
      for (const early of [false, true]) for (const ready of [false, true]) for (const select of [false, true])
        for (const begin of [undefined, null, 'chosen']) for (const fault of faults) for (const replace of [false, true]) {
          const args = {early, ready, select, begin, fault, replace};
          assert.deepEqual(observeConstruction(actual, args), observeConstruction(original, args),
            JSON.stringify([name, opt, args]));
          ++comparisons;
        }
    }
  }
  // The binding check and own field writes precede a selected argument.
  // A shared input must retain identity even when the selection throws.
  const dependency = 'data:text/javascript,' + encodeURIComponent(
    'export class Packet { constructor(...items) { this.items = items; } }');
  for (const [name, args] of [
    ['checkedCtor', 'o.head, flag ? o.left : o.right'],
    ['fieldCtor', '{queue: []}, flag ? o.left : o.right, {tail: []}'],
    ['sharedCtor', 'shared, flag ? o.left : o.right, shared'],
    ['bothCtor', 'flag ? {queue: []} : {tail: []}, {tag: []}'],
  ]) {
    const source = `import { Packet } from "fixture";
      export async function run(o, take, flag) {
        const shared = { log: [] };
        return o.emit(take ? new Packet(${args}) : null);
      }`;
    const bind = text => load(text.replace('"fixture"', JSON.stringify(dependency)), 'run');
    const original = await bind(source);
    const trace = async (run, take, flag, fault) => {
      const log = [];
      const read = key => {
        log.push(key);
        if (fault === key) throw key;
        return key;
      };
      const o = {
        get head() { return read('head'); },
        get left() { return read('left'); },
        get right() { return read('right'); },
        get emit() {
          read('lookup');
          return function(packet) {
            read('call');
            const items = packet?.items;
            return [this === o, items, items && items[0] === items[2]];
          };
        },
      };
      try { return [await run(o, take, flag), log]; }
      catch (error) { return [error, log]; }
    };
    for (const opt of [0, 1, 2]) {
      const actual = await bind(published(name, source, opt));
      for (const take of [false, true]) for (const flag of [false, true])
        for (const fault of [undefined, 'lookup', 'head', 'left', 'right', 'call']) {
          assert.deepEqual(await trace(actual, take, flag, fault), await trace(original, take, flag, fault));
          ++comparisons;
        }
    }
  }
  const combine = 'data:text/javascript,export function join(...args) { return args; }';
  for (const [name, args, result] of [
    ['oldOnly', 'n--, x ? x.left : o.right', 'answer'],
    ['oldAndNew', 'n++, x?.left, n', 'answer'],
    ['arrayResult', 'n++, x?.left, n', '[answer, n]'],
    ['objectResult', 'n--, x ? x.left : o.right', '{n, answer}'],
    ['earlyAndLate', 'n, n++, x?.left', '[n, answer]'],
    ['afterCall', 'n++, x?.left', 'n'],
    ['readBefore', 'n, n--, x ? x.left : o.right', 'answer'],
  ]) {
    const source = `import { join } from "fixture";
      export function run(o, x, n) {
        const answer = o.send(join(${args}));
        return ${result};
      }`;
    const bind = text => load(text.replace('"fixture"', JSON.stringify(combine)), 'run');
    const original = await bind(source);
    const trace = (run, take, number, fault) => {
      const events = [];
      const read = (key, value) => {
        events.push(key);
        if (key === fault) throw key;
        return value;
      };
      const n = {valueOf() { return read('convert', number); }};
      const o = {
        get right() { return read('right', 2); },
        get send() {
          return read('get', function(values) {
            return read('send', [this === o, values.map(v => v === n ? 'original' : v)]);
          });
        },
      };
      const x = take ? {get left() { return read('left', 1); }} : null;
      try { return [run(o, x, n), events]; }
      catch (error) { return [error, events]; }
    };
    for (const opt of [0, 1, 2]) {
      const actual = await bind(published(name, source, opt));
      for (const take of [false, true]) for (const number of ['4', 6n])
        for (const fault of [undefined, 'get', 'convert', 'left', 'right', 'send']) {
          assert.deepEqual(trace(actual, take, number, fault), trace(original, take, number, fault));
          ++comparisons;
        }
    }
  }
  // Both selected operands feed a later truth test. A getter can replace
  // the outer method after lookup or throw before the inner call.
  for (const imported of [false, true]) {
    const source = (imported ? 'import {left, right} from "fixture";' : '') + `
      export function run(out, x${imported ? '' : ', left, right'}) {
        return out.push(x.enabled ? left.fold(x.a?.n, right.read(x.b?.n)) || "empty" : 0);
      }`;
    const module = 'data:text/javascript,export const left = {}, right = {}';
    const {left, right} = await import(module);
    const bind = text => load(text.replaceAll('"fixture"', JSON.stringify(module)), 'run');
    const original = await bind(source);
    const trace = (run, enabled, a, b, fault) => {
      const events = [];
      const hit = key => {
        events.push(key);
        if (fault === key) throw key;
      };
      const out = {push(value) { hit('push'); return [this === out, value]; }};
      Object.defineProperty(left, 'fold', {configurable: true, get() {
        hit('lookup');
        return function(u, v) { hit('fold'); return this === left && u + v; };
      }});
      Object.defineProperty(right, 'read', {configurable: true, get() {
        hit('lookup2');
        return function(v) { hit('read'); return this === right ? v : 99; };
      }});
      const x = {enabled, get a() {
        hit('a');
        Object.defineProperty(left, 'fold', {configurable: true, value: () => 88});
        return a;
      }, get b() { hit('b'); return b; }};
      try { return [run(out, x, left, right), events]; }
      catch (error) { return [error, events]; }
    };
    for (const opt of [0, 1, 2]) {
      const actual = await bind(published(imported ? 'checkedSiblings' : 'siblings', source, opt));
      for (const enabled of [false, true]) for (const a of [null, {n: 2}])
        for (const b of [undefined, {n: 3}]) for (const fault of [null, 'lookup', 'a', 'lookup2', 'b', 'read', 'fold']) {
          const args = [enabled, a, b, fault];
          assert.deepEqual(trace(actual, ...args), trace(original, ...args));
          ++comparisons;
        }
    }
  }
  // Repeated truth tests can leave dead register copies. An observable
  // read in a selected arm must still occur exactly once and may throw.
  for (const [name, expression] of Object.entries({
    truth: 'x ? !!y : false',
    bothArms: 'x ? !![] : !!0',
    observed: 'x ? !!y.value : !y.value',
    retained: 'x ? (y.value ? y.value : false) : y',
  })) {
    const source = `export function run(o, x, y, first) {
      try { return o.put(first(), ${expression}); }
      catch (e) { return e; }
    }`;
    const original = await load(source, 'run');
    const trace = (run, x, value, fault) => {
      const log = [];
      const hit = key => {
        log.push(key);
        if (key === fault) throw key;
      };
      const y = {get value() { hit('value'); return value; }};
      const o = {get put() {
        hit('lookup');
        return function(a, b) { hit('call'); return [this === o, a, b === y ? 'identity' : b]; };
      }};
      const result = run(o, x, y, () => { hit('first'); return 42; });
      return [result, log];
    };
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const x of [0, 1]) for (const v of [null, 0, 7])
        for (const fault of [null, 'lookup', 'first', 'value', 'call']) {
          assert.deepEqual(trace(recovered, x, v, fault), trace(original, x, v, fault));
          ++comparisons;
        }
    }
  }
  // The skip edge reads the result saved at the test. A throwing update
  // must keep the previous value unless the handler explicitly replaces it.
  for (const [name, update] of Object.entries({
    simpleSave: 'result = second();',
    optionalSave: 'result = second?.() ?? 11;',
    changedSave: 'result = first(); result = second();',
  })) {
    const source = `export function run(first, second) {
      let result = first() ?? 0;
      if (!result) {
        try { ${update} } catch (e) { return [result, e]; }
      }
      return result;
    }`;
    const original = await load(source, 'run');
    const observe = (fn, value, mode) => {
      const calls = [];
      const first = () => { calls.push('first'); return calls.length === 1 ? value : 91; };
      const second = mode === 'missing' ? undefined : () => {
        calls.push('second');
        if (mode === 'throw') throw 'stop';
        return mode === 'null' ? null : 12;
      };
      const result = fn(first, second);
      if (Array.isArray(result) && result[1] instanceof TypeError) result[1] = 'TypeError';
      return [result, calls];
    };
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const value of [false, 0, '', 3, null, undefined]) for (const mode of ['normal', 'throw', 'missing', 'null']) {
        assert.deepEqual(observe(recovered, value, mode), observe(original, value, mode));
        ++comparisons;
      }
    }
  }
  // A nested call can finish its Reference only after its selected
  // argument is published. Both lookups must survive later mutations.
  for (const [name, fields] of [
    ['singleField', 'count: input.count ?? 2'],
    ['numericFields', 'count: input.count ?? 2, label: input.label ?? 3'],
    ['moreFields', 'count: input.count ?? 2, label: input.label ?? "none"'],
    ['effectfulFallback', 'count: input.count ?? input.next()'],
  ]) {
    const source = `export function run(api, input) {
      try {
        return api.store({item: input.enabled ? api.build({${fields}}) : undefined, tail: input.tail});
      } catch (error) { return error; }
    }`;
    const original = await load(source, 'run');
    const exercise = (fn, enabled, count, fault) => {
      const events = [];
      const event = (name, value) => {
        events.push(name);
        if (name === fault) throw name;
        return value;
      };
      const api = {};
      for (const key of ['store', 'build']) {
        Object.defineProperty(api, key, {configurable: true, get() {
          return event(key, function(value) {
            return event('call ' + key, [this === api, value]);
          });
        }});
      }
      const input = {
        get enabled() { return event('test', enabled); },
        get count() {
          delete api.store;
          delete api.build;
          return event('count', count);
        },
        get label() { return event('label', null); },
        next() { return event('next', 7); },
        get tail() { return event('tail', 1); },
      };
      return [fn(api, input), events];
    };
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const enabled of [true, false]) for (const count of [0, null, undefined, 4]) {
        for (const fault of ['', 'store', 'test', 'build', 'count', 'label', 'next', 'call build', 'tail', 'call store']) {
          assert.deepEqual(exercise(recovered, enabled, count, fault), exercise(original, enabled, count, fault));
          ++comparisons;
        }
      }
    }
  }
  for (const [name, first, extra] of [
    ['paired', 'service.prepare(item.id), item.limit ?? 9', ''],
    ['widePair', 'service.prepare(item.id), item.limit ?? 9', 'item.pad, item.pad, '],
    ['checkedTest', 'service.limit ?? item.pad, item.id', ''],
    ['wideCheckedTest', 'service.limit ?? item.pad, item.id', 'item.pad, service.prepare(item.id), '],
  ]) {
    const source = `
      const service = {};
      export function run(item, hooks) {
        Object.setPrototypeOf(service, hooks);
        try {
          return service.send(${first}, ${extra}service.finish(item));
        } catch (error) { return error; }
      }`;
    const original = await load(source, 'run');
    const exercise = (run, limit, fault) => {
      const events = [];
      let target;
      const hooks = new Proxy({}, {get(_, key, receiver) {
        target ??= receiver;
        if (key === 'limit') return item.limit;
        events.push('get ' + key);
        return function(...args) {
          assert.equal(this, target);
          events.push(key);
          if (fault === key) throw key;
          return key === 'send' ? args : key;
        };
      }});
      const item = {
        id: 1,
        get limit() {
          events.push('limit');
          if (fault === 'limit') throw fault;
          return limit;
        },
        get pad() { events.push('pad'); return 2; },
      };
      return [run(item, hooks), events];
    };
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const limit of [0, null, undefined]) for (const fault of ['', 'prepare', 'limit', 'finish', 'send']) {
        assert.deepEqual(exercise(recovered, limit, fault), exercise(original, limit, fault));
        ++comparisons;
      }
    }
  }
  for (const [name, expression] of [
    ['tagChoice', 'x.value ?? x.fallback()'],
    ['tagMethod', 'x.read() ?? x.fallback()'],
    ['tagDirect', 'x.value'],
  ]) {
    const source = 'export function run(obj,x){return obj.tag`left${' + expression + '}right`;}';
    const original = await load(source, 'run');
    const observeTag = (run, value, fault) => {
      const events = [];
      const obj = {get tag() {
        events.push('lookup');
        if (fault === 'lookup') throw fault;
        return function(strings, result) {
          events.push('call');
          return [this === obj, [...strings], [...strings.raw], result];
        };
      }};
      const x = {
        get value() {
          events.push('value');
          delete obj.tag;
          if (fault === 'value') throw fault;
          return value;
        },
        read() { events.push('read'); return this.value; },
        fallback() {
          events.push('fallback');
          if (fault === 'fallback') throw fault;
          return 7;
        },
      };
      try { return [run(obj, x), events]; }
      catch (error) { return [error, events]; }
    };
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const value of [null, undefined, 0]) for (const fault of ['', 'lookup', 'value', 'fallback']) {
        assert.deepEqual(observeTag(recovered, value, fault), observeTag(original, value, fault));
        ++comparisons;
      }
    }
  }
  for (const [name, body] of [
    ['spreadThenEffect', 'return target.emit({...source}, (step(), 3));'],
    ['spreadLater', 'return target.emit(1, {...source}, (step(), 3));'],
    ['sharedSpread', 'const copy = {...source}; return target.emit(copy, (step(), copy));'],
  ]) {
    const source = `export function run(target, source, step) {
      try { ${body} } catch (error) { return error; }
    }`;
    const original = await load(source, 'run');
    const exercise = (run, fault) => {
      const trace = [];
      const mark = key => {
        trace.push(key);
        if (key === fault) throw key;
      };
      const target = {get emit() {
        mark('lookup');
        return function(...args) {
          mark('call');
          return [this === target, args[0] === args[1], args];
        };
      }};
      const input = {get field() {
        mark('spread');
        return 5;
      }};
      const result = run(target, input, () => {
        mark('step');
        delete target.emit;
      });
      return [result, trace];
    };
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const fault of ['', 'lookup', 'spread', 'step', 'call']) {
        assert.deepEqual(exercise(recovered, fault), exercise(original, fault));
        ++comparisons;
      }
    }
  }
  // A later member call can change the constructor's candidate root.
  // Test a saved optional read, a composed sibling, and an independent reread.
  const moduleUrl = 'data:text/javascript,' + encodeURIComponent(`
    export const fallback = 23;
    export class Pair {
      constructor(first, second) { this.items = [first, second]; }
      add(value) { this.items.push(value); }
    }`);
  for (const [name, first, second] of [
    ['savedPair', 'b.key', 'saved ?? fallback'],
    ['composedPair', '"" + (b?.key ?? "") + "!"', 'saved ?? fallback'],
    ['freshPair', 'b.key', 'a?.item ?? fallback'],
  ]) {
    const source = `import {Pair, fallback} from "${moduleUrl}";
      export function run(a, b) {
        const saved = a?.item;
        if (!b?.key) return;
        const pair = new Pair(${first}, ${second});
        pair.add(b?.extra ?? new Date(0));
        return pair;
      }`;
    const original = await load(source, 'run');
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const value of [undefined, null, false, 0, 7]) for (const key of [0, 1]) {
        const observePair = run => {
          const log = [];
          const result = run({get item() { log.push('item'); return log.length === 1 ? value : 42; }},
            {get key() { log.push('key'); return key; }, get extra() { log.push('extra'); return value; }});
          return [log, result?.items];
        };
        assert.deepEqual(observePair(recovered), observePair(original));
        ++comparisons;
      }
    }
  }
  // Reading the method can change the optional input before either field.
  // Only the original comparison may supply both fields of the saved case.
  for (const [name, expression] of [
    ['savedFlag', 'const flag = input?.enabled === true; return port.emit({a: flag ? 1 : 2, b: flag});'],
    ['nestedFlag', 'const flag = input?.enabled === true; return port.emit({a: flag ? 1 : 2, b: input?.count ?? (flag ? 3 : 4)});'],
    ['lateFlag', 'return port.emit({a: input?.enabled === true ? 1 : 2, b: input?.enabled === true});'],
  ]) {
    const source = `export function run(input, port) { ${expression} }`;
    const original = await load(source, 'run');
    for (const opt of [0, 1, 2]) {
      const recovered = await load(published(name, source, opt), 'run');
      for (const initial of [true, false, null]) for (const fault of ['', 'read', 'lookup', 'call']) {
        const exercise = run => {
          const events = [], marker = {};
          const event = key => {
            events.push(key);
            if (key === fault) throw marker;
          };
          let enabled = initial;
          const input = initial === null ? null : {get enabled() { event('read'); return enabled; }};
          const port = {get emit() {
            event('lookup');
            enabled = !enabled;
            return function (value) { assert.equal(this, port); event('call'); return value; };
          }};
          try { return [events, run(input, port)]; }
          catch (error) { assert.equal(error, marker); return [events, 'thrown']; }
        };
        assert.deepEqual(exercise(recovered), exercise(original), name);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} checked argument comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
