// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'invocation-catch-state-'));
const load = (source) => import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);

function observe(run, numeric, fault, replace) {
  const marker = {};
  const trace = [];
  const step = (name) => { trace.push(name); if (fault === name) throw marker; };
  const view = (value) => value === initial ? 'old object' : value;
  const initial = {valueOf() {
    step('convert');
    if (replace) Object.defineProperty(mapping, 'set', {value() { assert.fail('callee was reread'); }});
    return numeric;
  }};
  const mapping = {get set() {
    step('lookup');
    return function(...args) {
      assert.equal(this, mapping);
      trace.push(args.map(view));
      step('call');
    };
  }};
  const receiver = {get mapping() { step('receiver'); return mapping; }};
  const caught = (error, index) => {
    assert.equal(error, marker);
    trace.push(['caught', view(index)]);
    return 'handled';
  };
  trace.push(['returned', view(run(receiver, 'key', initial, caught))]);
  return trace;
}

async function checkPredicateArguments() {
  function trace(run, value, fault) {
    const events = [];
    const marker = Symbol();
    const step = name => {
      events.push(name);
      if (fault === name) throw marker;
    };
    const receiver = {get accept() {
      step('lookup');
      return function (arg) {
        assert.equal(this, receiver);
        step('call');
        events.push(arg);
        return arg === 'number' || arg === true;
      };
    }};
    const input = {left: {out: 3}, right: {out: 7}, get value() {
      step('argument');
      Object.defineProperty(receiver, 'accept', {value: null});
      return value;
    }};
    const result = run(receiver, input);
    return {events, result: result === marker ? 'caught' : result};
  }
  for (const [index, argument] of ['typeof input.value', 'typeof input.value === "number"'].entries()) {
    const source = `export function run(receiver, input) {
      try {
        const selected = receiver.accept(${argument}) ? input.left : input.right;
        return selected.out;
      }
      catch (error) { return error; }
    }`;
    const original = (await load(source)).run;
    for (const opt of [0, 2]) {
      const work = join(directory, `predicate-${index}-O${opt}`);
      mkdirSync(work);
      writeFileSync(join(work, 'source.js'), source);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
        '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
      execFileSync(engine, [join(work, 'source.abc'), join(work, 'out'), '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(work, 'out', 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
      const emitted = (await load(readFileSync(join(work, 'out', record.source)))).run;
      for (const value of [1, null]) for (const fault of ['', 'lookup', 'argument', 'call'])
        assert.deepEqual(trace(emitted, value, fault), trace(original, value, fault));
    }
  }
}

async function checkForwardedFieldSnapshots() {
  const source = `export function run(receiver, entry, left, right, prefix) {
    let before = 0, after = 0;
    if (entry.flag) ++before; else ++after;
    let saved = before;
    try {
      return receiver.send({ index: entry.index,
        left: entry.left || (saved = before, '[' + prefix + ']' + left),
        right: entry.right || (saved = before, '[' + prefix + ']' + right) });
    } catch (error) { return receiver.report(error, before, after, saved); }
  }`;
  function observeFields(run, flag, fallback, fault) {
    const trace = [];
    const sentinel = {};
    const effect = (name, value) => {
      trace.push(name);
      if (fault === name) throw sentinel;
      return value;
    };
    const entry = {flag, get index() { return effect('index', 3); },
      get left() { return effect('left', fallback ? '' : 'keep'); },
      get right() { return effect('right', fallback ? '' : 'keep'); }};
    const receiver = {
      get send() {
        effect('lookup');
        return function (value) {
          assert.equal(this, receiver);
          return effect('invoke', value);
        };
      },
      report(error, ...saved) {
        assert.equal(this, receiver);
        assert.equal(error, sentinel);
        return effect('report', saved);
      },
    };
    const prefix = {valueOf() { return effect('coercion', 'value'); }};
    return {trace, result: run(receiver, entry, 'left', 'right', prefix)};
  }
  const original = (await load(source)).run;
  for (const opt of [0, 2]) {
    const work = join(directory, `forwarded-fields-O${opt}`);
    mkdirSync(work);
    writeFileSync(join(work, 'source.js'), source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
      '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
    execFileSync(engine, [join(work, 'source.abc'), join(work, 'out'), '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(work, 'out', 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = (await load(readFileSync(join(work, 'out', record.source)))).run;
    for (const flag of [false, true]) for (const fallback of [false, true]) {
      for (const fault of ['', 'lookup', 'index', 'left', 'right', 'coercion', 'invoke'])
        assert.deepEqual(observeFields(emitted, flag, fallback, fault), observeFields(original, flag, fallback, fault));
    }
  }
}

async function checkIncompleteClassMembers() {
  const parameters = 'receiver, entry, left, right, prefix';
  const body = `let before = 0, after = 0, saved;
    if (entry.flag) ++before; else ++after;
    try {
      return receiver.send({ index: entry.index,
        left: ((entry.left || (saved = before, '[')) + prefix) + left,
        right: ((entry.right || (saved = after, ']')) + prefix) + right }, (saved = 9, entry.index));
    } catch (error) { return receiver.report(error, before, after, saved); }`;
  const variants = [
    ['direct', `run(${parameters}) { ${body} }`],
    ['nested', `run() { function inner(${parameters}) { ${body} } return inner; }`],
    ['complete', `run(${parameters}) { return receiver.send({ index: entry.index, left, right, prefix }); }`],
    ['standalone', ''],
  ];
  for (const [label, member] of variants) for (const opt of [0, 2]) {
    const work = join(directory, `call-reference-${label}-O${opt}`);
    mkdirSync(work);
    const source = label === 'standalone'
      ? `export function run(${parameters}) { ${body} }`
      : `export class Collector { earlier(value) { return value + 1; } ${member}
           later(value) { return value * 2; } }`;
    writeFileSync(join(work, 'source.js'), source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
      '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
    const output = join(work, 'out');
    execFileSync(engine, [join(work, 'source.abc'), output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record, label);
    if (opt === 2 && label !== 'complete') {
      assert.equal(record.source_status, 5, JSON.stringify(record));
      assert.equal(record.source_approximate, true);
      assert.equal(record.executable, false);
      assert.equal(record.source_omitted_members, undefined);
      const emitted = readFileSync(join(output, record.approximate_source), 'utf8');
      assert.match(emitted, /Reflect\.apply/);
      const exercise = (mod, flag, fault) => {
        const instance = mod.Collector && new mod.Collector();
        const run = label === 'standalone' ? mod.run :
          label === 'nested' ? instance.run() : instance.run.bind(instance);
        const events = [];
        let reads = 0;
        const step = (key, value) => {
          events.push(key);
          if (key === fault) throw key;
          return value;
        };
        const receiver = {
          get send() {
            return step('lookup', function(...args) {
              assert.equal(this, receiver);
              return step('send', args);
            });
          },
          report(...args) { return ['caught', ...args]; },
        };
        const entry = {
          flag,
          get index() {
            delete receiver.send;
            return step('index' + ++reads, 1);
          },
          get left() { return step('left', flag); },
          get right() { return step('right', !flag); },
        };
        return [run(receiver, entry, 'a', 'b', '-'), events];
      };
      const recovered = await load(emitted), original = await load(source);
      for (const flag of [true, false]) for (const fault of ['', 'lookup', 'index1', 'left', 'right', 'index2', 'send']) {
        assert.deepEqual(exercise(recovered, flag, fault), exercise(original, flag, fault), label);
      }
      continue;
    }
    if (label === 'standalone') {
      assert.equal(record.source_status, 3, JSON.stringify(record));
      assert.equal(record.source_failure?.call_reference?.kind, 1);
      assert.equal(record.source_omitted_members, undefined);
      continue;
    }
    const complete = label === 'complete';
    assert.equal(record.source_status, complete ? 0 : 4, JSON.stringify(record));
    assert.equal(record.source_complete, complete);
    if (complete) {
      assert.equal(record.source_omitted_members, undefined);
    } else {
      assert.equal(record.executable, false);
      assert.equal(record.source, undefined);
      assert.equal(record.source_omitted_members.length, 1);
      const [gap] = record.source_omitted_members;
      assert.deepEqual(gap.causes, [{domain: 'abcd::source::CallReferenceError', value: 1}]);
      assert.equal(gap.call_reference.kind, 1);
      assert.ok(Number.isInteger(gap.pc) && Number.isInteger(gap.working_pc));
      assert.equal(gap.method === gap.member, label === 'direct');
      assert.equal(Number.isInteger(gap.creation_pc), label === 'nested');
      assert.equal(Number.isInteger(gap.creation_method), label === 'nested');
      assert.equal(gap.later_failure, undefined);
    }
    const artifact = record.source ?? record.incomplete_source;
    const {Collector: Recovered} = await load(readFileSync(join(output, artifact)));
    const {Collector: Original} = await load(source);
    const recovered = new Recovered(), original = new Original();
    for (const value of [-1, 0, 5]) {
      assert.equal(recovered.earlier(value), original.earlier(value));
      assert.equal(recovered.later(value), original.later(value));
    }
    assert.equal(typeof recovered.run, complete ? 'function' : 'undefined');
  }
}

async function checkNestedInvocationSnapshots() {
  const select = 'entry.pick ? first : (saved = alternative, second)';
  const inner = `inside.send(${select})`;
  const cases = [
    ['control', inner],
    ['nested', `outside.send(${inner})`],
    ['earlier-argument', `outside.send(entry.earlier, ${inner})`],
    ['later-argument', `outside.send(${inner}, entry.later)`],
    ['distinct-tail', `outside.send(${inner}, (saved = first, entry.later))`],
    ['eager-left', `inside.send((${select}) + first)`],
    ['eager-right', `inside.send(first + (${select}))`],
    ['eager-inert-expression', `inside.send((${select}) + (first === second))`],
    ['eager-throwing-sibling', `inside.send((${select}) + entry.later)`],
  ];
  function observe(run, takeFirst, fault, eager) {
    const events = [];
    const thrown = {};
    const step = (name, value) => {
      events.push(name);
      if (fault === name) throw thrown;
      return value;
    };
    const receiver = name => ({get send() {
      step(`${name}-lookup`);
      return function(...args) {
        assert.equal(this, name === 'outside' ? outside : inside);
        return step(`${name}-call`, args);
      };
    }});
    const outside = receiver('outside'), inside = receiver('inside');
    const entry = {flag: true,
      get pick() {
        Object.defineProperty(outside, 'send', {value() { assert.fail('outer reference was read again'); }});
        return step('condition', takeFirst);
      },
      get earlier() { return step('earlier', 'first argument'); },
      get later() { return step('later', 'last argument'); },
    };
    const first = eager ? {[Symbol.toPrimitive]() { return step('coercion', 7); }} : 7;
    const result = run(outside, inside, entry, first, 9, (error, saved) => {
      assert.equal(error, thrown);
      events.push('catch');
      return {saved};
    });
    return {result, events};
  }
  for (const [name, expression] of cases) {
    const source = `export function run(outside, inside, entry, first, second, fail) {
      let initial = 0, alternative = 0;
      if (entry.flag) ++initial; else ++alternative;
      let saved = initial;
      try { return ${expression}; }
      catch (error) { return fail(error, saved); }
    }`;
    const original = (await load(source)).run;
    for (const opt of [0, 2]) {
      const work = join(directory, `nested-invocation-${name}-O${opt}`);
      mkdirSync(work);
      writeFileSync(join(work, 'source.js'), source);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
        '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
      const output = join(work, 'out');
      execFileSync(engine, [join(work, 'source.abc'), output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'distinct-tail' || name === 'eager-throwing-sibling') {
        assert.equal(record?.source_status, 3, JSON.stringify(record));
        assert.equal(record.source_failure?.call_reference?.kind, 1);
        continue;
      }
      assert.equal(record?.source_complete, true, JSON.stringify(record));
      const recovered = (await load(readFileSync(join(output, record.source)))).run;
      const eager = name.startsWith('eager-');
      const faults = ['', 'outside-lookup', 'earlier', 'inside-lookup', 'condition', 'inside-call', 'later', 'outside-call'];
      if (eager) faults.push('coercion');
      for (const first of [false, true]) {
        for (const fault of faults) {
          assert.deepEqual(observe(recovered, first, fault, eager), observe(original, first, fault, eager), `${name}/O${opt}/${fault}`);
        }
      }
    }
  }
}

async function checkLiteralArgumentSnapshots() {
  const first = 'first: (entry.first || (saved = leftState, left)) + prefix';
  const second = 'second: ((entry.second || (saved = rightState, right)) + prefix) + right';
  const fields = `{ index: entry.index, ${first}, ${second} }`;
  const cases = [
    ['one-field', `{ ${first} }`, 0],
    ['two-fields', fields, 0],
    ['reordered-fields', `{ ${second}, index: entry.index, ${first} }`, 0],
    ['separate-arguments', `{ ${first} }, { ${second} }`, 0],
    ['preceding-getter', `entry.tail, ${fields}`, 0],
    ['following-getter', `${fields}, entry.tail`, 0],
    ['updated-between-fields', `{ ${first}, middle: (saved = 99, entry.tail), ${second} }`, 5],
    ['updated-before-later-argument', `${fields}, (saved = 99, entry.tail)`, 3],
  ];
  function observe(run, flag, skipFirst, skipSecond, fault) {
    const events = [];
    const sentinel = {};
    const step = (name, value) => {
      events.push(name);
      if (fault === name) throw sentinel;
      return value;
    };
    const receiver = {get send() {
      step('lookup');
      return function(...args) {
        assert.equal(this, receiver);
        return step('invoke', args);
      };
    }};
    const get = (name, value) => {
      Object.defineProperty(receiver, 'send', {configurable: true, value() { assert.fail('reference reread'); }});
      return step(name, value);
    };
    const entry = {flag, get index() { return get('index', 3); },
      get first() { return get('first', skipFirst ? 'first' : ''); },
      get second() { return get('second', skipSecond ? 'second' : ''); },
      get tail() { return get('tail', 'tail'); }};
    let conversions = 0;
    const prefix = {[Symbol.toPrimitive]() { return step(`convert-${++conversions}`, 'prefix'); }};
    const result = run(receiver, entry, 'left', 'right', prefix, (error, saved) => {
      assert.equal(error, sentinel);
      return step('report', {saved});
    });
    return {events, result};
  }
  for (const [name, args, status] of cases) {
    const source = `export function run(receiver, entry, left, right, prefix, report) {
      let leftState = 0, rightState = 0;
      if (entry.flag) ++leftState; else ++rightState;
      let saved = leftState + rightState;
      try { return receiver.send(${args}); }
      catch (error) { return report(error, saved); }
    }`;
    const work = join(directory, `literal-argument-${name}`);
    mkdirSync(work);
    writeFileSync(join(work, 'source.js'), source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', '--opt-level=0',
      '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
    const output = join(work, 'out');
    execFileSync(engine, [join(work, 'source.abc'), output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_status, status, name);
    if (status === 3) {
      assert.equal(record.source_failure?.call_reference?.kind, 1, name);
      continue;
    }
    assert.equal(record.source_complete, status === 0);
    if (status === 5) assert.equal(record.source_approximate, true);
    const original = (await load(source)).run;
    const recovered = (await load(readFileSync(join(output, record.source ?? record.approximate_source)))).run;
    for (const flag of [false, true]) for (const skipFirst of [false, true]) for (const skipSecond of [false, true]) {
      for (const fault of ['', 'lookup', 'index', 'first', 'second', 'tail', 'convert-1', 'convert-2', 'invoke']) {
        assert.deepEqual(observe(recovered, flag, skipFirst, skipSecond, fault),
          observe(original, flag, skipFirst, skipSecond, fault), `${name}/${flag}/${skipFirst}/${skipSecond}/${fault}`);
      }
    }
  }
}

async function checkOptionalCallCompletion() {
  const cases = [
    ['prefix', 'send?.(key, ++count); return report(count);'],
    ['postfix', 'send?.(key, count++); return report(count);'],
    ['computed-argument', 'send?.(entry.key, ++count); return report(count);'],
    ['earlier-read', 'send?.(count, ++count); return report(count);'],
    ['assignment', 'send?.(key, count = entry.next); return report(count);'],
    ['catch', 'send?.(key, ++count); return report(count);', true],
  ];
  function observe(run, kind, numeric, fault) {
    const events = [];
    const marker = {};
    const step = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const initial = {[Symbol.toPrimitive]() { return step('convert', numeric); }};
    const view = value => value === initial ? 'initial value' : value;
    const receiver = {get send() {
      step('lookup');
      return kind === 'callable' ? function(...args) {
        assert.equal(this, receiver);
        return step('invoke', args.map(view));
      } : kind;
    }};
    const entry = {initial,
      get key() {
        Object.defineProperty(receiver, 'send', {value() { assert.fail('reference reread'); }});
        return step('key', 'computed');
      },
      get next() { return step('next', 9); }};
    const errorKind = error => error === marker ? 'marker' : error.constructor.name;
    const report = count => step('report', view(count));
    const fail = (error, count) => step('catch', [errorKind(error), view(count)]);
    try { return {events, value: run(receiver, 'key', entry, report, fail)}; }
    catch (error) { return {events, error: errorKind(error)}; }
  }
  for (const [name, statement, caught] of cases) {
    const body = caught ? `try { receiver.${statement} } catch (error) { return fail(error, count); }` : `receiver.${statement}`;
    const source = `export function run(receiver, key, entry, report, fail) { let count = entry.initial; ${body} }`;
    const original = (await load(source)).run;
    for (const opt of [0, 2]) {
      const work = join(directory, `optional-completion-${name}-O${opt}`);
      mkdirSync(work);
      writeFileSync(join(work, 'source.js'), source);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
      const output = join(work, 'out');
      execFileSync(engine, [join(work, 'source.abc'), output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name}/O${opt}/${JSON.stringify(record?.source_failure)}`);
      const emitted = readFileSync(join(output, record.source), 'utf8');
      assert.match(emitted, /\.send\?\.\(/);
      assert.doesNotMatch(emitted, /\bdidCall\d+\b/);
      const recovered = (await load(emitted)).run;
      for (const kind of [undefined, null, 0, 'callable']) for (const numeric of [2, 2n]) {
        for (const fault of ['', 'lookup', 'key', 'convert', 'next', 'invoke', 'report']) {
          assert.deepEqual(observe(recovered, kind, numeric, fault), observe(original, kind, numeric, fault),
            `${name}/O${opt}/${kind}/${numeric}/${fault}`);
        }
      }
    }
  }
}

try {
  await checkPredicateArguments();
  await checkForwardedFieldSnapshots();
  await checkIncompleteClassMembers();
  await checkNestedInvocationSnapshots();
  await checkLiteralArgumentSnapshots();
  await checkOptionalCallCompletion();
  for (const args of ['key, ++index', '++index, ++index']) {
    const siblingRead = args.startsWith('++');
    const source = `export function run(obj, key, index, caught) {
      try { obj.mapping.set(${args}); }
      catch (error) { return caught(error, index); }
      return index;
    }`;
    const original = (await load(source)).run;
    for (const opt of [0, 2]) {
      const work = join(directory, `${siblingRead ? 'sibling' : 'update'}-O${opt}`);
      mkdirSync(work);
      writeFileSync(join(work, 'source.js'), source);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18', `--opt-level=${opt}`,
        '--extension=js', '--record-name=source', '--output=source.abc', 'source.js'], {cwd: work});
      execFileSync(engine, [join(work, 'source.abc'), join(work, 'out'), '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(work, 'out', 'manifest.json')));
      const record = manifest.records.find(row => row.source_status !== 2);
      if (siblingRead && !record.source_complete) {
        // Publishing a stale binding for the first argument is invalid. A
        // future recovery can publish this case if its behavior also matches.
        assert.equal(record.source_status, 3);
        continue;
      }
      assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
      assert.equal(record.host_operations, undefined);
      const emitted = (await load(readFileSync(join(work, 'out', record.source)))).run;
      for (const numeric of [2, 2n, -0, NaN]) for (const fault of ['', 'receiver', 'lookup', 'convert', 'call'])
        for (const replace of [false, true])
          assert.deepEqual(observe(emitted, numeric, fault, replace), observe(original, numeric, fault, replace));
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
