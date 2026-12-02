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
    for (const api of [12, 18, 24]) for (const level of [0, 2]) {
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
    for (const api of [12, 18, 24]) for (const level of [0, 2]) {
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

let compared = 0;
try {
  console.log(`${await checkForwardValueRegions()} comparisons of scoped loop value regions`);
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
    for (const api of [12, 18]) for (const level of [0, 2]) {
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
