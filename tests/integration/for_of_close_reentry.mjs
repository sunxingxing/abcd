// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
import {checkReentry, sdkFixtureReplay} from './for_of_close_reentry_oracle.mjs';

const [structure, compiler, disassembler, completionProbe] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-close-reentry-'));
const cases = [
  {name: 'inner-return', ark: true, body: 'try { if (choose(x)) return saved; } catch (error) { report(x, error); }'},
  // The close itself is the only throwing operation inside the try.
  {name: 'close-only', ark: true, body: 'const selected = choose(x); try { if (selected) return saved; } catch (error) { report(x, error); }'},
  {name: 'close-only-copy', ark: true, body: 'const selected = choose(x); const keep = saved; try { if (selected) return keep; } catch (error) { report(x, error); continue; }'},
  {name: 'inner-break', ark: true, body: 'try { if (choose(x)) break; } catch (error) { report(x, error); }'},
  {name: 'inner-continue', ark: true, body: 'try { if (choose(x)) return saved; } catch (error) { report(x, error); continue; }'},
  {name: 'nested-handlers', ark: true, body: 'try { try { if (choose(x)) return saved; } catch (e) { report(x, e); } } catch (e) { report(x, e); }'},
  {name: 'plain-return', body: 'if (choose(x)) return saved;'},
  {name: 'outer-handler', outer: true, body: 'if (choose(x)) return saved;'},
];

function methodOf(output, record) {
  const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
  const [method] = metadata.methods.filter(entry => entry.runtime_name === 'run');
  assert.ok(method);
  return method.entity;
}

async function checkForwardedClose() {
  for (const outer of [false, true]) {
    const name = outer ? 'caught' : 'plain';
    const source = `export function run(xs, ops) {
      ${outer ? 'try {' : ''}
      try {
        for (const x of xs) if (ops.test(x)) return x;
      } finally {
        if (ops.ready) for (const y of ops.items) ops.visit(y);
      }
      ${outer ? '} catch (error) { ops.error(error); }' : ''}
    }`;
    const input = join(directory, name + '-forward.js');
    writeFileSync(input, source);

    for (const level of [0, 1, 2]) {
      const output = input + level;
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, JSON.stringify(row?.source_failure));
      // A throw during the inlined cleanup can execute the finally again.
      // Compare with the compiled exception table, including iterator closes.
      execFileSync(disassembler, ['--verbose', abc, abc + '.pa']);
      const original = sdkFixtureReplay(readFileSync(abc + '.pa', 'utf8'));
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const stop of [false, true]) for (const fault of ['', 'test', 'items', 'visit']) {
        const observe = async run => {
          const events = [];
          const issue = {};
          const step = site => {
            events.push(site);
            if (site === fault) throw issue;
          };
          const xs = { [Symbol.iterator]() {
            let done = false;
            return {
              next() { if (done) return {done}; done = true; return {value: 7}; },
              return() { step('close'); return {}; },
            };
          } };
          const ops = {
            test() { step('test'); return stop; },
            ready: true,
            get items() { step('items'); return [9]; },
            visit() { step('visit'); },
            error(value) { assert.equal(value, issue); step('caught'); },
          };
          try {
            return [await run(xs, ops), events];
          } catch (error) {
            assert.equal(error, issue);
            return ['throw', events];
          }
        };
        assert.deepEqual(await observe(recovered), await observe(original), `${name} O${level} ${stop} ${fault}`);
      }
    }
  }
}

