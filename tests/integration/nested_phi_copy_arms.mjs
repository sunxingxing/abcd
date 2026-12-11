// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, directory = tmpdir()] = process.argv.slice(2);
const root = mkdtempSync(join(directory, 'abcd-nested-copy-arms-'));
const cases = [
  {name: 'direct'},
  {name: 'retained-input', hasPhi: true},
  {name: 'async', hasPhi: true, async: true},
  {name: 'catch-member', hasPhi: true, async: true, catchMember: true},
  {name: 'four-paths', hasPhi: true, async: true, deep: true},
  {name: 'copy-free', hasPhi: true, async: true, catchMember: true, copyFree: true},
  {name: 'normal-observation', hasPhi: true, async: true, catchMember: true, normalRead: true},
];
const inputs = [null, undefined, 0, '', false, NaN, 'present', {id: 7}];

function fixture(test) {
  const value = test.hasPhi ? 'choose ? left : right' : 'left';
  const fallback = test.deep ? 'value === false ? (saved = "false", value) : value' : 'value';
  const argument = test.copyFree ? 'value ?? otherwise' :
    `value === null ? otherwise : (saved = value, value === undefined ? otherwise : ${fallback})`;
  const handler = test.catchMember ? 'audit.emit(saved ?? otherwise, error)' : 'audit(saved, error)';
  return `export ${test.async ? 'async ' : ''}function run(receiver, left, right, choose, otherwise, audit) {
  let saved = "early";
  const value = ${value};
  try {
    return receiver.action(left, right, ${argument}${test.normalRead ? ', saved' : ''});
  } catch (error) {
    return ${handler};
  }
}`;
}

async function observe(run, value, choose, fault) {
  const events = [];
  const failure = {origin: fault};
  const receiver = {
    get action() {
      events.push(['get', this === receiver]);
      if (fault === 'get') throw failure;
      return function (...args) {
        events.push(['call', this === receiver, ...args]);
        if (fault === 'call') throw failure;
        return args;
      };
    },
  };
  const audit = function (saved, error) {
    events.push(['audit', saved, error === failure]);
    return [saved, error.origin];
  };
  audit.emit = function (saved, error) {
    events.push(['audit.emit', this === audit, saved, error === failure]);
    if (fault === 'audit') throw failure;
    return [saved, error.origin];
  };
  try {
    const result = await run(receiver, value, 'other', choose, 'fallback', audit);
    return {events, result};
  } catch (error) {
    return {events, failure: error.origin, sameError: error === failure};
  }
}

function stagedFixture({earlier, cleanup, nestedCatch, consumer}) {
  const call = key => `api.wrap(enums.Group.subgroup.${key}, candidate?.read(enums.Group.subgroup.${key}))`;
  const write = (slot, key) => {
    if (consumer === 'return') return `return ${call(key)};`;
    if (consumer === 'method') return `sink.write("${slot}", ${call(key)});`;
    return `sink.${slot} = ${call(key)};`;
  };
  const body = `try {
    const candidate = get();
    saved = candidate?.state?.position;
    ${earlier ? write('first', 'A') : ''}
    ${write('second', 'B')}
  } catch (error) { report(error, saved); }`;
  const handler = nestedCatch ? 'catch (error) { report(error, saved); }' : '';
  const wrapped = cleanup ?
    `try { ${body} } ${handler} finally { sink.cleanup = saved ? saved.position : null; }` : body;
  return `import {api, enums} from "./state.js";
export function action(get, sink, report) {
  let saved = null;
  ${wrapped}
  return saved;
}`;
}

function observeStages(action, reset, present, faults) {
  const events = [];
  const failures = new Map(faults.map(key => [key, {key}]));
  function observe(key, ...details) {
    events.push([key, ...details]);
    if (failures.has(key)) throw failures.get(key);
  }
  const saved = {
    label: 'position',
    get position() { observe('cleanup-value'); return 23; },
  };
  const state = {get position() { observe('position'); return saved; }};
  const candidate = {
    get state() { observe('state', this === candidate); return state; },
    get read() {
      observe('read-get', this === candidate);
      return function (key) { observe('read', this === candidate, key); return key + 21; };
    },
  };
  const api = {
    get wrap() {
      observe('wrap-get', this === api);
      return function (one, two) { observe('wrap', this === api, one, two); return [one, two]; };
    },
  };
  const values = {
    get A() { observe('enum-a'); return 5; },
    get B() { observe('enum-b'); return 7; },
  };
  const group = {get subgroup() { observe('subgroup'); return values; }};
  const enums = {get Group() { observe('group'); return group; }};
  const sink = {
    set first(value) { observe('first', this === sink, value); },
    set second(value) { observe('second', this === sink, value); },
    set cleanup(value) { observe('cleanup', this === sink, value); },
    get write() {
      observe('write-get', this === sink);
      return function (slot, value) { observe(slot, this === sink, value); };
    },
  };
  function get() { observe('get'); return present === 'object' ? candidate : present; }
  function report(error, snapshot) {
    observe('report', error.key, failures.get(error.key) === error,
      snapshot === saved ? saved.label : snapshot);
  }
  reset(api, enums);
  try {
    const value = action(get, sink, report);
    return {events, result: value === saved ? saved.label : value};
  } catch (error) {
    return {events, thrown: [error.key, failures.get(error.key) === error]};
  }
}

