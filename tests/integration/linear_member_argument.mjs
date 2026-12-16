// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'linear-member-argument-'));
const marker = new Error('observed effect');
const property = '__argument_prefix_fixture__';
const cases = [
  ['nested', 'return sink.send(input.factory((slot = {}, slot[key] = input.value, slot), input));'],
  ['value-call', 'return sink.send(factory((slot = {}, slot[key] = input.value, slot), input));'],
  ['retained', 'return sink.send((slot = input.make(), slot[key] = input.value, slot), input.after());'],
  ['live-after', 'const result = sink.send((slot = input.make(), slot[key] = input.value, slot)); return [result, slot === input.target];'],
  ['discarded', 'return sink.send((input.target[key] = input.value, input.take()));'],
  ['named', 'return sink.send((input.target.' + property + ' = input.value, input.take()));'],
  ['before-callee', 'input.target[key] = input.value; return sink.send(input.take());'],
  ['literal', 'return sink.send({[key]: input.value});'],
  ['nested-field-store', `return sink.send('tag', {
    before: input.take(), items: (slot = {}, slot[key] = input.value, slot), after: input.after(),
  });`],
  ['nested-field-alias', `const sent = sink.send({
    before: input.take(), items: (slot = input.make(), slot[key] = input.value, slot), after: input.after(),
  }); return [sent, slot === input.target];`],
  ['nested-field-define', `return sink.send('tag', {
    before: input.take(), items: {[key]: input.value}, after: input.after(),
  });`],
  ['store-before-selection', `return sink.send('tag', {
    before: input.take(), items: (slot = {}, slot[key] = input.value, slot),
    options: {baseURL: input.flag ? input.value : input.after()}, end: input.after(),
  });`, true],
  ['store-after-selection', `return sink.send('tag', {
    before: input.take(), options: {baseURL: input.flag ? input.value : input.after()},
    items: (slot = {}, slot[key] = input.value, slot), end: input.after(),
  });`, true],
  ['store-before-short-circuit', `return sink.send('tag', {
    before: input.take(), items: (slot = {}, slot[key] = input.value, slot),
    options: {baseURL: input.flag && input.hasBase() ? input.value : input.after()}, end: input.after(),
  });`, true],
  ['proxy-before-selection', `return sink.send('tag', {
    before: input.take(), items: (slot = input.make(), slot[key] = input.value, slot),
    options: {baseURL: input.flag ? input.value : input.after()}, end: input.after(),
  });`, true],
  ['multiple', 'return sink.send(input.take(), input.after());'],
  ['shared', 'slot = input.take(); return sink.send(slot, input.after(), slot);'],
];
const moduleOf = text => import('data:text/javascript,' + encodeURIComponent(text));

function observe(run, keyKind, failure, selection) {
  const events = [];
  const effect = (kind, detail) => {
    events.push([kind, detail]);
    if (failure === kind) throw marker;
  };
  const symbol = Symbol.for(property);
  const key = keyKind === 'convert' ? {[Symbol.toPrimitive](hint) {
    effect('key', hint);
    return property;
  }} : keyKind === 'symbol' ? symbol : property;
  function shape(value) {
    if (value === target) return 'proxy';
    if (value === produced) return 'factory result';
    if (value && typeof value === 'object') {
      return Reflect.ownKeys(value).map(name => [String(name), value[name]]);
    }
    return value;
  }
  const late = () => { effect('late callee'); return 'late'; };
  const sink = {get send() {
    effect('get callee');
    return function (...args) {
      effect('call', [this === sink, args.map(shape), args[0] === args[2]]);
      return args.map(shape);
    };
  }};
  const mutate = () => Object.defineProperty(sink, 'send', {value: late, configurable: true});
  const target = new Proxy({}, {set(_, name, value) {
    effect('set', [String(name), value]);
    mutate();
    return true;
  }});
  const produced = Object.create(null);
  const factory = function (value, argument) {
    effect('factory', [this === input, argument === input, shape(value)]);
    return produced;
  };
  const input = {
    get factory() {
      effect('get factory');
      return factory;
    },
    get value() { effect('value'); return 17; },
    get target() { effect('get target'); return target; },
    make() { effect('make'); return target; },
    take() { effect('take'); return 'take result'; },
    after() { effect('after'); return 'after result'; },
    get flag() { effect('flag'); return selection > 0; },
    hasBase() { effect('has base'); return selection > 1; },
  };
  Object.defineProperty(Object.prototype, property, {
    configurable: true,
    set(value) { effect('inherited set', value); mutate(); },
  });
  try {
    try { return {events, result: run(sink, key, input, factory)}; }
    catch (error) {
      assert.equal(error, marker);
      return {events, error: failure};
    }
  } finally {
    delete Object.prototype[property];
  }
}

