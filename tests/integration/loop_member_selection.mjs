// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const scratch = mkdtempSync(join(tmpdir(), 'abcd-retained-call-selection-'));
const cases = [null, undefined, 'object'];
const failureSites = [undefined, 'length', 'pop getter', 'pop', 'debug getter', 'field', 'coercion', 'debug'];

function observe(run, item, failure) {
  const trace = [];
  const raised = new Error('sentinel');
  const sender = {};
  const step = name => {
    trace.push(name);
    if (failure === name) throw raised;
  };
  const object = {get objectId() {
    step('field');
    return {[Symbol.toPrimitive]() { step('coercion'); return 42; }};
  }};
  const items = [object, item === 'object' ? object : item];
  const list = {
    get length() { step('length'); return items.length; },
    get pop() {
      step('pop getter');
      return function () {
        assert.equal(this, list);
        step('pop');
        return items.pop();
      };
    },
  };
  const log = {get debug() {
    step('debug getter');
    return function (tag, receiver, text) {
      assert.equal(this, log);
      assert.equal(tag, 'tag');
      assert.equal(receiver, sender);
      trace.push(text);
      step('debug');
    };
  }};
  const result = run(log, 'tag', sender, list);
  if (!Array.isArray(result)) return {trace, result};
  assert.equal(result[1], sender);
  assert.equal(result[2], raised);
  return {trace, caughtAt: result[0]};
}

