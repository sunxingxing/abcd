// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {recordNodeEvidence} from '../support/isa/oracle_evidence.mjs';
// Engine publication and independent source oracle. Fixture source never enters
// the engine. The raw close certificate/recovery mutations are separate tests.
import assert from 'node:assert/strict';
import {traceAsyncForOf} from '../support/for_of_async_oracle.mjs';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
const [engine, fixtures] = process.argv.slice(2);
const temporary = mkdtempSync(join(tmpdir(), 'abcd-close-exits-'));
async function compare(suffix) {
  const root = join(temporary, 'run' + suffix);
  mkdirSync(root);
  const out = join(root, 'multi');
  execFileSync(engine, [join(fixtures, 'multi' + suffix + '.abc'), out, '--workers', '8', '--value-source', '--language-source']);
  const records = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.filter(r => r.source_status !== 2);
  assert.equal(records.length, 1);
  assert.equal(records[0].source_status, 0, JSON.stringify(records[0].source_failure));
  const file = join(out, records[0].source);
  execFileSync(process.execPath, ['--check', file]);
  const actual = (await import(pathToFileURL(file))).scan;
  const expected = (await import('data:text/javascript;base64,' +
      Buffer.from(readFileSync(join(fixtures, 'multi.js'))).toString('base64'))).scan;
  assert.equal(actual.length, expected.length);
  const modes = ['normal', 'break', 'return', 'throw', 'continue'];
  const outcomes = ['object', 'missing', 'null', 'getter-throw', 'call-throw', 'primitive'];
  let cases = 0;
  function run(fn, values, mode, outcome, throwAt, log = []) {
    const body = new RangeError('body');
    const saved = globalThis.bodyError;
    globalThis.bodyError = body;
    const input = {[Symbol.iterator]() {
      log.push('acquire');
      let index = 0;
      const iterator = {get next() {
        log.push('next-get');
        return function() {
          log.push(['next', this === iterator]);
          return index < values.length ? {done: false, value: values[index++]} : {done: true};
        };
      }};
      if (outcome !== 'missing') Object.defineProperty(iterator, 'return', {get() {
        log.push('return-get');
        if (outcome === 'getter-throw') throw new SyntaxError('getter');
        if (outcome === 'null') return null;
        return function() {
          log.push(['return-call', this === iterator]);
          if (outcome === 'call-throw') throw new URIError('call');
          return outcome === 'primitive' ? 1 : {};
        };
      }});
      return iterator;
    }};
    let visits = 0;
    try {
      const result = fn(input, x => {
        log.push(['visit', x]);
        if (++visits === throwAt) throw body;
      }, mode);
      log.push(['result', result]);
    } catch (e) {
      log.push(['error', e.constructor.name, e === body]);
    } finally { globalThis.bodyError = saved; }
    return log;
  }
  for (const values of [[], [3], [3, 8]]) for (const mode of modes)
    for (const outcome of outcomes) for (const at of [0, 1, 2]) {
      assert.deepEqual(run(actual, values, mode, outcome, at),
          run(expected, values, mode, outcome, at), `${values}/${mode}/${outcome}/${at}`);
      ++cases;
    }
  const caughtOut=join(root,'catch');
  execFileSync(engine,[join(fixtures,'catch' + suffix + '.abc'),caughtOut,'--workers','8','--value-source','--language-source']);
  const caughtRecord=JSON.parse(readFileSync(join(caughtOut,'manifest.json'))).records.find(r=>r.source_status!==2);
  assert.equal(caughtRecord.source_status,0,JSON.stringify(caughtRecord.source_failure));
  const caughtFile=join(caughtOut,caughtRecord.source);
  execFileSync(process.execPath,['--check',caughtFile]);
  const caughtActual=(await import(pathToFileURL(caughtFile))).scan;
  const caughtExpected=(await import('data:text/javascript;base64,'+Buffer.from(readFileSync(join(fixtures,'catch.js'))).toString('base64'))).scan;
  for(const values of [[],[3],[3,8]])for(const mode of ['normal','break','return'])for(const outcome of outcomes)for(const at of [0,1,2]) {
    assert.deepEqual(run(caughtActual,values,mode,outcome,at),run(caughtExpected,values,mode,outcome,at),`catch/${values}/${mode}/${outcome}/${at}`);++cases;
  }
  const asyncOut=join(root,'async');
  execFileSync(engine,[join(fixtures,'async' + suffix + '.abc'),asyncOut,'--workers','8','--value-source','--language-source']);
  const asyncRecord=JSON.parse(readFileSync(join(asyncOut,'manifest.json'))).records.find(r=>r.source_status!==2);
  assert.equal(asyncRecord.source_status,0,JSON.stringify(asyncRecord.source_failure));
  const asyncFile=join(asyncOut,asyncRecord.source);execFileSync(process.execPath,['--check',asyncFile]);
  const asyncActual=(await import(pathToFileURL(asyncFile))).scan;
  const asyncExpected=(await import('data:text/javascript;base64,'+Buffer.from(readFileSync(join(fixtures,'async.js'))).toString('base64'))).scan;
  for(const values of [[],[3],[3,8]])for(const mode of ['normal','break','return'])
    for(const outcome of outcomes)for(const at of [0,1,2])for(const rejected of [false,true]) {
      assert.deepEqual(await traceAsyncForOf(asyncActual,values,mode,outcome,at,rejected),await traceAsyncForOf(asyncExpected,values,mode,outcome,at,rejected),`async/${values}/${mode}/${outcome}/${at}/${rejected}`);++cases;
    }
  async function liveout(name, exported, source = name + '.js', variant = suffix) {
    const output = join(root, name);
    execFileSync(engine, [join(fixtures, name + variant + '.abc'), output, '--workers', '8', '--value-source', '--language-source']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
    const file = join(output, record.source);
    execFileSync(process.execPath, ['--check', file]);
    const original = join(fixtures, source);
    return {
      output, original, actual: (await import(pathToFileURL(file)))[exported],
      expected: (await import('data:text/javascript;base64,' + readFileSync(original).toString('base64')))[exported],
    };
  }
  const last = await liveout('liveout', 'scan');
  let lastCases = 0;
  for (const values of [[], [3], [3, 8]]) for (const mode of modes)
    for (const outcome of outcomes) for (const at of [0, 1, 2]) {
      assert.deepEqual(run(last.actual, values, mode, outcome, at),
          run(last.expected, values, mode, outcome, at), `liveout/${values}/${mode}/${outcome}/${at}`);
      ++lastCases;
    }
  const several = await liveout('several_breaks', 'choose');
  const route = fn => (iterable, visit, mode) =>
    fn(iterable, key => mode === 'break' && key === 3, (...values) => visit(values), 17, 8, 29);
  let severalCases = 0;
  for (const values of [[], [3], [3, 8], [3, 9, 8]]) for (const mode of ['normal', 'break'])
    for (const outcome of outcomes) for (const at of [0, 1, 2]) {
      assert.deepEqual(run(route(several.actual), values, mode, outcome, at),
          run(route(several.expected), values, mode, outcome, at), `several/${values}/${mode}/${outcome}/${at}`);
      ++severalCases;
    }
  cases += lastCases + severalCases;

  const provider = fn => (iterable, visit, mode) => {
    const receiver = {
      get rows() {
        visit('rows:get');
        return function() {
          visit(['rows:call', this === receiver]);
          if (mode === 'rows-throw') throw new RangeError('rows');
          if (mode === 'acquire-throw') return {[Symbol.iterator]() { throw new TypeError('acquire'); }};
          return iterable;
        };
      },
    };
    return fn(receiver, error => visit(['caught', error.message]));
  };
  for (const opt of suffix ? [] : [0, 1, 2]) {
    const name = `saved_iterable-O${opt}`;
    const saved = await liveout(name, 'read', 'saved_iterable.js', '');
    let savedCases = 0;
    for (const values of [[], [3], [3, 8]]) for (const mode of ['normal', 'rows-throw', 'acquire-throw'])
      for (const at of [0, 1, 2]) {
        assert.deepEqual(run(provider(saved.actual), values, mode, 'object', at),
            run(provider(saved.expected), values, mode, 'object', at), `${name}/${values}/${mode}/${at}`);
        ++savedCases;
      }
    cases += savedCases;
    recordNodeEvidence({abc:join(fixtures,name+'.abc'),output:saved.output,original:saved.original,
      producer:import.meta.url,cases:savedCases,engine});
  }

  const nested = await liveout('nested', 'scan');
  function runNested(fn, outer, inner, mode, close) {
    const log = [];
    const saved = globalThis.innerIterable;
    globalThis.innerIterable = {
      [Symbol.iterator]() {
        log.push('inner:acquire');
        let index = 0;
        return {
          next() {
            log.push('inner:next');
            return index < inner.length ? {done: false, value: inner[index++]} : {done: true};
          },
          return() {
            log.push('inner:return');
            if (close === 'throw') throw new TypeError('inner close');
            return {};
          },
        };
      },
    };
    try {
      return run((rows, visit) => fn(rows, (a, b) => visit([a, b]), mode),
          outer, mode, 'object', 0, log);
    } finally {
      globalThis.innerIterable = saved;
    }
  }
  let nestedCases = 0;
  for (const outer of [[], [1, 2]]) for (const inner of [[], [3, 4]])
    for (const mode of ['normal', 'return', 'throw']) for (const close of ['object', 'throw']) {
      assert.deepEqual(runNested(nested.actual, outer, inner, mode, close),
          runNested(nested.expected, outer, inner, mode, close), `nested/${outer}/${inner}/${mode}/${close}`);
      ++nestedCases;
    }
  cases += nestedCases;
  recordNodeEvidence({abc:join(fixtures,'nested' + suffix + '.abc'),output:nested.output,original:nested.original,
    producer:import.meta.url,cases:nestedCases,engine});

  const transfers = [
    ['labelled', suffix, ['continue', 'break', 'return']],
    ['outer_exit', suffix, ['inner', 'outer']],
  ];
  if (!suffix) transfers.push(['labelled', '.default', ['continue', 'break', 'return']]);
  for (const [name, variant, routes] of transfers) {
    const stem = name + variant;
    const scan = await liveout(stem, 'scan', name + '.js', '');
    let checked = 0;
    for (const values of [[], [0], [4], [4, 0]]) for (const mode of routes)
      for (const outcome of outcomes) for (const at of [0, 1, 2]) {
        assert.deepEqual(run(scan.actual, values, mode, outcome, at),
            run(scan.expected, values, mode, outcome, at), `${stem}/${values}/${mode}/${outcome}/${at}`);
        ++checked;
      }
    cases += checked;
    recordNodeEvidence({abc:join(fixtures, stem + '.abc'), output:scan.output,
      original:scan.original, producer:import.meta.url, cases:checked, engine});
  }
  recordNodeEvidence({abc:join(fixtures,'multi' + suffix + '.abc'),output:out,original:join(fixtures,'multi.js'),producer:import.meta.url,cases:270,engine});
  recordNodeEvidence({abc:join(fixtures,'catch' + suffix + '.abc'),output:caughtOut,original:join(fixtures,'catch.js'),producer:import.meta.url,cases:162,engine});
  recordNodeEvidence({abc:join(fixtures,'async' + suffix + '.abc'),output:asyncOut,original:join(fixtures,'async.js'),producer:import.meta.url,cases:324,engine});
  recordNodeEvidence({abc:join(fixtures,'liveout' + suffix + '.abc'),output:last.output,original:last.original,producer:import.meta.url,cases:lastCases,engine});
  recordNodeEvidence({abc:join(fixtures,'several_breaks' + suffix + '.abc'),output:several.output,original:several.original,producer:import.meta.url,cases:severalCases,engine});
  console.log(JSON.stringify({suffix, published: suffix ? 8 : 12, differential_cases: cases}));
}
try {
  for (const suffix of ['', '.O1']) await compare(suffix);
} finally { rmSync(temporary, {recursive: true, force: true}); }