async function checkProtectedCloseEntry() {
  function observe(run, values, selected, faults) {
    const trace = [];
    const failure = {};
    const visit = (site, value) => {
      trace.push([site, value]);
      if (faults.includes(site)) throw failure;
      return value;
    };
    const items = {[Symbol.iterator]() {
      assert.equal(this, items);
      visit('acquire');
      let index = 0;
      const iterator = {
        next() {
          assert.equal(this, iterator);
          const done = index === values.length;
          const value = visit('advance', values[index++]);
          return {done, value};
        },
        get return() {
          visit('lookup close');
          if (faults.includes('absent')) return undefined;
          return function () {
            assert.equal(this, iterator);
            return visit('close', faults.includes('primitive') ? 0 : {});
          };
        },
      };
      return iterator;
    }};
    const ops = {
      initial() { return visit('initial', 41); },
      pick(value) { return visit('pick', value) === selected; },
      visit(value) { visit('visit', value); },
      finish(value) { visit('finish', value); },
      catch(error, value) {
        assert.equal(error, failure);
        return visit('catch', value);
      },
      done(value) { return visit('done', value) + 1; },
    };
    try {
      return {trace, value: run(items, ops)};
    } catch (error) {
      if (error === failure) return {trace, failure: 'fixture'};
      if (error instanceof TypeError && faults.includes('primitive')) return {trace, failure: 'type'};
      throw error;
    }
  }
  let comparisons = 0;
  for (const [name, copy, exit, overrides] of [
    ['direct', '', 'ops.catch(error, saved);', false],
    ['copied', 'const moved = saved; saved = moved;', 'ops.catch(error, saved);', false],
    ['copy-chain', 'const a = saved, b = a, c = b; saved = c;', 'ops.catch(error, saved);', false],
    ['overriding-handler', '', 'return ops.catch(error, saved);', true],
  ]) {
    const input = join(directory, `protected-${name}.js`);
    const source = `export function run(items, ops) {
      let saved = ops.initial();
      try {
        for (const item of items) { if (ops.pick(item)) return saved; ops.visit(item); }
      } finally {
        try { ${copy} ops.finish(saved); } catch (error) { ${exit} }
      }
      return ops.done(saved);
    }`;
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `protected-${name}-O${opt}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record, label);
      if (overrides) {
        // An overriding handler still needs an independent cleanup proof.
        assert.equal(record.source_status, 3, label);
        assert.deepEqual(record.source_failure.causes.at(-1), {
          domain: 'abcd::source::CloseOwnershipGap', value: 4,
        }, label);
        continue;
      }
      assert.ok(record.source_complete, `${label} ${JSON.stringify(record.source_failure)}`);
      const {run: restored} = await import(pathToFileURL(join(output, record.source)));
      const assembly = abc + '.pa';
      execFileSync(disassembler, ['--verbose', abc, assembly]);
      const original = sdkFixtureReplay(readFileSync(assembly, 'utf8'));
      for (const values of [[], [1, 2, 3]]) for (const selected of [-1, 1, 2])
        for (const faults of [[], ['acquire'], ['advance'], ['pick'], ['visit'],
          ['lookup close'], ['close'], ['primitive'], ['absent'], ['finish'], ['finish', 'catch'], ['done']]) {
          assert.deepEqual(observe(restored, values, selected, faults),
            observe(original, values, selected, faults), `${label}/${values}/${selected}/${faults}`);
          ++comparisons;
        }
    }
  }
  console.log(`${comparisons} comparisons for close transfers into protected cleanup`);
}

function checkArkSource(file, output, run, name) {
  for (const level of [0, 1, 2]) {
    const abc = `${output}-roundtrip-O${level}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
      '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, file]);
    if (disassembler && run) {
      const assembly = abc + '.pa';
      execFileSync(disassembler, ['--verbose', abc, assembly]);
      checkReentry(readFileSync(assembly, 'utf8'), run, name, level);
    }
  }
}

function observeTryCorridor(run, values, selected, fault) {
  const events = [];
  const consumeError = {}, closeError = {}, recoveryError = {}, entryError = {};
  const nameOf = error => error === consumeError ? 'consume error' :
    error === closeError ? 'close error' : error === recoveryError ? 'recovery error' :
    error === entryError ? 'entry error' : error?.name;
  const iterable = {[Symbol.iterator]() {
    assert.equal(this, iterable);
    events.push('acquire');
    if (fault === 'acquire') throw entryError;
    let index = 0;
    const iterator = {
      next() {
        assert.equal(this, iterator);
        events.push('advance');
        if (fault === 'advance') throw entryError;
        return index < values.length ? {value: values[index++], done: false} : {done: true};
      },
      get return() {
        events.push('read return');
        if (fault === 'close getter') throw closeError;
        if (fault === 'missing return') return undefined;
        return function () {
          assert.equal(this, iterator);
          events.push('close');
          if (fault === 'close call' || fault === 'recovery') throw closeError;
          return fault === 'primitive return' ? 0 : {};
        };
      },
    };
    return iterator;
  }};
  const select = value => {
    events.push(['select', value]);
    if (fault === 'select') throw entryError;
    return value === selected;
  };
  const consume = value => {
    events.push(['consume', value]);
    if (fault === 'consume') throw consumeError;
    return value;
  };
  const recover = error => {
    events.push(['recover', nameOf(error)]);
    if (fault === 'recovery' && error) throw recoveryError;
    return error ? -1 : -2;
  };
  try { return {events, value: run(iterable, select, consume, recover)}; }
  catch (error) {
    if (error instanceof assert.AssertionError) throw error;
    return {events, thrown: nameOf(error)};
  }
}