async function checkSavedArgumentOperands() {
  const fixtures = [
    ['initialized', `let base = 4;
      export function set(value) { base = value; }
      export function make() { return function (sink, input) {
        let x = input();
        const result = sink.send(base, -10 * (x -= 1));
        return [result, x];
      }; }`],
    ['two-reads', `let base = 4;
      export function set(value) { base = value; }
      export function make() { return function (sink, input) {
        let x = input();
        const saved = base;
        const result = sink.send(saved, -10 * (x -= 1), saved);
        return [result, x];
      }; }`],
    ['initialized-catch', `let base = 4;
      export function set(value) { base = value; }
      export function make() { return function (sink, input, handle) {
        let x = input();
        try {
          const result = sink.send(base, -10 * (x -= 1));
          return [result, x];
        }
        catch (error) { return handle(error, x); }
      }; }`],
    ['uninitialized', `export function make(early) {
      function run(sink, input) {
        let x = input();
        const result = sink.send(base, -10 * (x -= 1));
        return [result, x];
      }
      early(run);
      let base = 4;
      return run;
    }`],
  ];
  const observe = (module, base, fault, invokeEarly) => {
    const events = [];
    const event = (name, result) => {
      events.push(name);
      if (name === fault) throw marker;
      return result;
    };
    const input = () => event('input', {[Symbol.toPrimitive]() {
      Object.defineProperty(sink, 'send', {
        value() { return event('replaced'); },
      });
      module.set?.(99);
      return event('coerce', 7);
    }});
    const handle = (error, x) => {
      assert.equal(error, marker);
      return event('catch', [typeof x === 'number' ? x : 'before assignment']);
    };
    const invoke = run => {
      try { return run(sink, input, handle); }
      catch (error) {
        if (error === marker) return 'injected';
        assert.ok(error instanceof ReferenceError, String(error));
        return 'TDZ';
      }
    };
    let sink;
    const prepare = () => {
      module.set?.(base);
      sink = {get send() {
        module.set?.(12);
        return event('lookup', function (...args) {
          assert.equal(this, sink);
          return event('send', args);
        });
      }};
    };
    let early;
    const run = module.make(callback => {
      if (invokeEarly) { prepare(); early = invoke(callback); }
    });
    if (invokeEarly) return {events, result: early};
    prepare();
    return {events, result: invoke(run)};
  };
  let count = 0;
  for (const [name, text] of fixtures) {
    const original = await moduleOf(text);
    for (const opt of [0, 1, 2]) {
      const stem = `snapshot-${name}-O${opt}`;
      const source = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(source, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${stem}.mjs`));
      assert.ok(record?.source_complete, stem + ' ' + JSON.stringify(record?.source_failure));
      const recovered = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      for (const base of [0, 31]) {
        const expected = observe(original, base);
        assert.deepEqual(expected.events, ['input', 'lookup', 'coerce', 'send']);
        assert.deepEqual(expected.result, name === 'two-reads' ? [[base, -60, base], 6] :
          [[name === 'uninitialized' ? 4 : 12, -60], 6]);
        for (const early of name === 'uninitialized' ? [false, true] : [false]) {
          if (early) assert.deepEqual(observe(original, base, null, true), {
            events: ['input', 'lookup'], result: 'TDZ',
          });
          for (const fault of [null, 'input', 'lookup', 'coerce', 'send']) {
            assert.deepEqual(observe(recovered, base, fault, early), observe(original, base, fault, early),
              `${stem} base=${base} fault=${fault} early=${early}`);
            ++count;
          }
        }
      }
    }
  }
  return count;
}

async function checkDiscardedFieldEffects() {
  const fixtures = [
    ['and', 'return sink.send({item: (state.ready && state.left, 16)});'],
    ['or', 'return sink.send({item: (state.ready || state.right, 16)});'],
    ['both-arms', 'return sink.send({item: (state.ready ? state.left : state.right, 16)});'],
    ['equal-results', 'return sink.send({item: state.ready && state.left === 1 ? 16 : 16});'],
    ['with-fields', 'return sink.send({before: state.before, item: (state.ready && state.left, 16), after: state.after});'],
    ['with-prefix', 'return sink.send({item: (state.before, state.ready && state.left, 16)});'],
    ['two-effects', 'return sink.send({item: (state.ready && state.left, state.force || state.right, 16)});'],
    ['kept-result', 'return sink.send({item: state.ready ? state.left : state.right});'],
    ['before-lookup', 'const item = (state.ready && state.left, 16); return sink.send({item});'],
  ];
  const observe = (run, ready, force, throwsAt) => {
    const events = [];
    const event = (label, value) => {
      events.push(label);
      if (label === throwsAt) throw marker;
      return value;
    };
    const sink = {get send() {
      return event('lookup', function (value) {
        assert.equal(this, sink);
        assert.equal(Object.getPrototypeOf(value), Object.prototype);
        return event('send', Object.entries(Object.getOwnPropertyDescriptors(value)));
      });
    }};
    const state = {
      get ready() {
        Object.defineProperty(sink, 'send', {
          configurable: true,
          value: function (value) {
            assert.equal(this, sink);
            return event('replacement', Object.entries(Object.getOwnPropertyDescriptors(value)));
          },
        });
        return event('ready', ready);
      },
      get force() { return event('force', force); },
      get left() { return event('left', 1); },
      get right() { return event('right', 2); },
      get before() { return event('before', 3); },
      get after() { return event('after', 4); },
    };
    try { return {events, result: run(sink, state)}; }
    catch (error) {
      assert.equal(error, marker);
      return {events, error: throwsAt};
    }
  };
  let count = 0;
  for (const [name, body] of fixtures) {
    const text = `export function run(sink, state) { ${body} }`;
    const original = await moduleOf(text);
    for (const api of [18, 24]) {
      for (const opt of [0, 1, 2]) {
        const stem = `discarded-field-${name}-api${api}-O${opt}`;
        const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
        writeFileSync(input, text);
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
        execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = records.find(row => row.source_status !== 2);
        assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
        const restored = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
        for (const ready of [true, false]) for (const force of [true, false]) {
          for (const fault of [null, 'lookup', 'ready', 'left', 'right', 'force', 'before', 'after', 'send', 'replacement']) {
            assert.deepEqual(observe(restored.run, ready, force, fault), observe(original.run, ready, force, fault),
              `${stem} ready=${ready} force=${force} fault=${fault}`);
            ++count;
          }
        }
      }
    }
  }
  return count;
}

async function checkIndexedArgumentSelections() {
  const inheritedIndex = 5001;
  const variants = [
    {name: 'indexed', fields: [`${inheritedIndex}: flags[0] ? yes : no`, '42: flags[1] ? no : yes']},
    {name: 'mixed', fields: [`${inheritedIndex}: flags[0] && yes`, 'middle: flags[1] ?? no', '42: flags[2] ? yes : no']},
    {name: 'separately-stored', fields: [`${inheritedIndex}: flags[0] ? yes : no`, '42: flags[1] ? no : yes'], stored: true},
    ...[1, 200, 201, 400].map(count => ({
      name: `width-${count}`,
      fields: Array.from({length: count}, (_, index) => `${inheritedIndex + 3 * index}: flags[${index}] ? yes : no`),
    })),
  ];

  function observe(run, flags, fault) {
    const events = [];
    const hit = (event, value) => {
      events.push(event);
      if (fault === event) throw marker;
      return value;
    };
    const call = label => function (value) {
      assert.equal(this, sink);
      assert.equal(Object.getPrototypeOf(value), Object.prototype);
      return hit(label, Object.getOwnPropertyDescriptors(value));
    };
    const sink = {get send() { return hit('lookup', call('send')); }};
    const state = {
      get yes() { return hit('yes', 8); },
      get no() { return hit('no', 9); },
      flags: new Proxy({}, {get(target, key) {
        Object.defineProperty(sink, 'send', {value: call('replacement'), configurable: true});
        return hit(`flag ${key}`, flags[Number(key) % flags.length]);
      }}),
    };
    const saved = Object.getOwnPropertyDescriptor(Object.prototype, inheritedIndex);
    let inheritedWrites = 0;
    Object.defineProperty(Object.prototype, inheritedIndex, {set() { ++inheritedWrites; }, configurable: true});
    try {
      const value = run(sink, state);
      return {events, value, inheritedWrites};
    } catch (error) {
      assert.equal(error, marker);
      return {events, error: fault, inheritedWrites};
    } finally {
      if (saved) Object.defineProperty(Object.prototype, inheritedIndex, saved);
      else delete Object.prototype[inheritedIndex];
    }
  }

  let comparisons = 0;
  for (const {name, fields, stored} of variants) {
    const object = `{${fields.join(', ')}}`;
    const body = stored ? `const value = ${object}; return sink.send(value);` : `return sink.send(${object});`;
    const text = `export function run(sink, state) {
      const yes = state.yes, no = state.no, flags = state.flags;
      ${body}
    }`;
    const {run: original} = await moduleOf(text);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const stem = `indexed-argument-${name}-${api}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      const keyFaults = new Set([0, Math.floor(fields.length / 2), fields.length - 1]);
      for (const flags of [[false, true, undefined], [true, false, null], [0, 'yes', 1]]) {
        for (const fault of [undefined, 'yes', 'no', 'lookup', 'send', 'replacement',
          ...[...keyFaults].map(index => `flag ${index}`)]) {
          const actual = observe(run, flags, fault);
          assert.deepEqual(actual, observe(original, flags, fault), `${stem} flags=${flags} fault=${fault}`);
          assert.equal(actual.inheritedWrites, 0);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

let comparisons = 0;
try {
  for (const [name, body, conditional] of cases) {
    const text = `export function run(sink, key, input, factory) { let slot; ${body} }`;
    const original = await moduleOf(text);
    for (const opt of [0, 1, 2]) {
      const stem = `${name}-O${opt}`;
      const source = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(source, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => ['.mjs', '.ets'].some(ext => row.planned_source?.endsWith(`/${stem}${ext}`)));
      assert.ok(record?.source_complete, stem + ' ' + JSON.stringify(record?.source_failure));
      const recovered = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      for (const key of ['string', 'convert', 'symbol']) {
        const failures = [null, 'get callee', 'get factory', 'get target', 'key',
          'value', 'inherited set', 'set', 'make', 'take', 'after', 'factory', 'call'];
        if (conditional) failures.push('flag', 'has base');
        for (const selection of conditional ? [0, 1, 2] : [0]) {
          for (const failure of failures) {
            assert.deepEqual(observe(recovered.run, key, failure, selection),
              observe(original.run, key, failure, selection),
              `${stem} key=${key} selection=${selection} failure=${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  const savedArgumentComparisons = await checkSavedArgumentOperands();
  const discardedFieldComparisons = await checkDiscardedFieldEffects();
  const indexedArgumentComparisons = await checkIndexedArgumentSelections();
  console.log(JSON.stringify({comparisons, savedArgumentComparisons, discardedFieldComparisons, indexedArgumentComparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
