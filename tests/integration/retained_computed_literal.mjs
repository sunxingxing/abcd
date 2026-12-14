// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'retained-computed-literal-'));
const symbol = Symbol('field');
const failure = new Error('original failure');
const cases = [
  ['capture', 'return {[key]: hooks.values[index++]};', 'value'],
  ['prefix', "return {['prefix' + index]: hooks.first(), [key]: hooks.values[index++]};", 'prefix'],
  ['suffix', "return {['prefix' + index]: hooks.values[index++], last: hooks.first()};", 'suffix'],
  ['independent-effects', 'return {[key]: (hooks.tick(), hooks.values[index++])};', 'sequence'],
  ['loop', `let result = {};
    for (let n = 0; n < 3; n++) {
      result = {[key]: hooks.values[index++]};
      hooks.observe(result);
    }
    return result;`, 'loop'],
  ['early-coercion', 'return {[key]: hooks.values[index++], last: hooks.first()};', null],
  ['two-dynamic-keys', 'return {[key]: hooks.values[index++], [hooks.key]: hooks.values[index++]};', null],
  ['buffered-prefix', 'return {first: hooks.first(), [key]: hooks.values[index++]};', 'buffered'],
  ['exception-handler', 'try { return {[key]: hooks.values[index++]}; } catch(e) { return [index, e]; }', null],
];

function oracle(kind, key, hooks) {
  let index = 0;
  return () => {
    if (kind === 'loop') {
      let result = {};
      for (let n = 0; n < 3; n++) {
        const value = hooks.values[index++];
        result = {[key]: value};
        hooks.observe(result);
      }
      return result;
    }
    if (kind === 'suffix') {
      const first = 'prefix' + index;
      const value = hooks.values[index++];
      return {[first]: value, last: hooks.first()};
    }
    const prefix = kind === 'prefix' ? {['prefix' + index]: hooks.first()} :
      kind === 'buffered' ? {first: hooks.first()} : {};
    if (kind === 'sequence') hooks.tick();
    // Ark DEFINEFIELDBYVALUE converts an evaluated key only after its RHS.
    const value = hooks.values[index++];
    return {...prefix, [key]: value};
  };
}

function observe(make, keyKind, throwsAt) {
  const events = [];
  const copies = [];
  const event = label => {
    events.push(label);
    if (label === throwsAt) throw failure;
  };
  const key = keyKind === 'coercion' ? {[Symbol.toPrimitive]() {
    event('coerce');
    return 'tracked';
  }} : keyKind;
  const values = new Proxy([11, 22, 33, 44, 55, 66], {get(target, name) {
    event('read ' + name);
    return target[name];
  }});
  const hooks = {
    get values() { event('values'); return values; },
    first() { event('first'); return 7; },
    tick() { event('tick'); },
    observe(value) { event('observe'); copies.push(value); },
  };
  const describe = value => {
    assert.equal(Object.getPrototypeOf(value), Object.prototype);
    return Object.getOwnPropertyDescriptors(value);
  };
  const read = make(key, hooks);
  const results = [];
  const identities = new Set();
  for (let run = 0; run < 2; run++) {
    try {
      const result = read();
      results.push(describe(result));
      identities.add(result);
    } catch (error) {
      assert.equal(error, failure);
      results.push('threw');
    }
  }
  return {events, results, observed: copies.map(describe),
    identities: identities.size, observedIdentities: new Set(copies).size};
}

