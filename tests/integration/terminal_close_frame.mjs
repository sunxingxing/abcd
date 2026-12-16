// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-terminal-close-frame-'));
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const body = `
  for (const row of left) {
    const other = right.find(value => value.id === row.id);
    if (!other) return true;
    if (row.status !== other.status) return true;
  }
  return false;
`;
const source = `export class Subject { test(left, right) { ${body} } }`;
const constructorClosures = [
  ['constructor-return', `export class Subject {
    constructor() { this.test = (left, right) => { ${body} }; }
  }`],
  ['derived-constructor-break', `export class Subject extends Object {
    constructor() {
      super();
      this.test = (left, right) => {
        let changed = false;
        for (const row of left) {
          const other = right.find(value => value.id === row.id);
          if (!other || row.status !== other.status) { changed = true; break; }
        }
        return changed;
      };
    }
  }`],
];
const observedConstructor = `let earlier = 1, tag = 2;
  export function update(value) { earlier = value; tag = value + 1; }
  export function readEarlier() { return earlier; }
  export class Subject {
    constructor() {
      this.test = (left, right, observe) => {
        try { ${body} } catch (error) { observe(tag, error); throw error; }
      };
    }
  }`;
const definedMethods = [
  ['defined-quoted', `export class Subject { ["test"](left, right) { ${body} } }`,
    Subject => new Subject()],
  ['defined-static', `const key = () => "test";
    export class Subject { static [key()](left, right) { ${body} } }`, Subject => Subject],
];
const observed = `export class Subject {
  test(left, right, observe) { try { ${body} } catch (error) { observe(error); throw error; } }
}`;
const caughtClosure = `(left, right, observe) => {
  try { ${body} } catch (error) { observe(error).detail; throw error; }
}`;
const closureFactories = [
  ['class-factory', `export class Subject { create() { return ${caughtClosure}; } }`,
    module => new module.Subject().create()],
  ['nested-class-factory', `export class Subject { create() { return () => ${caughtClosure}; } }`,
    module => new module.Subject().create()()],
  ['nested-module-factory', `export function create() { return ${caughtClosure}; }`,
    module => module.create()],
  ['captured-class-factory', `let Subject, readTag;
    {
      let tag = 19;
      Subject = class {
        create(note) { note(tag); return ${caughtClosure}; }
      };
      readTag = () => tag;
    }
    export { Subject, readTag };`,
    module => {
      let seen = 0;
      const closure = new module.Subject().create(value => { seen = value; });
      assert.equal(seen, 19);
      assert.equal(module.readTag(), seen);
      return closure;
    }],
];
const observedFactory = `export class Subject {
  create(seed) {
    let tag = seed;
    const read = () => tag;
    return (left, right, observe) => {
      try { ${body} } catch (error) { observe(read()).detail; throw error; }
    };
  }
}`;
const externalSlotFactory = (moduleSlots, nested) => {
  const outer = Array.from({length: moduleSlots}, (_, i) => `outer${i}`);
  return `
    ${outer.map((slot, i) => `let ${slot} = () => ${i + 3};`).join('\n')}
    export function readModule() { return [${outer.map(slot => `${slot}()`).join(', ')}]; }
    export class Subject {
      create(seed) {
        let tag0 = () => seed, tag1 = () => seed + 1, tag2 = () => seed + 2;
        return ${nested ? '() => ' : ''}(left, right, observe) => {
          if (!tag0 || !tag1 || !tag2) return false;
          try { ${body} } catch (error) { observe(tag2(), error).detail; throw error; }
        };
      }
    }`;
};
const sendable = protectedBody => `export class Subject {
  constructor() { "use sendable"; }
  static test(left, right, observe) {
    observe(Subject);
    ${protectedBody ? `try { ${body} } catch (error) { observe(error).detail; throw error; }` : body}
  }
}`;
const observedClosure = isAsync => `let tag = 'initial';
  export function setTag(value) { tag = value; }
  export ${isAsync ? 'async ' : ''}function test(left, right, observe) {
    try { ${body} } catch (error) { observe(tag, error); }
  }`;
const otherSlot = `let earlier = 'earlier';
  export function readEarlier() { return earlier; }
  ${observedClosure(false)}`;
const definedOtherSlot = `let earlier = 'earlier', tag = 'initial';
  export function readEarlier() { return earlier; }
  export function setTag(value) { tag = value; }
  export class Subject {
    ["test"](left, right, observe) {
      try { ${body} } catch (error) { observe(tag, error); }
    }
  }`;