function checkStagedLoopExit() {
  function observe(run, fault) {
    const events = [];
    const row = active => ({
      active,
      [Symbol.iterator]() {
        let i = 0;
        return {
          next() { events.push('next'); return {value: ++i, done: i > 2}; },
          return() {
            events.push('close');
            if (fault === 'close') throw new Error('close');
            return fault === 'primitive' ? 0 : {};
          },
        };
      },
    });
    try {
      const result = run([row(true), row(false), row(true)], value => {
        events.push(value);
        if (fault === 'test') throw new Error('test');
        return fault !== 'exhaust';
      }, error => events.push(error.name));
      return {events, result};
    } catch (error) {
      if (error instanceof assert.AssertionError) throw error;
      return {events, thrown: error.name};
    }
  }
  for (const [name, guard, tail] of [
    ['plain', '', ''], ['guarded', 'if (row.active)', ''], ['local', '', 'report(row);'],
  ]) {
    const input = join(directory, 'staged-' + name + '.js');
    writeFileSync(input, `export function run(rows, test, report) {
      let count = 0;
      for (const row of rows) {
        ${guard} for (const item of row) {
          try { if (test(item)) { count++; break; } }
          catch (error) { report(error); }
        }
        ${tail}
      }
      return count;
    }`);
    for (const opt of [0, 1, 2]) {
      const output = input + '-O' + opt;
      const flags = ['--module', '--merge-abc', '--target-api-version=18', '--opt-level=' + opt];
      const abc = output + '.abc', roundtrip = output + '-restored.abc';
      execFileSync(compiler, [...flags, '--extension=js', '--output=' + abc, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const row = records.find(entry => entry.source_status !== 2);
      assert.ok(row.source_complete, output + JSON.stringify(row.source_failure));
      execFileSync(compiler, [...flags, '--extension=ts', '--output=' + roundtrip, join(output, row.source)]);
      if (!disassembler) continue;
      const [before, after] = [abc, roundtrip].map(binary => {
        execFileSync(disassembler, ['--verbose', binary, binary + '.pa']);
        return sdkFixtureReplay(readFileSync(binary + '.pa', 'utf8'));
      });
      for (const fault of ['normal', 'exhaust', 'test', 'close', 'primitive'])
        assert.deepEqual(observe(after, fault), observe(before, fault), output + '/' + fault);
    }
  }
}

function checkTerminalTryCorridors() {
  let comparisons = 0;
  for (const terminal of [true, false]) {
    const variant = terminal ? 'terminal-try' : 'continuing-try';
    const input = join(directory, variant + '.js');
    writeFileSync(input, `export function run(input, select, consume, recover) {
      for (const item of input) {
        if (!select(item)) continue;
        try { return consume(item); }
        catch (error) { ${terminal ? 'return ' : ''}recover(error); }
      }
      return recover();
    }`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${variant}-API${api}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      const flags = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`];
      execFileSync(compiler, [...flags, '--extension=js', `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      assert.equal(record.source_language, 'arkts', label);
      const roundtrip = output + '-roundtrip.abc';
      execFileSync(compiler, [...flags, '--extension=ts', `--output=${roundtrip}`, join(output, record.source)]);
      if (!disassembler) continue;
      const replay = binary => {
        const file = binary + '.pa';
        execFileSync(disassembler, ['--verbose', binary, file]);
        return sdkFixtureReplay(readFileSync(file, 'utf8'));
      };
      const before = replay(abc), after = replay(roundtrip);
      for (const values of [[], [1, 2]]) for (const selected of [1, 2, 3]) {
        for (const fault of ['none', 'acquire', 'advance', 'select', 'consume', 'missing return', 'close getter',
                             'close call', 'primitive return', 'recovery']) {
          const args = [values, selected, fault];
          assert.deepEqual(observeTryCorridor(after, ...args), observeTryCorridor(before, ...args),
            `${label} ${JSON.stringify(args)}`);
          ++comparisons;
        }
      }
      assert.ok(observeTryCorridor(after, [1, 2], 1, 'close call').events
        .some(event => Array.isArray(event) && event[0] === 'recover' && event[1] === 'close error'), label);
    }
  }
  if (disassembler) console.log(`${comparisons} terminal and continuing try replay comparisons`);
}

async function checkCapturedTerminalTry() {
  const code = `export function run(rows, choose, visit) {
    let count = 0;
    for (const item of rows) {
      const read = () => item;
      try { if (choose(item)) return read(); }
      catch (error) { visit(error, item); throw error; }
      ++count;
    }
    return count;
  }`;
  const input = join(directory, 'captured-terminal-try.js');
  writeFileSync(input, code);
  for (const api of [12, 18]) for (const level of [0, 1, 2]) {
    const label = `captured-terminal-try-API${api}-O${level}`;
    const output = join(directory, label), abc = output + '.abc';
    const flags = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`];
    execFileSync(compiler, [...flags, '--extension=js', `--output=${abc}`, input]);
    execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = manifest.records.filter(entry => entry.source_status !== 2);
    assert.ok(record?.source_approximate && record.approximate_source, label);
    assert.equal(record.source_omitted_members, undefined, label);
    assert.ok(record.source_conditional_bindings?.length, label);
    const file = join(output, record.approximate_source);
    execFileSync(compiler, [...flags, '--extension=ts', `--output=${output}-roundtrip.abc`, file]);
    const source = readFileSync(file, 'utf8');
    const {run} = await import('data:text/javascript,' + encodeURIComponent(source));
    const value = {};
    assert.equal(run([value], () => true, assert.fail), value, label);
    assert.equal(run([value], () => false, assert.fail), 1, label);
  }
}

function observeNestedClose(run, fault) {
  const events = [];
  const saved = {};
  const marker = {};
  const iterable = name => ({
    [Symbol.iterator]() {
      events.push(name + ':acquire');
      let index = 0;
      let closes = 0;
      const iterator = {
        get next() {
          events.push(name + ':next.get');
          return function () {
            if (this !== iterator) throw new Error('advance receiver');
            events.push(name + ':next.call');
            return {done: index === 2, value: name + index++};
          };
        },
        get return() {
          events.push(name + ':return.get');
          if (fault === name + ':get') throw marker;
          if (fault === name + ':absent') return undefined;
          return function () {
            if (this !== iterator) throw new Error('close receiver');
            events.push(name + ':return.call');
            if (++closes === 1) {
              if (fault === name + ':call') throw marker;
              if (fault === name + ':primitive') return 0;
            }
            return {done: true};
          };
        },
      };
      return iterator;
    },
  });
  const choose = value => {
    events.push('choose:' + value);
    if (fault === value + ':choose') throw marker;
    return value === 'a0' || (value === 'outer0' && fault.startsWith('outer:'));
  };
  const describe = value => value === marker ? 'marker' : value === saved ? 'saved' :
    value instanceof Error ? value.name : String(value);
  const report = value => events.push('report:' + describe(value));
  const result = value => ({result: describe(value), events});
  const failure = error => ({thrown: describe(error), events});
  try {
    const returned = run(iterable('outer'), iterable('a'), iterable('b'), choose, report, saved);
    return returned instanceof Promise ? returned.then(result, failure) : result(returned);
  } catch (error) {
    if (error?.name === 'AssertionError') throw error;
    return failure(error);
  }
}

function checkComposedReentry() {
  const faults = ['none', 'outer:get', 'outer:call', 'outer:primitive', 'outer:absent',
    'a:get', 'a:call', 'a:primitive', 'a:absent', 'b0:choose'];
  for (const suspends of [false, true]) {
    const name = suspends ? 'composed_async' : 'composed_sync';
    const input = join(directory, name + '.js');
    writeFileSync(input, `export ${suspends ? 'async ' : ''}function run(outer, a, b, choose, report, saved) {
      for (const x of outer) {
        try {
          if (${suspends ? 'await ' : ''}choose(x)) return saved;
          try {
            for (const y of a) { if (choose(y)) break; report(y); }
          } catch (error) { report(error); }
          for (const z of b) { if (choose(z)) break; report(z); }
        } catch (error) { report(error); }
      }
      return null;
    }`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      const flags = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`];
      execFileSync(compiler, [...flags, '--extension=js', `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      assert.equal(record.source_language, 'arkts', label);
      const roundtrip = output + '-roundtrip.abc';
      execFileSync(compiler, [...flags, '--extension=ts', `--output=${roundtrip}`, join(output, record.source)]);
      if (!suspends) {
        const replay = binary => {
          const assembly = binary + '.pa';
          execFileSync(disassembler, ['--verbose', binary, assembly]);
          return sdkFixtureReplay(readFileSync(assembly, 'utf8'));
        };
        const expected = replay(abc);
        const actual = replay(roundtrip);
        for (const fault of faults) {
          assert.deepEqual(observeNestedClose(actual, fault), observeNestedClose(expected, fault), `${label}/${fault}`);
        }
        assert.deepEqual(observeNestedClose(actual, 'outer:call').events, [
          'outer:acquire', 'outer:next.get', 'outer:next.call', 'choose:outer0',
          'outer:return.get', 'outer:return.call', 'report:marker', 'outer:return.call',
        ], label);
      }
    }
  }
}

function observeCaches(run, count, empty, fault) {
  const marker = {};
  const result = {};
  const events = [];
  const at = (site, loop, value) => {
    events.push([site, loop]);
    if (fault?.site === site && fault.loop === loop) throw marker;
    return value;
  };
  const inputs = [];
  for (let loop = 0; loop < count; ++loop) {
    const iterable = {
      [Symbol.iterator]() {
        assert.equal(this, iterable);
        let step = 0;
        const iterator = {
          get next() {
            return at('read next', loop, function () {
              assert.equal(this, iterator);
              const done = step++ !== 0 || loop === empty;
              return at('advance', loop, {
                get done() { return at('done', loop, done); },
                get value() { return at('value', loop, loop + 100); },
              });
            });
          },
          return() {
            assert.equal(this, iterator);
            return at('close', loop, {});
          },
        };
        return at('acquire', loop, iterator);
      },
    };
    Object.defineProperty(inputs, loop, {get: () => at('input', loop, iterable)});
  }
  try {
    const returned = run(inputs, (value, i) => {
      if (value === marker) at('caught', -i);
      else {
        assert.equal(value, i + 100);
        at('body', i);
      }
    }, result);
    assert.equal(returned, result);
    return {events, threw: false};
  } catch (error) {
    assert.equal(error, marker);
    return {events, threw: true};
  }
}

async function checkManyIterators() {
  const variants = [
    {name: 'serial', count: 24, form: loops => loops.join('\n')},
    {name: 'reacquire', count: 9, form: loops => `for (let pass = 0; pass < 2; ++pass) { ${loops.join('\n')} }`},
    {name: 'handlers', count: 10, form: loops => loops.map((loop, i) =>
      `try { ${loop} } catch (error) { collect(error, ${-i}); }`).join('\n')},
    {name: 'nested', count: 10, form: loops => loops.reduceRight((inner, loop) =>
      loop.replace('/* nested */', inner), '')},
  ];
  for (const {name, count, form} of variants) {
    const loops = Array.from({length: count}, (_, i) =>
      `for (const item of args[${i}]) { collect(item, ${i}); /* nested */ }`);
    const code = `export function run(args, collect, result) { ${form(loops)} return result; }`;
    const {run: expected} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(directory, name + '.js');
    writeFileSync(input, code);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      const middle = count >> 1;
      const faults = [undefined, ...['input', 'acquire', 'read next', 'advance', 'done', 'value', 'body']
        .map(site => ({site, loop: middle}))];
      for (const empty of [undefined, 0, count - 1]) for (const fault of faults) {
        assert.deepEqual(observeCaches(actual, count, empty, fault), observeCaches(expected, count, empty, fault),
          `${label}/${empty}/${fault?.site}`);
      }
    }
  }
}

async function checkCloseAcrossLoops() {
  const bodies = {
    whileReturn: ['while (actions.again())', 'actions.save(item); return item;'],
    countedReturn: ['for (let i = 0; i < actions.count(); ++i)', 'return actions.save(item);'],
    innerBreak: ['while (actions.again())', 'break;'],
  };
  const observe = async (run, stop, fault) => {
    const events = [];
    const marker = {};
    const step = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const make = (name, values) => ({
      [Symbol.iterator]() {
        step(`acquire ${name}`);
        let index = 0;
        const iterator = {
          next() {
            assert.equal(this, iterator);
            const done = index === values.length;
            return step(`advance ${name}`, {done, value: done ? undefined : values[index++]});
          },
          get return() {
            if (fault === `absent ${name}`) {
              step(`lookup close ${name}`);
              return undefined;
            }
            return step(`lookup close ${name}`, function () {
              assert.equal(this, iterator);
              return step(`close ${name}`, fault === `primitive ${name}` ? null : {});
            });
          },
        };
        return iterator;
      },
    });
    let loop = 0;
    const actions = {
      again: () => step('while', loop++ < 2),
      count: () => step('count', 2),
      stop: item => step('stop', item === stop),
      save: item => step('save', item),
      step: () => step('step'),
      end: () => step('end'),
      cleanup: () => step('cleanup'),
      done: () => step('done', 'done'),
    };
    try {
      return {events, value: await run(make('inner', [1, 2]), actions)};
    } catch (error) {
      if (error === marker) return {events, threw: 'fault'};
      if (error instanceof TypeError && /^primitive /.test(fault ?? '')) return {events, threw: 'type'};
      throw error;
    }
  };
  let comparisons = 0;
  for (const [name, [loop, completion]] of Object.entries(bodies)) {
    const source = `export function run(items, actions) {
      try {
        ${loop} {
          for (const item of items) {
            if (actions.stop(item)) { ${completion} }
            actions.step(item);
          }
          actions.end();
        }
      } finally { actions.cleanup(); }
      return actions.done();
    }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = name + '-O' + level;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const restored = await import(pathToFileURL(join(output, record.source)));
      // The compiler can protect the inlined finalizer with its own handler.
      // Replay the SDK's actual exception intervals for throwing cleanup.
      const assembly = output + '.pa';
      execFileSync(disassembler, ['--verbose', abc, assembly]);
      const original = sdkFixtureReplay(readFileSync(assembly, 'utf8'));
      for (const stop of [0, 1, 2]) {
        const normal = await observe(original, stop);
        const faults = [undefined, ...new Set(normal.events), 'absent inner', 'primitive inner'];
        for (const fault of faults) {
          assert.deepEqual(await observe(restored.run, stop, fault),
            await observe(original, stop, fault), `${label}/${stop}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} comparisons for iterator closes across enclosing loops`);
}

async function checkCloseBeforeLabel() {
  function observe(run, values, n, selected, fault) {
    const events = [];
    const marker = {};
    let closeCount = 0;
    const event = (name, value) => {
      events.push([name, value]);
      if (name === fault) throw marker;
      return value;
    };
    const input = {
      [Symbol.iterator]() {
        assert.equal(this, input);
        event('acquire');
        let index = 0;
        const iterator = {
          next() {
            assert.equal(this, iterator);
            const value = event('advance', values[index++]);
            return {done: index > values.length, value};
          },
          get return() {
            assert.equal(this, iterator);
            event('lookup close');
            if (fault === 'absent') return undefined;
            if (fault === 'nullish') return null;
            return function () {
              assert.equal(this, iterator);
              event('close');
              if (++closeCount === 2 && fault === 'second close') throw marker;
              return fault === 'primitive' ? 0 : {};
            };
          },
        };
        return iterator;
      },
    };
    const pick = value => event('pick', value) === selected;
    const visit = value => event('visit', value);
    const after = value => event('after', value);
    try {
      return {events, value: run(input, pick, visit, after, n)};
    } catch (error) {
      if (error === marker) return {events, threw: 'injected'};
      if (error instanceof TypeError && fault === 'primitive') return {events, threw: 'type'};
      throw error;
    }
  }
  const forms = [
    ['parent-continue', 'continue outer;', 'after(saved);'],
    ['conditional-tail', 'continue outer;', 'if (saved) after(saved);'],
    ['local-break', 'break;', 'after(saved);'],
    ['two-native-closes', 'continue outer;', 'after(saved);', true],
  ];
  let comparisons = 0;
  for (const optimization of [1, 2]) for (const [name, completion, tail, nested] of forms) {
    const inner = `for (const item of input) {
      if (pick(item)) {
        visit(item);
        if (!saved) { saved = item; ${completion} }
      }
    }`;
    const source = `export function run(input, pick, visit, after, limit) {
      let saved;
      outer: for (let i = 0; i < limit; ++i) {
        ${nested ? `for (const parent of input) { visit(parent); ${inner} }` : inner}
        ${tail}
      }
      return saved;
    }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    // The unoptimized outer-continue lowering has a separate ownership
    // gap before control projection. Exercise the labelled route at O1 and O2.
    for (const api of [12, 18, 24]) {
      const label = `${name}-API${api}-O${optimization}`;
      const output = join(directory, label), abc = output + '.abc', assembly = output + '.pa';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      execFileSync(disassembler, ['--verbose', abc, assembly]);
      const original = sdkFixtureReplay(readFileSync(assembly, 'utf8'));
      for (const values of [[], [0, 2], [1, 2]]) for (const n of [0, 1, 3])
        for (const selected of [-1, 0, 1, 2])
          for (const fault of [undefined, 'acquire', 'advance', 'lookup close', 'close', 'pick', 'visit', 'after',
            'absent', 'nullish', 'primitive', ...(nested ? ['second close'] : [])]) {
            assert.deepEqual(observe(actual, values, n, selected, fault),
              observe(original, values, n, selected, fault), `${label}/${values}/${n}/${selected}/${fault}`);
            ++comparisons;
          }
    }
  }
  console.log(`${comparisons} comparisons for iterator closes before enclosing labels`);
}

async function observeImports(run, fault) {
  const marker = {};
  const events = [];
  const imports = [];
  let cursor = 0;
  const iterable = {
    [Symbol.iterator]() {
      assert.equal(this, iterable);
      events.push('acquire');
      const iterator = {
        get next() {
          events.push('read next');
          return function () {
            assert.equal(this, iterator);
            const step = cursor++;
            events.push(`advance ${step}`);
            return {
              done: step === 2,
              value: {
                [Symbol.toPrimitive]() {
                  events.push(`specifier ${step}`);
                  if (fault === 'specifier' && step === 0) throw marker;
                  return fault === 'module' && step === 0
                    ? 'data:text/javascript,throw new Error("module failed")'
                    : `data:text/javascript,export default ${step + 17}`;
                },
              },
            };
          };
        },
        return() {
          assert.equal(this, iterator);
          events.push('close');
          return {};
        },
      };
      return iterator;
    },
  };
  const errorValue = error => error === marker ? 'marker' : error.message;
  let result;
  try {
    result = await run(iterable, value => {
      events.push('observe');
      if (fault === 'observer') throw marker;
      imports.push(Promise.resolve(value).then(module => module.default, errorValue));
    });
  } catch (error) {
    result = errorValue(error);
  }
  return {events, values: await Promise.all(imports), result};
}

async function checkImportsInsideIterators() {
  for (const [name, body] of Object.entries({
    importAwaited: 'observe(await import(item));',
    importSaved: 'const pending = import(item); observe(await pending);',
    importDirect: 'observe(import(item));',
  })) {
    const code = `export async function run(iterable, observe) {
      for (const item of iterable) { ${body} }
      return 3;
    }`;
    const {run: expected} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(directory, name + '.js');
    writeFileSync(input, code);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const fault of [undefined, 'specifier', 'module', 'observer']) {
        assert.deepEqual(await observeImports(actual, fault), await observeImports(expected, fault),
          `${label}/${fault}`);
      }
    }
  }
}

try {
  checkTerminalTryCorridors();
  checkStagedLoopExit();
  await checkCapturedTerminalTry();
  // Returning from the inner loop first closes it, then the outer loop.
  // A catch enclosing only the inner loop remains active for Ark inline close.
  for (const [name, asyncPrefix, test, handler] of [
    ['nestedClose', '', 'item.ok', 'report(error);'],
    ['awaitClose', 'async ', 'await item.ok', 'report(error);'],
    ['exitCatch', '', 'item.ok', 'return error;'],
  ]) {
    const input = join(directory, name + '.js');
    writeFileSync(input, `export ${asyncPrefix}function run(rows) {
      for (const row of rows) {
        try {
          for (const item of row) {
            if (${test}) return item;
          }
        } catch (error) { ${handler} }
      }
      return false;
    }`);
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', '--opt-level=' + level, '--output=' + abc, input]);
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record.source_complete, name + level);
      const file = join(output, record.source);
      const text = readFileSync(file, 'utf8');
      assert.match(text, /for \([^)]* of .*?try \{.*?for \([^)]* of .*?return .*?catch \(/s);
      if (name === 'exitCatch') assert.doesNotMatch(text, /report\(/);
      else {
        assert.equal(record.source_language, 'arkts');
        assert.match(text, /catch \(.*?report\(/s);
      }
      checkArkSource(file, output);
    }
  }
  for (const {name, body, ark = false, outer = false} of cases) {
    const loop = `for (const x of iterable) { ${body} }`;
    const implementation = outer ? `try { ${loop} } catch (error) { report(undefined, error); }` : loop;
    const code = `export class Example {
      static run(iterable, choose, report, saved) { ${implementation} return null; }
      static intact(value) { return value + 1; }
    }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, code);
    const source = disassembler && (await import('data:text/javascript,' + encodeURIComponent(code))).Example;
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      if (disassembler) {
        const assembly = output + '.pa';
        execFileSync(disassembler, ['--verbose', abc, assembly]);
        checkReentry(readFileSync(assembly, 'utf8'), source.run, name, level);
      }
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      const label = `${name} O${level}`;
      assert.equal(record.source_complete, true, label);
      assert.equal(record.source_omitted_members, undefined, label);
      const file = join(output, record.source);
      if (ark) {
        assert.equal(record.source_language, 'arkts', label);
        assert.match(file, /\.ets$/);
        assert.match(readFileSync(file, 'utf8'), /for \([^)]* of /);
        checkArkSource(file, output, source?.run, name);
      } else {
        const {Example} = await import(pathToFileURL(file));
        for (const value of [0, -7, 40]) assert.equal(Example.intact(value), value + 1, label);
        const saved = {};
        assert.equal(Example.run([3], x => x === 3, assert.fail, saved), saved, label);
      }
      const method = methodOf(output, record);
      if (completionProbe && ark) {
        const raw = execFileSync(completionProbe, [abc, String(method), '--mixed-advance'], {encoding: 'utf8'});
        assert.match(raw, /verified mixed advance pc=\d+/, label);
      }
      if (completionProbe && name === 'inner-return') {
        for (const input of ['parameter', 'literal']) {
          const changed = execFileSync(completionProbe, [abc, String(method), `--mixed-advance-${input}`], {encoding: 'utf8'});
          assert.match(changed, /verified foreign advance input/, `${label} ${input}`);
        }
        const performance = spawnSync(structure, [abc, output + '-performance', '--value-source',
          '--performance-method', String(method)], {encoding: 'utf8'});
        assert.equal(performance.status, 0, label);
        const receipt = performance.stderr.trim().split('\n').map(line => JSON.parse(line))
          .find(row => row.method_performance === method);
        assert.ok(receipt, label);
        assert.equal(receipt.source_status, 'complete', label);
        assert.equal(receipt.samples.filter(sample => sample.phase === 'close_solve' && !sample.verification).length, 1, label);
      }
    }
  }
  if (completionProbe) {
    await checkProtectedCloseEntry();
    checkComposedReentry();
    const input = join(directory, 'separate-handlers.js');
    writeFileSync(input, `export class Example {
      static run(iterable, choose, report, saved) {
        for (const x of iterable) {
          try { if (choose(x)) break; } catch (error) { report(x, error); }
          try { if (choose(x)) return saved; } catch (error) { report(x, error); }
        }
        return null;
      }
      static intact(value) { return value + 1; }
    }`);
    for (const level of [0, 1, 2]) {
      const output = join(directory, `separate-handlers-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, `separate handlers O${level}`);
      assert.equal(record.source_language, 'arkts', `separate handlers O${level}`);
      checkArkSource(join(output, record.source), output);
      const method = methodOf(output, record);
      const raw = execFileSync(completionProbe, [abc, String(method), '--stale-mixed-advance'], {encoding: 'utf8'});
      assert.match(raw, /verified stale advance input/, `separate handlers O${level}`);
    }
    for (const count of [2, 3]) {
      const loops = ['a', 'b', 'a'].slice(0, count).map(iterable =>
        `for (const x of ${iterable}) { ${cases[0].body} }`).join('\n');
      const input = join(directory, `sibling-iterators-${count}.js`);
      writeFileSync(input, `export class Example {
        static run(a, b, choose, report, saved) { ${loops} return null; }
        static intact(value) { return value + 1; }
      }`);
      for (const level of [0, 1, 2]) {
        const output = join(directory, `sibling-iterators-${count}-O${level}`);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, output, '--value-source']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const [record] = manifest.records.filter(entry => entry.source_status !== 2);
        const label = `sibling-iterators-${count} O${level}`;
        const method = methodOf(output, record);
        const raw = execFileSync(completionProbe, [abc, String(method), '--mixed-advance'], {encoding: 'utf8'});
        const pcs = [...raw.matchAll(/verified mixed advance pc=(\d+)/g)].map(match => Number(match[1]));
        assert.equal(new Set(pcs).size, count, label);

      }
    }
  }
  if (!disassembler) {
    await checkManyIterators();
    await checkImportsInsideIterators();
  } else {
    await checkForwardedClose();
    await checkCloseAcrossLoops();
    await checkCloseBeforeLabel();
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