async function checkNestedCatchSnapshots() {
  const cases = [
    ['nested-mutable', '{head: fn(0), inner: {first: fn(1), last: fn(state = 2)}, tail: fn(3)}'],
    ['nested-uniform', '{head: fn(0), inner: {first: fn(1), last: fn(2)}, tail: fn(state = 3)}'],
    ['three-levels', '{head: fn(0), mid: {read: fn(state = 1), inner: {first: fn(2), last: fn(state = 3)}}}'],
  ];
  const observe = (run, throwsAt) => {
    const calls = [];
    const result = run(value => {
      calls.push(value);
      if (calls.length === throwsAt) throw failure;
      return {value};
    });
    return {calls, result};
  };
  let comparisons = 0;
  for (const [name, literal] of cases) {
    const reference = `export function run(fn) {
      let state = 1;
      try { return ${literal}; } catch (error) { return [error, state]; }
    }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(reference));
    for (const opt of [0, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, reference);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const source = readFileSync(join(output, record.source), 'utf8');
      const restored = await import('data:text/javascript,' + encodeURIComponent(source) + '#' + stem);
      for (const throwsAt of [0, 1, 2, 3, 4]) {
        assert.deepEqual(observe(restored.run, throwsAt), observe(original.run, throwsAt), stem);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

async function checkRetainedObjectMutations() {
  const cases = [
    ['final-spread', '{first: input.read(index++), ...input.spread()}'],
    ['separated-inputs', '{first: input.read(index++), second: (input.tick(), index), ...input.spread()}'],
    ['selected-prefix', '{first: input.read(flag ? 1 : 2), ...input.spread()}'],
    ['retained-selection', '{first: input.read(index++), second: (input.tick(), flag ? input.left() : input.right()), ...input.spread()}'],
    ['final-prototype', '{first: input.read(index++), __proto__: input.spread()}'],
    ['nested-after-spread', '{...input.spread(), first: flag ? input.left() : input.right(), second: {nested: input.item ?? input.fallback()}, last: input.tick()}'],
    ['nested-without-spread', '{first: flag ? input.left() : input.right(), second: {nested: input.item ?? input.fallback()}, last: input.tick()}'],
    ['early-spread', '{first: input.read(index++), ...input.spread(), last: input.tick()}', 'refused'],
  ];
  const observe = (create, kind, throwsAt, flag) => {
    const events = [];
    const effect = (label, value) => {
      events.push(label);
      if (label === throwsAt) throw failure;
      return value;
    };
    const spread = kind === 'proxy' ? new Proxy({
      get first() { return effect('getter', 15); },
      ['__proto__']: 22,
      [symbol]: 23,
    }, {
      ownKeys(target) { return effect('ownKeys', Reflect.ownKeys(target)); },
      getOwnPropertyDescriptor(target, key) {
        return effect(`descriptor ${String(key)}`, Reflect.getOwnPropertyDescriptor(target, key));
      },
      get(target, key, receiver) {
        return effect(`get ${String(key)}`, Reflect.get(target, key, receiver));
      },
    }) : kind;
    const read = create(5, flag);
    const objects = new Set();
    const results = [];
    for (let run = 0; run < 2; run++) {
      try {
        const object = read({
          read(value) { return effect(`read ${value}`, value); },
          tick() { return effect('tick', 6); },
          left() { return effect('left', 7); },
          right() { return effect('right', 8); },
          get item() { return effect('item', flag ? null : false); },
          fallback() { return effect('fallback', 9); },
          spread() { return effect('spread', spread); },
        });
        const prototype = Object.getPrototypeOf(object);
        const properties = Reflect.ownKeys(object).map(key => [key, Object.getOwnPropertyDescriptor(object, key)]);
        objects.add(object);
        results.push({properties, prototype: prototype === Object.prototype ? 'ordinary' :
          prototype === spread ? 'supplied' : 'unexpected'});
      } catch (error) {
        assert.equal(error, failure);
        results.push('threw');
      }
    }
    return {events, results, identities: objects.size};
  };
  let comparisons = 0;
  for (const [name, literal, expected] of cases) {
    const reference = `export function create(index, flag) {
      return function(input) { return ${literal}; };
    }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(reference));
    if (expected === 'refused') {
      const {events} = observe(original.create, 'proxy', null, true);
      assert.ok(events.indexOf('getter') < events.indexOf('tick'));
    }
    for (const opt of [0, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, reference);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record, stem);
      if (expected === 'refused') {
        assert.equal(record.source_status, 3, stem);
        assert.ok(record.source_failure.causes.some(cause =>
          cause.domain === 'abcd::source::EvaluationInputCheck' && cause.value === 8), stem);
        continue;
      }
      assert.ok(record.source_complete, `${stem} ${JSON.stringify(record.source_failure)}`);
      const restored = await import('data:text/javascript,' + encodeURIComponent(readFileSync(join(output, record.source), 'utf8')));
      for (const kind of ['proxy', null, 8, 'xy']) {
        for (const at of [null, 'read 5', 'tick', 'left', 'right', 'item', 'fallback',
          'spread', 'ownKeys', 'descriptor first', 'get first', 'getter']) {
          for (const flag of [true, false]) {
            assert.deepEqual(observe(restored.create, kind, at, flag),
              observe(original.create, kind, at, flag), `${stem} ${kind} ${at} ${flag}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function checkRetainedFinalSelection() {
  const read = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  const observe = (run, ready, active, failureAt) => {
    const events = [];
    const field = {};
    const argumentsSeen = [];
    const note = (label, value) => {
      events.push(label);
      if (label === failureAt) throw failure;
      return value;
    };
    const dispatch = label => function (...args) {
      assert.equal(this, receiver);
      argumentsSeen.push(args);
      return note(label, args.find(value => typeof value === 'object'));
    };
    const receiver = {get dispatch() { return note('get dispatch', dispatch('dispatch')); }};
    const flags = {
      get ready() {
        Object.defineProperty(receiver, 'dispatch', {value: dispatch('replacement dispatch')});
        return note('get ready', function () {
          assert.equal(this, flags);
          return note('ready', ready);
        });
      },
      active(value) { assert.equal(this, flags); assert.equal(value, 7); return note('active', active); },
      coords() { return note('coords', field); },
      category() { return note('category', 3); },
      before() { return note('before', 10); },
      after() { return note('after', 11); },
      observe(value) { note(`observe ${value}`); },
    };
    try {
      const result = run(receiver, flags, field, 3, 7);
      assert.equal(result.coords, field);
      assert.equal(Object.getPrototypeOf(result), Object.prototype);
      return {events, argumentsSeen,
        fields: Reflect.ownKeys(result).map(key => [key, Object.getOwnPropertyDescriptor(result, key)])};
    } catch (error) {
      assert.equal(error, failure);
      return {events, argumentsSeen, threw: true};
    }
  };
  const tail = '...((flags.ready() && !!flags.active(size)) && {priority: 8, size})';
  const literal = `{kind: 1, coords, category, ${tail}}`;
  const fixtures = [
    ['entry-values', `return ${literal};`, ['coords', 'category']],
    ['evaluated-values', `return {kind: 1, coords: flags.coords(), category: flags.category(), ${tail}};`,
      ['coords', 'category']],
    ['member', `return receiver.dispatch(${literal});`, ['get dispatch', 'dispatch']],
    ['sibling-arguments', `return receiver.dispatch(flags.before(), ${literal}, flags.after());`,
      ['get dispatch', 'before', 'after', 'dispatch']],
    ['observed-condition', `const selected = flags.ready() && !!flags.active(size);
      flags.observe(selected);
      return receiver.dispatch({kind: 1, coords, category, ...(selected && {priority: 8, size})});`,
      ['observe false', 'observe true', 'get dispatch', 'replacement dispatch']],
  ];
  let comparisons = 0;
  for (const [name, body, sites] of fixtures) {
    const reference = `export function run(receiver,flags,coords,category,size,condition,make) {
      ${body}
    }`;
    const original = await read(reference);
    for (const api of [12, 24]) for (const opt of [0, 2]) {
      const stem = `retained-final-selection-${name}-${api}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, reference);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const rendered = readFileSync(join(output, record.source), 'utf8');
      const restored = await read(rendered);
      writeFileSync(input, rendered);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      for (const ready of [false, true]) for (const active of [false, true]) {
        for (const site of [null, 'get ready', 'ready', 'active', ...sites]) {
          assert.deepEqual(observe(restored, ready, active, site), observe(original, ready, active, site), stem);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkSelectedFieldCalls() {
  const dependency = './selected-field-dependency.mjs';
  const url = pathToFileURL(join(root, dependency)).href;
  writeFileSync(join(root, dependency), 'export let keys, lib; export function set(k, l) { keys = k; lib = l; }');
  const {set} = await import(url);
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(
    text.replace(/^import lazy /gm, 'import ').replaceAll(dependency, url)))).run;
  const observe = async (run, branch, enabled, fault) => {
    const events = [];
    const note = (name, value) => {
      events.push(name);
      if (fault === events.length) throw failure;
      return value;
    };
    const group = {
      get first() { return note('key first', '__proto__'); },
      get dynamic() { return note('key selected', 'setting'); },
      get second() { return note('key second', 'second'); },
      get last() { return note('key last', symbol); },
    };
    const keys = {get group() { return note('get keys', group); }};
    const lib = {
      get make() {
        return note('get make', function(value) {
          assert.equal(this, lib);
          assert.deepEqual(Object.getOwnPropertyDescriptors(value), {
            items: {value: [], writable: true, enumerable: true, configurable: true},
          });
          return note('make', 'created');
        });
      },
      get normalize() {
        return note('get normalize', function(value) {
          assert.equal(this, lib);
          return note('normalize', value * 2);
        });
      },
    };
    const state = {
      start() { return note('start', 12); },
      get kind() { return note('kind', branch ? 7 : 8); },
      get value() { return note('second', 13); },
      get detail() { return note('detail', 14); },
      get enabled() { return note('enabled', enabled); },
      get priority() { return note('priority', 1); },
      get extra() { return note('extra', 15); },
      get payload() { return note('payload', 16); },
      fail(error) { assert.equal(error, failure); return note('catch', 'caught'); },
    };
    let retained;
    const host = {
      install(receiver, value) {
        assert.equal(this, host);
        assert.equal(receiver, state);
        retained = value;
        note('install');
      },
      finish(receiver, value) {
        assert.equal(this, host);
        assert.equal(receiver, state);
        assert.equal(value, retained);
        return note('finish', value);
      },
    };
    set(keys, lib);
    try {
      const output = await run(host, state, 7, keys, lib);
      if (output === 'caught') return {events, completion: output};
      assert.equal(Object.getPrototypeOf(output), Object.prototype);
      assert.equal(output.setting, branch ? 'created' : 16);
      assert.equal(output.flag, enabled ? 1 : 7);
      return {events, properties: Reflect.ownKeys(output).map(key =>
        [key, Object.getOwnPropertyDescriptor(output, key)])};
    } catch (error) {
      assert.equal(error, failure);
      return {events, completion: 'thrown'};
    }
  };
  let checked = 0;
  for (const [name, field, guarded] of [
    ['named', 'setting', false], ['computed', '[keys.group.dynamic]', false],
    ['protected', 'setting', true], ['effectful-default', 'setting', false],
  ]) for (const lazy of [false, true]) {
    const fallback = name === 'effectful-default' ? 'state.priority' : '1';
    const construct = `const initial = state.start();
      const record = {
        [keys.group.first]: initial,
        ${field}: state.kind === kind ? lib.make({items: []}) : lib.normalize(state.kind),
        operand: kind, [keys.group.second]: state.value,
        detail: lib.normalize(state.detail), flag: state.enabled ? ${fallback} : kind,
        tail: lib.normalize(state.extra), [keys.group.last]: state.payload,
      };
      host.install(state, record);
      return ${guarded ? '' : 'await '}host.finish(state, record);`;
    const source = `${lazy ? `import lazy {keys, lib} from "${dependency}";` : ''}
      export ${guarded ? '' : 'async '}function run(host, state, kind${lazy ? '' : ', keys, lib'}) {
        ${guarded ? `try { ${construct} } catch (error) { return state.fail(error); }` : construct}
      }`;
    const original = await load(source);
    for (const api of [18, 24]) for (const opt of [0, 2]) {
      const stem = `selected-field-${name}-${lazy}-${api}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      const restored = await load(readFileSync(emitted, 'utf8'));
      for (const branch of [false, true]) for (const enabled of [false, true]) {
        const {events} = await observe(original, branch, enabled, 0);
        for (let fault = 0; fault <= events.length; ++fault) {
          assert.deepEqual(await observe(restored, branch, enabled, fault),
            await observe(original, branch, enabled, fault), `${stem}/${branch}/${enabled}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

let comparisons = 0;
async function checkCrossBlockFieldValues() {
  const cases = [
    ['computed', '"original"', '{[hooks.first]: saved, [hooks.second]: other}'],
    ['mixed', '"original"', '{first: saved, [hooks.second]: other}'],
    ['named', '"original"', '{first: saved, second: other}'],
    ['observed', 'hooks.read()', '{[hooks.first]: saved, [hooks.second]: other}'],
  ];
  const observe = (run, branch, mode, fault) => {
    const trace = [];
    let current = 'before branch';
    const event = (name, value) => {
      trace.push(name);
      if (name === fault) throw failure;
      return value;
    };
    const hooks = {
      read() { return event('read', current); },
      get before() { return event('condition', branch); },
      note() { current = 'after branch'; event('branch'); },
      get first() {
        event('first key');
        return mode === 'symbol' ? symbol : {[Symbol.toPrimitive]() { return event('coerce', '__proto__'); }};
      },
      get second() { return event('second key', mode === 'collision' ? '__proto__' : 'second'); },
    };
    try {
      const value = run(hooks);
      return {trace, ordinary: Object.getPrototypeOf(value) === Object.prototype,
        rows: Reflect.ownKeys(value).map(key => [key, Object.getOwnPropertyDescriptor(value, key)])};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, threw: true};
    }
  };
  let comparisons = 0;
  for (const [name, value, fields] of cases) {
    const source = `export function run(hooks) {
      const saved = ${value}, other = "ending";
      if (hooks.before) hooks.note();
      return ${fields};
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(root, `cross-block-field-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const stem = `cross-block-field-${name}-O${opt}`;
      const output = join(root, stem), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const text = readFileSync(join(output, record.source), 'utf8');
      const {run: recovered} = await import('data:text/javascript,' + encodeURIComponent(text) + '#' + stem);
      for (const branch of [false, true]) for (const mode of ['symbol', 'computed', 'collision']) {
        for (const fault of [null, 'read', 'condition', 'branch', 'first key', 'coerce', 'second key']) {
          assert.deepEqual(observe(recovered, branch, mode, fault), observe(original, branch, mode, fault),
            `${stem}/${branch}/${mode}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  console.log(`${await checkCrossBlockFieldValues()} cross-block field behavior comparisons`);
  for (const [name, body, kind] of cases) {
    for (const opt of [0, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(input, `export function make(key, hooks) {
        let index = 0;
        return () => { ${body} };
      }`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${stem}.mjs`) ||
        row.planned_source?.endsWith(`/${stem}.ets`));
      assert.ok(record, stem);
      if (!kind) {
        assert.equal(record.source_status, 3, stem);
        assert.ok(record.source_failure.causes.some(cause =>
          cause.domain === 'abcd::source::EvaluationInputCheck' && cause.value === 8), stem);
        continue;
      }
      assert.equal(record.source_complete, true, stem + JSON.stringify(record.source_failure));
      const source = readFileSync(join(output, record.source), 'utf8');
      const {make} = await import('data:text/javascript,' + encodeURIComponent(source));
      let inheritedWrites = 0;
      const inherited = Object.getOwnPropertyDescriptor(Object.prototype, 'tracked');
      Object.defineProperty(Object.prototype, 'tracked', {
        configurable: true, set() { inheritedWrites++; },
      });
      try {
        for (const key of ['tracked', '__proto__', 'coercion', 'prefix0', symbol, 5]) {
          for (const throwsAt of [null, 'first', 'tick', 'values', 'read 0', 'read 1', 'coerce', 'observe']) {
            const expected = observe((...args) => oracle(kind, ...args), key, throwsAt);
            assert.deepEqual(observe(make, key, throwsAt), expected, `${stem} ${String(key)} ${throwsAt}`);
            comparisons++;
          }
        }
      } finally {
        if (inherited) Object.defineProperty(Object.prototype, 'tracked', inherited);
        else delete Object.prototype.tracked;
      }
      assert.equal(inheritedWrites, 0, stem);
    }
  }
  const initialized = [
    ['initialized-object', '{__proto__: null, first: entry, second: entry}', 'keyName()'],
    ['initialized-arrays', '[[entry, entry], [entry]]', 'Symbol.iterator'],
    ['initialized-mixed', '{first: [entry], second: entry}', 'keyName()'],
  ];
  for (const [name, literal, key] of initialized) {
    const reference = `let entry = 3;
      export function setEntry(value) { entry = value; }
      export function keyName() { return 'method'; }
      export const ready = ${literal};
      export const named = {[${key}]: function () { return entry; }};
    `;
    const expected = await import('data:text/javascript,' + encodeURIComponent(reference));
    for (const opt of [0, 2]) {
      expected.setEntry(3);
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, reference);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_evaluation)}`);
      const restored = readFileSync(join(output, record.source), 'utf8');
      const actual = await import('data:text/javascript,' + encodeURIComponent(restored) + '#' + stem);
      const keys = Reflect.ownKeys(expected.named);
      assert.deepEqual(Reflect.ownKeys(actual.named), keys);
      assert.equal(actual.named[keys[0]].name, expected.named[keys[0]].name);
      for (const value of [3, undefined, null, 7]) {
        actual.setEntry(value);
        expected.setEntry(value);
        assert.deepEqual(actual.ready, expected.ready);
        assert.equal(actual.named[keys[0]](), expected.named[keys[0]]());
        ++comparisons;
      }
    }
  }
  comparisons += await checkNestedCatchSnapshots();
  comparisons += await checkRetainedObjectMutations();
  comparisons += await checkRetainedFinalSelection();
  console.log(JSON.stringify({comparisons, selectedFieldCalls: await checkSelectedFieldCalls()}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