const caughtLoop = (items, result) => `for (const row of ${items}) {
  try {
    const other = right.find(value => value.id === row.id);
    if (!other) return ${result};
  } catch (error) { observe(error, row); }
}`;
const independentHandlers = `export class Subject {
  test(left, second, right, observe) {
    ${caughtLoop('left', 1)}
    ${caughtLoop('second', 2)}
    return 0;
  }
}`;
const nestedEntry = (condition, entries, iterates = false) => `let Subject, snapshot;
  {
    ${entries.map((value, i) => `let cell${i} = ${value};`).join(' ')}
    ${iterates ? 'for (const step of [7]) {' : ''}
    Subject = class {
      run(rows, schedule, observe, enabled) {
        let disabled = false;
        try {
          for (const row of rows) {
            if (!row.ready || row.key !== "target") continue;
            schedule(() => row.value);
            break;
          }
        } catch (error) {
          if (${condition}) observe(() => cell0);
          throw error;
        }
      }
    };
    snapshot = () => [${entries.map((_, i) => `cell${i}`).join(', ')}${iterates ? ', step' : ''}];
    ${iterates ? '}' : ''}
  }
  export { Subject, snapshot };`;

function traceNestedEntry(module, mode) {
  const events = [];
  const thrown = {};
  const pending = [];
  let count = 0;
  const iterable = {[Symbol.iterator]() {
    events.push('iterator');
    return {
      next() {
        events.push('next');
        if (count++ === 0) return {done: false, value: {ready: false}};
        if (count > 2 || mode === 'exhausted') return {done: true};
        return {done: false, value: {ready: true, key: 'target', value: 6}};
      },
      get return() {
        events.push('get return');
        if (mode === 'getter') throw thrown;
        if (mode === 'absent') return undefined;
        return function () {
          events.push('call return');
          if (mode === 'call') throw thrown;
          return mode === 'primitive' ? 2 : {};
        };
      },
    };
  }};
  try {
    new module.Subject().run(iterable, read => {
      events.push('schedule');
      pending.push(read);
      if (mode === 'body') throw thrown;
    }, () => events.push('observable catch'), true);
    events.push('returned');
  } catch (error) {
    events.push(error === thrown ? 'original exception' : error.name);
  }
  return [events, pending.map(read => read()), module.snapshot()];
}

function exportRecord(name, text, api, level, extension = 'js') {
  const input = join(directory, name + '.' + extension);
  const out = join(directory, `${name}-${api}-O${level}`);
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', `--extension=${extension}`, `--target-api-version=${api}`,
    `--opt-level=${level}`, `--output=${out}.abc`, input]);
  execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
  const record = records.find(r => r.source_status !== 2);
  assert.ok(record);
  return {out, record};
}

async function trace(invoke, mode, mismatch) {
  const events = [], bodyError = {}, closeError = {};
  const row = {id: 'match', status: 1};
  let visits = 0;
  const iterator = {
    next() {
      events.push('next');
      return visits++ ? {done: true} : {done: false, value: row};
    },
    get return() {
      events.push('get return');
      if (mode === 'getter' || mode === 'both' || mode === 'handler-getter') throw closeError;
      if (mode === 'absent') return null;
      if (mode === 'noncallable') return 2;
      return function () {
        assert.equal(this, iterator);
        events.push('call return');
        if (mode === 'call') throw closeError;
        return mode === 'primitive' ? 1 : {};
      };
    },
  };
  const left = {[Symbol.iterator]() { events.push('iterator'); return iterator; }};
  const right = {find(callback) {
    events.push('find');
    if (mode === 'body' || mode === 'both') throw bodyError;
    assert.equal(callback(row), true);
    assert.equal(callback({id: 'other'}), false);
    if (mode === 'exhausted') return row;
    return mismatch ? {status: 0} : undefined;
  }};
  try {
    const result = await invoke(left, right, (tag, caught) => {
      events.push(['observe', tag, caught === bodyError ? 'body' : caught === closeError ? 'close' : caught.name]);
    });
    return {result, events};
  } catch (error) {
    return {error: error === bodyError ? 'body' : error === closeError ? 'close' : error.name, events};
  }
}