// Substitute an already initialized binding in Node. The compiled input
// still exercises both the eager and lazy module read/guard pairs.
function load(source) {
  const portableSource = source.replace(/^import (?:lazy )?\{\s*log\s*\} from ["']dep["'];\s*$/m,
    'let log; export function setLog(value) { log = value; }');
  assert.notEqual(portableSource, source);
  return import(`data:text/javascript,${encodeURIComponent(portableSource)}`);
}

const guardedChoices = {
  assignment: `let column = types.text;
      if (row.kind === 1) column = types.number;
      await call(column, row);`,
  nested: `const column = row.kind === 1 ? (row.more ? types.extra : types.number) : types.text;
      await call(column, row);`,
  awaitValue: `const column = row.kind === 1 ? await types.number : types.text;
      await call(column, row);`,
  optional: `const column = row.kind === 1 ? types.number?.id : types.text;
      await call(column, row);`,
  changedState: `let column = types.text;
      if (row.kind === 1) column = types.number;
      await call(column, row);
      cursor = change(cursor, row);
      const other = row.kind === 2 ? types.extra : types.text;
      await call(other, row);`,
};

async function loadGuardedLoop(source) {
  const portable = source.replace(/^import \{\s*types\s*\} from ["']dep["'];\s*$/m,
    'let types; export function setTypes(value) { types = value; }');
  assert.notEqual(portable, source);
  return import(`data:text/javascript,${encodeURIComponent(portable)}`);
}

async function observeGuardedLoop(module, rows, fault, close, number) {
  const events = [];
  const userError = new Error('original operation');
  const closeError = new Error('iterator close');
  const point = (event, value) => {
    events.push(event);
    if (event === fault) throw userError;
    return value;
  };
  const initial = {id: 'initial'};
  const changed = {id: 'changed'};
  module.setTypes({
    get text() { return point('text', 'text'); },
    get number() { return point('number', number); },
    get extra() { return point('extra', 'extra'); },
  });
  const items = { [Symbol.iterator]() {
    point('acquire');
    let index = 0;
    const iterator = {
      get next() {
        return point('next-get', function() {
          assert.equal(this, iterator);
          const i = index++;
          point(`next:${i}`);
          return {
            get done() { return point(`done:${i}`, i >= rows.length); },
            get value() { return point(`value:${i}`, rows[i]); },
          };
        });
      },
    };
    if (close !== 'absent') Object.defineProperty(iterator, 'return', {
      get() {
        events.push('close-get');
        if (close === 'lookup') throw closeError;
        return function() {
          assert.equal(this, iterator);
          assert.equal(arguments.length, 0);
          events.push('close-call');
          if (close === 'call') throw closeError;
          return {};
        };
      },
    });
    return iterator;
  } };
  const tag = cursor => {
    assert.ok(cursor === undefined || cursor === initial || cursor === changed);
    return cursor?.id ?? 'uninitialized';
  };
  const result = await module.run(items, () => point('make', initial), (column, row) => {
    const name = `call:${row.id}:${column?.id ?? column}`;
    if (fault === `reject:${row.id}`) {
      events.push(name);
      return Promise.reject(userError);
    }
    return point(name, Promise.resolve());
  }, (cursor, row) => point(`change:${tag(cursor)}:${row.id}`, changed), (cursor, error) => {
    assert.ok(error === userError || error === closeError);
    return ['caught', tag(cursor), error === userError ? 'original' : 'close'];
  });
  return {events, result: Array.isArray(result) ? result : tag(result)};
}

async function checkGuardedIteratorSnapshots() {
  let count = 0;
  for (const [name, choice] of Object.entries(guardedChoices)) {
    const source = `import { types } from "dep";
export async function run(items, make, call, change, onError) {
  let cursor;
  try {
    cursor = make();
    for (const row of items) {
      if (row.skip) continue;
      ${choice}
    }
    return cursor;
  } catch (failure) { return onError(cursor, failure); }
}
`;
    const input = join(scratch, `guarded-${name}.js`);
    writeFileSync(input, source);
    const original = await loadGuardedLoop(source);
    for (const api of [12, 18, 24]) for (const level of [0, 1, 2]) {
      const label = `guarded-${name}-API${api}-O${level}`;
      const out = join(scratch, label);
      const profile = api === 12 ? ['--target-api-sub-version=beta3'] : [];
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--opt-try-catch-func',
        `--target-api-version=${api}`, ...profile, `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await loadGuardedLoop(readFileSync(join(out, record.source), 'utf8'));
      const row = (id, kind, more, skip = false) => ({id, kind, more, skip});
      for (const rows of [[], [row('a', 0, false)], [row('a', 1, false), row('b', 2, true)],
        [row('a', 1, true), row('b', 0, false)], [row('a', 2, false, true), row('b', 1, false)]])
        for (const number of [null, {id: 7}]) for (const fault of [undefined, 'make', 'acquire', 'next-get',
          'next:1', 'done:0', 'value:0', 'text', 'number', 'extra', 'call:a:text', 'reject:a', 'reject:b'])
          for (const close of ['normal', 'absent', 'lookup', 'call']) {
            const input = [rows, fault, close, number];
            assert.deepEqual(await observeGuardedLoop(recovered, ...input), await observeGuardedLoop(original, ...input),
              `${label}/${JSON.stringify(input)}`);
            ++count;
          }
    }
  }
  return count;
}

async function checkForwardValueRegions() {
  const draw = 'canvas.beginPath(); canvas.moveTo(x, i * (length / (flag ? low : high)) + origin);';
  const shared = `if (canvas.gate(i)) {
    if (canvas.skip(i)) continue;
    canvas.a(i);
  } else if (canvas.other(i)) canvas.b(i);
  canvas.common(i);`;
  const cases = {
    'shared-loop': [shared, ''],
    'shared-next-loop': ['', `for (let i = 0; i < high; ++i) { ${shared} }`],
    'ordinary-loop': ['', ''],
  };
  function run(make, flag, low, high, fault) {
    const trace = [];
    const marker = new Error('original');
    const step = name => { trace.push(name); if (fault === name) throw marker; };
    const coordinate = {};
    const canvas = {
      beginPath() { assert.equal(this, canvas); step('begin'); install(); },
      gate(i) { step(`gate ${i}`); return i % 2 === 0; },
      skip(i) { step(`skip ${i}`); return i === 2; },
      other(i) { step(`other ${i}`); return i === 1; },
      a(i) { step(`a ${i}`); },
      b(i) { step(`b ${i}`); },
      common(i) { step(`common ${i}`); },
    };
    const install = () => Object.defineProperty(canvas, 'moveTo', {configurable: true, get() {
      step('lookup');
      if (fault === 'noncallable') return 7;
      return function (x, y) {
        assert.equal(this, canvas);
        assert.equal(x, coordinate);
        step(`draw ${y}`);
      };
    }});
    const length = {[Symbol.toPrimitive]() {
      step('length');
      Object.defineProperty(canvas, 'moveTo', {value() { step('replacement'); }});
      return 14;
    }};
    const origin = {[Symbol.toPrimitive]() { step('origin'); return 3; }};
    try {
      return {result: make(canvas, length, origin)(flag, coordinate, low, high), trace};
    } catch (error) {
      if (error === marker || error instanceof TypeError)
        return {trace, error: error === marker ? 'original' : error.name};
      throw error;
    }
  }
  let comparisons = 0;
  for (const [name, [inside, following]] of Object.entries(cases)) {
    const source = `export function make(canvas, incoming, initial) {
      let length = incoming, origin = initial;
      return (flag, x, low, high) => {
        for (let i = 0; i <= (flag ? low : high); ++i) { ${draw} ${inside} }
        ${following}
      };
    }`;
    const file = join(scratch, `${name}.mjs`);
    writeFileSync(file, source);
    const load = text => import(`data:text/javascript,${encodeURIComponent(text)}`);
    const {make: original} = await load(source);
    for (const api of [12, 18, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-${api}-O${level}`, out = join(scratch, label);
      const profile = api === 12 ? ['--target-api-sub-version=beta3'] : [];
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        ...profile, `--opt-level=${level}`, `--output=${out}.abc`, file]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const {make} = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const flag of [false, true]) for (const [low, high] of [[1, 3], [3, 1], [-1, 0]]) {
        const {trace} = run(original, flag, low, high);
        for (const fault of [undefined, 'noncallable', ...new Set(trace)]) {
          assert.deepEqual(run(make, flag, low, high, fault), run(original, flag, low, high, fault),
            `${label}/${flag}/${low}/${high}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkForwardLandingArguments() {
  const empty = '(helper.observed, undefined)';
  const argument = `(saved = base[helper.key('x')]) === null || saved === ${empty}
    ? ${empty} : saved[helper.key('y')]`;
  const loop = `if (helper.enter()) {
    while (true) {
      helper.tick();
      if (helper.finish()) break finish;
      if (helper.shared()) break shared;
      if (!helper.repeat()) break;
    }
  }`;
  const load = source => import(`data:text/javascript,${encodeURIComponent(source.replace(
    /^import \{\s*registry\s*\} from ["']dep["'];\s*$/m,
    'let registry; export function setRegistry(value) { registry = value; }'))}`);
  function observe(module, entry, value, fault = 0) {
    const trace = [];
    const failure = new Error('injected error');
    const at = name => {
      trace.push(name);
      assert.ok(trace.length < 60, 'original loop exit was lost');
      if (fault === trace.length) throw failure;
    };
    const receiver = {get invoke() {
      at('member');
      return function (argument) {
        assert.equal(this, receiver);
        at(argument === undefined ? 'invoke missing' : 'invoke value');
        return argument !== undefined;
      };
    }};
    const base = {get x() {
      at('x');
      Object.defineProperty(receiver, 'invoke', {value() { assert.fail('the member was read again'); }});
      return value === 'object' ? {get y() { at('y'); return 7; }} : value;
    }};
    let visits = 0;
    const helper = {
      enter() { at('enter'); return entry !== 'bypass'; },
      tick() { ++visits; at('tick'); },
      finish() { at('finish'); return entry === 'finish' && visits === 2; },
      shared() { at('shared'); return entry === 'shared' && visits === 2; },
      repeat() { at('repeat'); return visits < 2; },
      first() { at('first'); },
      middle() { at('middle'); },
      end() { at('end'); return visits; },
      key(name) { at(`key ${name}`); return name; },
      get observed() { at('observed'); },
      yes() { at('yes'); },
      no() { at('no'); },
    };
    module.setRegistry?.(receiver);
    try {
      return {trace, result: module.run(helper, receiver, base)};
    } catch (error) {
      if (error !== failure) throw error;
      return {trace, thrown: true};
    }
  }

  let comparisons = 0;
  for (const receiver of ['registry', 'target']) {
    const invocation = `if (!${receiver}[helper.key('invoke')](${argument})) helper.yes(); else helper.no();`;
    const layouts = {
      inner: `finish: { shared: { ${loop} ${invocation} } helper.middle(); }`,
      middle: `finish: { shared: { ${loop} helper.first(); } ${invocation} }`,
      final: `finish: { shared: { ${loop} helper.first(); } helper.middle(); } ${invocation}`,
    };
    for (const [layout, body] of Object.entries(layouts)) {
      const imports = receiver === 'registry' ? 'import { registry } from "dep";\n' : '';
      const source = `${imports}export function run(helper, target, base) {
        let saved;
        ${body}
        return helper.end();
      }`;
      const input = join(scratch, `landing-${receiver}-${layout}.js`);
      writeFileSync(input, source);
      const original = await load(source);
      for (const level of [0, 1, 2]) {
        const label = `landing-${receiver}-${layout}-O${level}`, out = join(scratch, label);
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
          `--opt-level=${level}`, `--output=${out}.abc`, input]);
        execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
        const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
        const record = manifest.records.find(row => row.source_status !== 2);
        assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
        const emitted = await load(readFileSync(join(out, record.source), 'utf8'));
        for (const entry of ['bypass', 'normal', 'shared', 'finish']) for (const value of cases) {
          const {trace} = observe(original, entry, value);
          for (let fault = 0; fault <= trace.length; ++fault) {
            assert.deepEqual(observe(emitted, entry, value, fault), observe(original, entry, value, fault),
              `${label}/${entry}/${value}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function checkConstructionArmOperands() {
  const loadRun = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
  const operand = 'row.map(row.history()?.period)';
  const shapes = {
    nested: `{params: [${operand}]}`, object: `{params: ${operand}}`, array: `[${operand}]`, scalar: operand,
  };
  function observe(run, flag, prior, fault) {
    const trace = [];
    const raised = new Error('sentinel');
    const step = label => {
      trace.push(label);
      if (label === fault) throw raised;
    };
    const sink = {get write() {
      step('outer getter');
      if (fault === 'noncallable outer') return 0;
      return function (tag, value) {
        assert.equal(this, sink);
        step('outer call');
        return [tag, value];
      };
    }};
    let visits = 0;
    const row = {
      get key() { step('early key'); return 'k'; },
      get history() {
        step('history getter');
        return function () {
          assert.equal(this, row);
          step('history call');
          if (visits++ === 0)
            Object.defineProperty(sink, 'write', {value() { step('replacement call'); }});
          if (prior === 'null') return null;
          if (prior === 'undefined') return undefined;
          return {get period() { step('period'); return 17 + visits; }};
        };
      },
      get map() {
        step('map getter');
        return function (value) { assert.equal(this, row); step('map call'); return value ?? 2; };
      },
    };
    const original = Object.getOwnPropertyDescriptor(globalThis, 'Number');
    Object.defineProperty(globalThis, 'Number', {configurable: true, get() {
      step('converter getter');
      if (fault === 'noncallable converter') return 0;
      const captured = visits;
      return function (value) {
        assert.equal(this, undefined);
        step('converter call');
        trace.push(captured);
        return original.value(value);
      };
    }});
    try {
      const result = run(sink, row, flag, function (...args) {
        assert.equal(this, undefined);
        step('value call');
        trace.push(args);
        return 87;
      });
      return {trace, result};
    } catch (error) {
      if (error instanceof assert.AssertionError) throw error;
      return {trace, error: error === raised ? fault : error.name};
    } finally {
      Object.defineProperty(globalThis, 'Number', original);
    }
  }

  let comparisons = 0;
  for (const [name, argument] of Object.entries(shapes)) {
    const source = `export function run(sink, row, flag, fn) {
      return sink.write('record', flag ? String(${operand}) + '!' :
          '-' + fn(row.key, ${argument}, Number(${operand})) + String(${operand}));
    }`;
    const input = join(scratch, `arm-${name}.mjs`);
    writeFileSync(input, source);
    const original = await loadRun(source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `arm-${name}-${api}-O${level}`, out = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const emitted = await loadRun(readFileSync(join(out, record.source), 'utf8'));
      for (const flag of [false, true]) for (const prior of ['null', 'undefined', 'object']) {
        const {trace} = observe(original, flag, prior);
        const faults = [undefined, 'noncallable outer', 'noncallable converter',
          ...new Set(trace.filter(event => typeof event === 'string'))];
        for (const fault of faults) {
          assert.deepEqual(observe(emitted, flag, prior, fault), observe(original, flag, prior, fault),
            `${label}/${flag}/${prior}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkArrayArmOperands() {
  const first = 'row?.tide.format(from, to)';
  const later = 'row?.tide.format(to)';
  const shapes = {
    string: `${first} + ':' + ${later}`,
    add: `(${first} + from) + ${later}`,
    call: `view.join(${first} + ':', ${later})`,
  };
  const loadRun = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
  function observe(run, active, present, from, to, fault) {
    const trace = [];
    const raised = new Error('sentinel');
    const step = label => {
      trace.push(label);
      if (fault === label) throw raised;
    };
    const view = {get active() { step('active'); return active; }, get join() {
      step('join getter');
      return function (...values) { assert.equal(this, view); step('join'); return values.join('/'); };
    }};
    let reads = 0;
    const row = present ? {
      get tide() {
        const read = ++reads;
        step(`tide ${read}`);
        const tide = {format(...args) {
          assert.equal(this, tide);
          step(`format ${read}`);
          return {[Symbol.toPrimitive]() { step(`convert ${read}`); return args.length + read; }};
        }};
        return tide;
      },
      get single() { step('single'); return 'single'; },
      get tail() { step('tail'); return 'tail'; },
    } : null;
    const items = {[Symbol.iterator]() {
      step('iterator');
      let pending = true;
      return {next() {
        step('next');
        if (!pending) return {done: true};
        pending = false;
        return {done: false, value: 'prefix'};
      }, return() { step('close'); return {done: true}; }};
    }};
    try {
      return {trace, result: run(view, row, items, from, to)};
    } catch (error) {
      if (error !== raised) throw error;
      return {trace, error: fault};
    }
  }

  let comparisons = 0;
  for (const [name, expression] of Object.entries(shapes)) {
    const source = `export function run(view, row, items, from, to) {
      return [...items, (!view.active || from <= to ? row?.single : ${expression}), row?.tail];
    }`;
    const input = join(scratch, `array-arm-${name}.mjs`);
    writeFileSync(input, source);
    const original = await loadRun(source);
    for (const level of [0, 1, 2]) {
      const label = `array-arm-${name}-O${level}`, out = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const emitted = await loadRun(readFileSync(join(out, record.source), 'utf8'));
      for (const active of [false, true]) for (const present of [false, true]) for (const [from, to] of [[0,1], [1,0]]) {
        const {trace} = observe(original, active, present, from, to);
        for (const fault of [undefined, ...new Set(trace)]) {
          assert.deepEqual(observe(emitted, active, present, from, to, fault), observe(original, active, present, from, to, fault),
            `${label}/${active}/${present}/${from}/${to}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

let compared = 0;
try {
  console.log(`${await checkForwardValueRegions()} comparisons of scoped loop value regions`);
  console.log(`${await checkForwardLandingArguments()} comparisons of call arguments at forward landings`);
  console.log(`${await checkConstructionArmOperands()} comparisons of complete construction arm intervals`);
  console.log(`${await checkArrayArmOperands()} comparisons of ordered siblings in array elements`);
  for (const loading of ['', 'lazy ']) {
    const source = `import ${loading}{ log } from "dep";
export function run(tag, sender, list) {
  let state = 0;
  try {
    while (list.length) {
      state++;
      const item = list.pop();
      log.debug(tag, sender, 'prefix' + item?.objectId + '');
    }
  } catch (error) {
    return [state, sender, error];
  }
  return state;
}
`;
    const input = join(scratch, 'retained.js');
    writeFileSync(input, source);
    const oracle = await load(source);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${loading || 'eager'}API${api}-O${level}`;
      const out = join(scratch, `${loading.trim() || 'eager'}-${api}-${level}`);
      const profile = api === 12 ? ['--target-api-sub-version=beta3'] : [];
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, ...profile, `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      const bind = module => (log, ...args) => { module.setLog(log); return module.run(...args); };
      for (const item of cases) for (const failure of failureSites) {
        assert.deepEqual(observe(bind(recovered), item, failure), observe(bind(oracle), item, failure),
          `${label}, ${item}, ${failure}`);
        compared++;
      }
    }
  }
  const guarded = await checkGuardedIteratorSnapshots();
  console.log(`${guarded} comparisons of guarded module reads and iterator catch state`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} comparisons of retained call operands, receivers and catch state`);