async function stagedReferences() {
  const options = [
    {name: 'setter', consumer: 'setter'},
    {name: 'siblings', earlier: true, consumer: 'setter'},
    {name: 'cleanup', earlier: true, cleanup: true, nestedCatch: true, consumer: 'setter'},
    {name: 'return', consumer: 'return'},
    {name: 'nested-invocation', earlier: true, cleanup: true, consumer: 'method'},
  ];
  const faults = [[], ['get'], ['state'], ['position'], ['wrap-get'], ['group'], ['subgroup'],
    ['enum-a'], ['enum-b'], ['read-get'], ['read'], ['wrap'], ['first'], ['second'],
    ['cleanup-value'], ['cleanup'], ['read', 'report'], ['second', 'report'], ['second', 'cleanup']];
  const state = 'export let api, enums; export function reset(a, e) {api = a; enums = e;}';
  const dependency = join(root, 'state.js');
  writeFileSync(join(root, 'package.json'), '{"type":"module"}');
  writeFileSync(dependency, state);
  const load = filename => import(pathToFileURL(filename));
  const reset = (await load(dependency)).reset;
  let comparisons = 0;
  for (const optionsForCase of options) {
    const {name} = optionsForCase;
    const source = join(root, 'staged-' + name + '.js');
    writeFileSync(source, stagedFixture(optionsForCase));
    const {action: original} = await load(source);
    for (const level of [0, 2]) {
      const label = `staged-${name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        '--target-api-sub-version=beta3', `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      assert.equal(record.source_complete, true, label);
      const emitted = join(output, record.source);
      writeFileSync(join(output, 'sources', 'package.json'), '{"type":"module"}');
      const emittedDependency = join(output, 'sources', 'state.js');
      writeFileSync(emittedDependency, state);
      const {action: recovered} = await load(emitted);
      const emittedReset = (await load(emittedDependency)).reset;
      for (const present of [null, undefined, 'object']) {
        for (const failure of faults) {
          assert.deepEqual(observeStages(recovered, emittedReset, present, failure),
            observeStages(original, reset, present, failure), `${label} ${present} ${failure}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

function observeArmSnapshot(run, kind, fault, replace, choose, first, second) {
  const events = [];
  const thrown = {fault};
  function visit(name) {
    events.push(name);
    if (name === fault) throw thrown;
  }
  const ability = kind === 'object' ? {
    get label() { visit('label'); return 42; },
  } : kind === 'null' ? null : undefined;
  const receiver = {
    get lookup() {
      visit('callee');
      return function (arg) {
        events.push(['receiver', this === receiver, arg]);
        visit('call');
        return arg;
      };
    },
  };
  const options = {
    choose,
    get ability() {
      visit('ability');
      if (replace) Object.defineProperty(receiver, 'lookup', {
        value() { visit('replacement'); return 'replacement'; },
      });
      return ability;
    },
    get later() { visit('later'); return false; },
  };
  const values = run(receiver, options, first, second, 'old first', 'old second');
  return {events, values: values.map(value => value === thrown ? ['original exception', fault] : value)};
}

async function retainedArmSnapshots() {
  const notInline = 1; // CallReferenceError::kNotInline in the manifest.
  const save = 'currentFirst = savedFirst, currentSecond = savedSecond';
  const read = '(info = options.ability)';
  const computed = `${read}?.[(${save}, "label")]`;
  const convergent = `${read} === null || info === undefined
      ? (${save}, undefined) : (${save}, info.label)`;
  const forms = [
    {name: 'computed', argument: computed, level: 0, complete: true},
    {name: 'convergent', argument: convergent, level: 0, complete: true},
    {name: 'optimized', argument: computed, level: 2, complete: false},
    // This later getter is outside the selected arm. Its observation cannot
    // borrow the staged Reference's proof for an effect inside the arm.
    {name: 'later-getter', argument: `(held = ${computed}, ${save}, options.later, held)`,
      level: 0, complete: false},
  ];
  let comparisons = 0;
  for (const {name, argument, level, complete} of forms) {
    const code = `export function recover(receiver, options, first, second, oldFirst, oldSecond) {
      let currentFirst = oldFirst;
      let currentSecond = oldSecond;
      let savedFirst, savedSecond;
      if (options.choose) {
        savedFirst = first;
        savedSecond = second;
      } else {
        savedFirst = oldSecond;
        savedSecond = oldFirst;
      }
      let result, info, held;
      try {
        result = receiver.lookup(${argument});
      } catch (error) {
        result = error;
      }
      return [currentFirst, currentSecond, result];
    }`;
    const source = join(root, 'arm-snapshot-' + name + '.js');
    writeFileSync(source, code);
    const {recover: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [12, 24]) {
      const label = `arm-snapshot-${name}-${api}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      const profile = api === 12 ? ['--target-api-sub-version=beta3'] : [];
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        ...profile, `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      if (!complete) {
        assert.equal(record.source_status, 3, label);
        assert.equal(record.source_failure?.call_reference?.kind, notInline, label);
        continue;
      }
      assert.equal(record.source_status, 0, `${label}: ${JSON.stringify(record.source_failure)}`);
      const {recover: emitted} = await import(pathToFileURL(join(output, record.source)));
      for (const kind of ['object', 'null', 'undefined']) {
        for (const fault of ['none', 'callee', 'ability', 'label', 'call', 'later']) {
          for (const replace of [false, true]) {
            for (const choose of [false, true]) {
              for (const first of [0, 1, null, undefined, false]) {
                for (const second of [0, -1, null, undefined, true]) {
                  assert.deepEqual(observeArmSnapshot(emitted, kind, fault, replace, choose, first, second),
                    observeArmSnapshot(original, kind, fault, replace, choose, first, second), label);
                  comparisons++;
                }
              }
            }
          }
        }
      }
    }
  }
  return comparisons;
}

async function observeComposedReferences(query, path, fault) {
  const events = [];
  const later = {fault};
  const original = {
    get code() { effect('code'); return 7; },
    get message() { effect('message'); return 'failed'; },
  };
  function effect(name, ...values) {
    events.push([name, ...values]);
    if (fault === name) throw later;
  }
  let index = 0;
  const cursor = {
    get count() { effect('count'); return 2; },
    closed: false,
    first() { effect('first'); },
    next() { effect('next'); return ++index < 2; },
  };
  const row = id => ({get id() { effect('row-id', id); return id; }});
  const initial = row(0);
  const c = {
    bad: 'bad',
    make: () => initial,
    filters(key) { effect('filters', key); return key; },
    async lookup() {
      effect('lookup');
      if (path === 'exception') throw original;
      if (path === 'null') throw null;
      return path === 'bad' ? this.bad : cursor;
    },
    read(value) { effect('read', value === cursor); return row(index + 1); },
    get tag() { effect('tag'); return 'tag'; },
    done(value) { effect('done', value === cursor ? 'cursor' : value); },
  };
  let info = 0;
  const logger = {
    get info() {
      const call = ++info;
      effect('info-get-' + call);
      return function (...args) { effect('info-' + call, this === logger, ...args); };
    },
    get error() {
      effect('error-get');
      return function (...args) { effect('error', this === logger, ...args); };
    },
  };
  try {
    const value = await query(c, logger, path === 'early' ? 0 : 1);
    return {events, result: value === initial ? 'initial' : value.id};
  } catch (error) {
    return {events, failure: error === later ? fault : error?.message, sameError: error === later};
  }
}

async function composedReferences() {
  let comparisons = 0;
  for (const assignedBeforeComparison of [false, true]) {
    const fetch = assignedBeforeComparison
      ? 'cursor = await c.lookup(filters); const result = cursor;'
      : 'const result = await c.lookup(filters);';
    const condition = assignedBeforeComparison ? 'result.count > 0' : '(cursor = result, result.count > 0)';
    const code = `export async function query(c, logger, key) {
      let row = c.make();
      let cursor = null;
      if (key <= 0) { logger.info('invalid key'); return row; }
      try {
        try {
          const filters = c.filters(key);
          ${fetch}
          logger.info('status=' + (result === c.bad) + '');
          if (result !== c.bad) {
            if (result && ${condition} && !result.closed) {
              result.first();
              do { row = c.read(result); } while (result.next());
            }
            logger.info(c.tag, 'row=' + row?.id + '');
          }
        } catch (error) {
          logger.error(c.tag, 'code=' + error?.code + ' message=' + error?.message + '');
        }
      } finally { c.done(cursor); }
      return row;
    }`;
    const {query: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const label = `composed-reference-${assignedBeforeComparison}-O${level}`;
      const source = join(root, label + '.mjs');
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=13',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const {query: recovered} = await import(pathToFileURL(join(output, record.source)));
      for (const path of ['normal', 'exception', 'null', 'early', 'bad']) {
        for (const fault of ['none', 'lookup', 'info-get-2', 'info-2', 'count', 'read', 'next',
          'row-id', 'tag', 'error-get', 'code', 'message', 'error', 'done']) {
          assert.deepEqual(await observeComposedReferences(recovered, path, fault),
            await observeComposedReferences(original, path, fault), `${label} ${path} ${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

async function observeCatchBindings(run, path, fault) {
  const events = [];
  const faultValue = {name: 'fault'};
  const step = (name, ...values) => {
    events.push([name, ...values]);
    if (name === fault) throw faultValue;
  };
  const makeFailure = name => ({
    get code() { step(name + '-code'); return 7; },
    get message() { step(name + '-message'); return 'failure'; },
  });
  const writeFailure = makeFailure('write');
  const closeFailure = makeFailure('close');
  const io = {
    open(name) {
      step('open', name, this === io);
      return path === name ? -1 : name === 'first' ? 17 : 29;
    },
    bad(name) { step('bad', name, this === io); return name; },
    async write(first, second) {
      step('write', first, second, this === io);
      if (path === 'write-error') throw writeFailure;
      if (path === 'null-error') throw null;
    },
    close(name, value) {
      step('close', name, value, this === io);
      if (path === 'close-error' || path === 'write-error' || path === 'null-error') throw closeFailure;
    },
    get value() { step('value'); return 'written'; },
    get code() { step('code-result'); return 'failed'; },
  };
  const log = {
    get error() {
      step('logger-get');
      return function (tag, text) {
        step('log', tag, text, this === log);
      };
    },
  };
  try {
    return {events, result: await run(io, log, 'tag')};
  } catch (error) {
    return {events, thrown: error === faultValue ? 'fault' :
      error === writeFailure ? 'write-error' : error === closeFailure ? 'close-error' : error?.name};
  }
}

async function alternateCatchBindings() {
  let comparisons = 0;
  for (const wrapped of [false, true]) {
    const core = `
      try {
        first = io.open("first");
        if (first < 0) return io.bad("first");
        second = io.open("second");
        if (second < 0) return io.bad("second");
        await io.write(first, second);
        return io.value;
      } catch (error) {
        log.error(tag, "write: " + error?.code + ", message " + error?.message + "");
        return io.code;
      } finally {
        if (first > 0) {
          try { io.close("first", first); }
          catch (error) { log.error(tag, "close first: " + error?.code + ", message " + error?.message + ""); }
        }
        if (second > 0) {
          try { io.close("second", second); }
          catch (error) { log.error(tag, "close second: " + error?.code + ", message " + error?.message + ""); }
        }
      }`;
    const body = wrapped ? `try { ${core} } catch (error) {
      log.error(tag, "outer: " + error?.code + ", message " + error?.message + "");
      throw error;
    }` : core;
    const code = `export async function run(io, log, tag) { let first = -1, second = -1; ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const label = `alternate-catch-${wrapped}-O${level}`;
      const source = join(root, label + '.mjs');
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=13',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await import(pathToFileURL(join(output, record.source)));
      for (const path of ['normal', 'first', 'second', 'close-error', 'write-error', 'null-error']) {
        for (const fault of ['none', 'open', 'write', 'value', 'bad', 'close', 'code-result',
          'write-code', 'write-message']) {
          assert.deepEqual(await observeCatchBindings(recovered, path, fault),
            await observeCatchBindings(original, path, fault), `${label} ${path} ${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

let comparisons = 0;
try {
  for (const test of cases) {
    const code = fixture(test);
    const source = join(root, test.name + '.js');
    writeFileSync(source, code);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    for (const level of [0, 2]) {
      const label = `${test.name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      // Two ordinary downstream argument uses do not become exception-only.
      // If a later implementation proves both, still check their behavior.
      if (test.normalRead && !record.source_complete) {
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      assert.equal(record.source_complete, true, label);
      const emitted = join(output, record.source);
      execFileSync(process.execPath, ['--check', emitted]);
      const recovered = (await import(pathToFileURL(emitted))).run;
      for (const value of inputs) {
        for (const choose of [false, true]) {
          for (const fault of ['normal', 'get', 'call', 'audit']) {
            assert.deepEqual(await observe(recovered, value, choose, fault),
              await observe(original, value, choose, fault), label);
            comparisons++;
          }
        }
      }
    }
  }
  comparisons += await stagedReferences();
  comparisons += await retainedArmSnapshots();
  comparisons += await composedReferences();
  comparisons += await alternateCatchBindings();
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