function traceIndependentHandlers(Subject, modes) {
  const events = [];
  const sentinel = {};
  const items = modes.map((_, id) => ({
    [Symbol.iterator]() {
      let started = false;
      return {
        next() {
          events.push(['next', id]);
          if (started) return {done: true};
          started = true;
          return {done: false, value: {id}};
        },
        return() {
          events.push(['close', id]);
          return {};
        },
      };
    },
  }));
  const right = {find(matches) {
    const id = modes.findIndex((_, id) => matches({id}));
    assert.notEqual(id, -1);
    events.push(['find', id]);
    if (modes[id] === 'throw') throw sentinel;
    return modes[id] === 'miss' ? undefined : {id};
  }};
  const result = new Subject().test(...items, right, (error, row) => {
    assert.equal(error, sentinel);
    events.push(['caught', row.id]);
  });
  return {result, events};
}

let comparisons = 0;
let definedComparisons = 0;
let closureComparisons = 0;
let constructorComparisons = 0;
let handlerComparisons = 0;
let entryComparisons = 0;
let sendableComparisons = 0;
let observerComparisons = 0;
let factoryComparisons = 0;
try {
  const original = (await load(source)).Subject;
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const {out, record} = exportRecord('terminal', source, api, level);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    assert.equal(record.source_conditional_bindings, undefined);
    const recovered = (await load(readFileSync(join(out, record.source), 'utf8'))).Subject;
    for (const mismatch of [false, true]) {
      for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call', 'primitive', 'body', 'both']) {
        const actual = await trace((left, right) => new recovered().test(left, right), mode, mismatch);
        const expected = await trace((left, right) => new original().test(left, right), mode, mismatch);
        assert.deepEqual(actual, expected, `${api} O${level} ${mode}`);
        ++comparisons;
      }
    }
    for (const [name, text, receiver] of definedMethods) {
      const {out, record} = exportRecord(name, text, api, level);
      assert.equal(record.source_complete, true, `${name} API ${api} O${level}`);
      assert.equal(record.source_conditional_bindings, undefined);
      const originalMethod = receiver((await load(text)).Subject);
      const restoredMethod = receiver((await load(readFileSync(join(out, record.source), 'utf8'))).Subject);
      for (const mismatch of [false, true]) {
        for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call', 'primitive', 'body', 'both']) {
          assert.deepEqual(await trace((left, right) => restoredMethod.test(left, right), mode, mismatch),
            await trace((left, right) => originalMethod.test(left, right), mode, mismatch),
            `${name} API ${api} O${level} ${mode}`);
          ++definedComparisons;
        }
      }
    }
    for (const [name, text] of constructorClosures) {
      const label = `${name} API ${api} O${level}`;
      const {out, record} = exportRecord(name, text, api, level);
      assert.equal(record.source_complete, true, label);
      assert.equal(record.source_conditional_bindings, undefined, label);
      const expected = new (await load(text)).Subject();
      const recovered = new (await load(readFileSync(join(out, record.source), 'utf8'))).Subject();
      for (const mismatch of [false, true]) {
        for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call', 'primitive', 'body', 'both']) {
          assert.deepEqual(await trace(recovered.test, mode, mismatch),
            await trace(expected.test, mode, mismatch), `${label} ${mode}`);
          ++constructorComparisons;
        }
      }
    }
    const observedClose = exportRecord('constructor-observed', observedConstructor, api, level).record;
    assert.equal(observedClose.source_complete, false,
      `constructor-observed API ${api} O${level} acquired an unjustified frame proof`);
    const {out: observedOut, record: observedRecord} = exportRecord('observer', observed, api, level);
    assert.equal(observedRecord.source_complete, true, JSON.stringify(observedRecord));
    assert.equal(observedRecord.source_conditional_bindings, undefined);
    const {Subject: observedSource} = await load(observed);
    const {Subject: observedRestored} = await load(readFileSync(join(observedOut, observedRecord.source), 'utf8'));
    const checkObserver = (type, mode) => trace((left, right, record) =>
      new type().test(left, right, error => record('handler', error)), mode, true);
    for (const mode of ['object', 'getter', 'call', 'primitive', 'body', 'both']) {
      assert.deepEqual(await checkObserver(observedRestored, mode), await checkObserver(observedSource, mode));
      ++observerComparisons;
    }
    for (const isAsync of [false, true]) {
      const text = observedClosure(isAsync);
      const name = isAsync ? 'closure-async' : 'closure-sync';
      const {out, record} = exportRecord(name, text, api, level);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      assert.equal(record.source_conditional_bindings, undefined);
      const published = join(out, record.source);
      const content = readFileSync(published, 'utf8');
      assert.match(content, /\? function\(\) \{ "use sendable"; \}\.constructor : /);
      execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.recompiled.abc`, published]);
      const originalClosure = await load(text);
      const recoveredClosure = await load(content);
      originalClosure.setTag('changed');
      recoveredClosure.setTag('changed');
      for (const mode of ['exhausted', 'object', 'absent', 'body', 'both']) {
        const expected = await trace(originalClosure.test, mode, true);
        const actual = await trace(recoveredClosure.test, mode, true);
        assert.deepEqual(actual, expected, `${api} O${level} ${name} ${mode}`);
        if (mode === 'body' || mode === 'both') assert.deepEqual(actual.events.at(-1), ['observe', 'changed', 'body']);
        ++closureComparisons;
      }
    }
    for (const [name, text] of [['other-slot', otherSlot], ['defined-other-slot', definedOtherSlot]]) {
      const alternateSlot = exportRecord(name, text, api, level).record;
      assert.equal(alternateSlot.source_complete, false, JSON.stringify(alternateSlot));
      const [conditional, ...extra] = alternateSlot.source_conditional_bindings ?? [];
      assert.ok(conditional && !extra.length && conditional.frame_binding_candidates > 0);
      assert.ok(conditional.frame_close_arrivals.some(row => row.kind === 'close_failure'));
      assert.ok(conditional.frame_entry_access_pc > conditional.pc);
    }
    for (const protectedBody of [false, true]) {
      const name = protectedBody ? 'sendable-protected' : 'sendable-prefix';
      const text = sendable(protectedBody);
      const {out, record} = exportRecord(name, text, api, level, 'ts');
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_conditional_bindings, undefined);
      const emitted = join(out, record.source);
      const content = readFileSync(emitted, 'utf8');
      execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.recompiled.abc`, emitted]);
      const {Subject: source} = await load(text);
      const {Subject: restored} = await load(content);
      const receiver = class Other {};
      const check = async (type, mode, mismatch) => {
        const observations = [];
        const result = await trace((left, right, record) => type.test.call(receiver, left, right, value => {
          if (value === type) {
            observations.push(value);
            return;
          }
          record('handler', value);
          return {
            get detail() {
              record('property', value);
              if (mode === 'handler-getter') throw new RangeError();
            },
          };
        }), mode, mismatch);
        assert.equal(observations.length, 1);
        assert.equal(observations[0], type);
        return result;
      };
      for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call',
        'primitive', 'body', 'both', 'handler-getter']) {
        for (const mismatch of [false, true]) {
          assert.deepEqual(await check(restored, mode, mismatch), await check(source, mode, mismatch),
            `${name} API ${api} O${level} ${mode} ${mismatch}`);
          ++sendableComparisons;
        }
      }
      const failure = {};
      assert.throws(() => restored.test.call(receiver, null, null, type => {
        assert.equal(type, restored);
        throw failure;
      }), error => error === failure);
    }
  }
  const independent = (await load(independentHandlers)).Subject;
  for (const level of [0, 1, 2]) {
    const name = 'independent-handlers';
    const {out, record} = exportRecord(name, independentHandlers, 18, level);
    assert.equal(record.source_complete, false);
    assert.ok(record.approximate_source && record.source_approximate && !record.source && !record.source_omitted_members);
    const [conditional, ...extra] = record.source_conditional_bindings ?? [];
    assert.ok(conditional && !extra.length);
    assert.ok(conditional.frame_entry_access_pc > conditional.pc);
    assert.ok(conditional.frame_close_arrivals.filter(row => row.kind === 'close_failure').length >= 4);
    const content = readFileSync(join(out, record.approximate_source), 'utf8');
    assert.match(content, /APPROXIMATE/);
    assert.equal(conditional.approximation_read_pc, conditional.frame_entry_access_pc);
    const recovered = (await load(content)).Subject;
    for (const a of ['match', 'miss', 'throw']) for (const b of ['match', 'miss', 'throw']) {
      const modes = [a, b];
      assert.deepEqual(traceIndependentHandlers(recovered, modes), traceIndependentHandlers(independent, modes),
        `${name} O${level} ${modes}`);
      ++handlerComparisons;
    }
  }
  for (const api of [18, 24]) {
    for (const [name, condition, entries, iterates] of [
      ['terminal-entry', 'disabled', [3]],
      ['terminal-entry-two-cells', 'disabled === true', [3, 5]],
      ['terminal-iteration-entry', 'disabled', [3], true],
    ]) {
      const text = nestedEntry(condition, entries, iterates);
      const {out, record} = exportRecord(name, text, api, 0);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_conditional_bindings, undefined);
      const original = await load(text);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const mode of ['normal', 'exhausted', 'absent', 'getter', 'call', 'primitive', 'body']) {
        assert.deepEqual(traceNestedEntry(recovered, mode), traceNestedEntry(original, mode), `${api} ${name} ${mode}`);
        ++entryComparisons;
      }
    }
    const observedEntry = exportRecord('terminal-entry-observed', nestedEntry('enabled', [3]), api, 0).record;
    assert.equal(observedEntry.source_complete, false, JSON.stringify(observedEntry));
    assert.ok(observedEntry.source_conditional_bindings?.length);
  }
  for (const [name, text, create] of closureFactories) {
    const original = await load(text);
    const check = (factory, mode, mismatch) => trace((left, right, record) =>
      factory(left, right, error => {
        record('handler', error);
        return { get detail() {
          record('property', error);
          if (mode === 'handler-getter') throw new RangeError();
        } };
      }), mode, mismatch);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const {out, record} = exportRecord(name, text, api, level);
      assert.equal(record.source_complete, true, `${name} API ${api} O${level}: ${JSON.stringify(record.source_conditional_bindings)}`);
      assert.equal(record.source_conditional_bindings, undefined);
      const restored = create(await load(readFileSync(join(out, record.source), 'utf8')));
      const expected = create(original);
      for (const mismatch of [false, true]) {
        for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call',
          'primitive', 'body', 'both', 'handler-getter']) {
          assert.deepEqual(await check(restored, mode, mismatch), await check(expected, mode, mismatch),
            `${name} API ${api} O${level} ${mode} ${mismatch}`);
          ++factoryComparisons;
        }
      }
    }
  }
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const {record} = exportRecord('factory-observed-frame', observedFactory, api, level);
    assert.equal(record.source_complete, false, `API ${api} O${level}: observed frame identity`);
    assert.ok(record.source_conditional_bindings?.length);
  }
  let externalSlotComparisons = 0;
  for (const nested of [false, true]) for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    for (const moduleSlots of [1, 4]) {
      const name = `external-slot-${Number(nested)}-${moduleSlots}`;
      const text = externalSlotFactory(moduleSlots, nested);
      const {out, record} = exportRecord(name, text, api, level);
      const [condition, ...others] = record.source_conditional_bindings ?? [];
      assert.equal(record.source_status, 5, `${name} API ${api} O${level}`);
      assert.ok(condition && !others.length, JSON.stringify(record.source_conditional_bindings));
      const range = condition.frame_slot_range;
      if (moduleSlots === 1) {
        assert.ok(range && range.slots === moduleSlots && range.slot >= range.slots,
          `${name} API ${api} O${level}: ${JSON.stringify(condition)}`);
        assert.notEqual(range.creator, condition.method);
        assert.equal(condition.approximation_read_pc, range.pc);
      } else {
        assert.equal(range, undefined, `${name} API ${api} O${level}: allocated alternative slot`);
      }
      const original = await load(text);
      const recovered = await load(readFileSync(join(out, record.approximate_source), 'utf8'));
      assert.deepEqual(recovered.readModule(), original.readModule());
      const run = module => {
        const closure = new module.Subject().create(11);
        return (nested ? closure() : closure)(
          [{id: 'row', status: 2}], [{id: 'row', status: 2}], () => { assert.fail(); });
      };
      // The ordinary route can be compared. The out-of-range VM read
      // cannot be executed as a source-level oracle.
      assert.equal(run(recovered), run(original));
      ++externalSlotComparisons;
    }
  }
  console.log(`${factoryComparisons} nested closure close-path comparisons`);
  console.log(`${externalSlotComparisons} external creator slot boundary comparisons`);
  console.log(`${definedComparisons} defined method close-path comparisons`);
  console.log(`${constructorComparisons} constructor closure close-path comparisons`);
  console.log(`${comparisons} terminal-close and ${closureComparisons} checked closure-path comparisons, ` +
    `${handlerComparisons} independent-handler comparisons, eight complete ArkTS closure outputs, ` +
    `${observerComparisons} handler observer comparisons, eight unsupported alternate slots, ${entryComparisons} module entry comparisons, ` +
    `and ${sendableComparisons} Sendable class binding comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
