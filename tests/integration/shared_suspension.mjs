// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixtures, name, optimization, compiler, arkOracle] = process.argv.slice(2);
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
const readJson = path => JSON.parse(readFileSync(path, 'utf8'));
const load = bytes => import('data:text/javascript;base64,' + bytes.toString('base64'));
const verifyReceiver = receiver => assert.equal(receiver, undefined);
const settle = async action => {
  try { return {returned: await action()}; }
  catch (error) { return {threw: error}; }
};

function deferred() {
  let resolve, reject;
  const promise = new Promise((ok, fail) => { resolve = ok; reject = fail; });
  return {promise, resolve, reject};
}

async function verifyAwait(resume, catches) {
  function activate(trace, label, choose, mode, tailThrows = false) {
    const pending = deferred();
    const value = Symbol('await value');
    const fault = Symbol('await rejection');
    const result = Symbol('tail result');
    const tailFault = Symbol('tail throw');
    const operand = arm => function() {
      verifyReceiver(this);
      trace.push([label, arm]);
      if (mode === 'throw') throw fault;
      return pending.promise;
    };
    const completion = resume(choose, operand('left'), operand('right'), function(input) {
      verifyReceiver(this);
      trace.push([label, 'tail', input]);
      if (tailThrows) throw tailFault;
      return result;
    });
    assert.ok(completion instanceof Promise);
    let done = false;
    const observed = settle(() => completion).then(outcome => { done = true; return outcome; });
    const runsTail = mode === 'resolve' || catches;
    return {
      start: [label, choose ? 'left' : 'right'],
      tail: runsTail ? [[label, 'tail', mode === 'resolve' ? value : fault]] : [],
      expected: !runsTail ? {threw: fault} : tailThrows ? {threw: tailFault} : {returned: result},
      observed, isDone: () => done,
      release() {
        if (mode === 'resolve') pending.resolve(value);
        if (mode === 'reject') pending.reject(fault);
      },
    };
  }

  let cases = 0;
  for (const choose of [false, true]) {
    for (const mode of ['resolve', 'throw', 'reject']) {
      for (const tailThrows of [false, true]) {
        if (tailThrows && !catches && mode !== 'resolve') continue;
        const trace = [];
        const current = activate(trace, 'single', choose, mode, tailThrows);
        // A synchronous operand throw can already have entered the catch.
        const early = [current.start, ...(mode === 'throw' ? current.tail : [])];
        assert.deepEqual(trace, early);
        await Promise.resolve();
        assert.deepEqual(trace, early);
        if (mode !== 'throw') assert.ok(!current.isDone());
        current.release();
        assert.deepEqual(await current.observed, current.expected);
        assert.deepEqual(trace, [current.start, ...current.tail]);
        ++cases;
      }
    }
    for (const secondMode of ['resolve', 'reject']) {
      for (const releaseSecondFirst of [false, true]) {
        const trace = [];
        const a = activate(trace, 'first', choose, 'resolve');
        const b = activate(trace, 'second', !choose, secondMode);
        const [first, last] = releaseSecondFirst ? [b, a] : [a, b];
        assert.deepEqual(trace, [a.start, b.start]);
        first.release();
        assert.deepEqual(await first.observed, first.expected);
        assert.ok(!last.isDone());
        assert.deepEqual(trace, [a.start, b.start, ...first.tail]);
        last.release();
        assert.deepEqual(await last.observed, last.expected);
        assert.deepEqual(trace, [a.start, b.start, ...first.tail, ...last.tail]);
        ++cases;
      }
    }
  }
  return cases;
}

async function verifyGenerator(resume, async, cleanup, cleanupReentry = false) {
  function activate(choose, operandFailure, cleanupFailure, tailOutcome) {
    const log = [];
    const yielded = Symbol('yielded value');
    const input = Symbol('resumed value');
    const result = Symbol('tail result');
    const fault = Symbol('abrupt completion');
    const cleanupFault = Symbol('cleanup throw');
    const secondCleanupFault = Symbol('second cleanup throw');
    const rejectionValue = Object.defineProperty({}, 'then', {get() {
      log.push('rejection value assimilated');
      return resolve => resolve('wrong value');
    }});
    let cleanupCalls = 0;
    const operand = arm => function() {
      verifyReceiver(this);
      log.push(arm);
      if (operandFailure === 'throw') throw fault;
      if (operandFailure === 'reject') return Promise.reject(fault);
      return yielded;
    };
    const iterator = resume(choose, operand('left'), operand('right'), function(value) {
      verifyReceiver(this);
      log.push(['tail', value]);
      if (tailOutcome === 'throw') throw fault;
      if (tailOutcome === 'reject') return Promise.reject(rejectionValue);
      return result;
    }, function() {
      verifyReceiver(this);
      log.push('cleanup');
      if (++cleanupCalls === 1 && cleanupFailure) throw cleanupFault;
      if (cleanupCalls === 2 && cleanupFailure === 'every') throw secondCleanupFault;
    });
    assert.deepEqual(log, []);
    assert.equal(iterator[async ? Symbol.asyncIterator : Symbol.iterator](), iterator);
    return {iterator, log, yielded, input, result, fault, cleanupFault, secondCleanupFault, rejectionValue,
      prefix: [choose ? 'left' : 'right', ...(cleanup ? ['cleanup'] : [])]};
  }

  let cases = 0;
  for (const choose of [false, true]) {
    for (const action of ['next', 'throw', 'return']) {
      for (const cleanupFailure of cleanup ? [false, 'first', 'every'] : [false]) {
        const s = activate(choose, undefined, cleanupFailure);
        assert.deepEqual(await s.iterator.next(), {value: s.yielded, done: false});
        assert.deepEqual(s.log, s.prefix.slice(0, 1));
        const outcome = await settle(() => s.iterator[action](action === 'throw' ? s.fault : s.input));
        const tail = action === 'next' && !cleanupFailure;
        const retries = action === 'return' && cleanupFailure && cleanupReentry;
        const expected = cleanupFailure ? {threw: retries && cleanupFailure === 'every'
          ? s.secondCleanupFault : s.cleanupFault}
          : action === 'throw' ? {threw: s.fault}
          : {returned: {value: tail ? s.result : s.input, done: true}};
        assert.deepEqual(outcome, expected);
        assert.deepEqual(await s.iterator.next(), {value: undefined, done: true});
        assert.deepEqual(s.log, [...s.prefix, ...(retries ? ['cleanup'] : []),
          ...(tail ? [['tail', s.input]] : [])]);
        ++cases;
      }
    }
    for (const operandFailure of async ? ['throw', 'reject'] : ['throw']) {
      const s = activate(choose, operandFailure, false);
      assert.deepEqual(await settle(() => s.iterator.next()), {threw: s.fault});
      assert.deepEqual(await s.iterator.next(), {value: undefined, done: true});
      assert.deepEqual(s.log, s.prefix);
      ++cases;
    }
    if (async) {
      for (const tailOutcome of ['throw', 'reject']) {
        const s = activate(choose, undefined, false, tailOutcome);
        assert.deepEqual(await s.iterator.next(), {value: s.yielded, done: false});
        const outcome = await settle(() => s.iterator.next(s.input));
        assert.equal(outcome.threw, tailOutcome === 'throw' ? s.fault : s.rejectionValue);
        assert.deepEqual(await s.iterator.next(), {value: undefined, done: true});
        assert.deepEqual(s.log, [...s.prefix, ['tail', s.input]]);
        ++cases;
      }
    }
    for (const action of ['throw', 'return']) {
      const s = activate(choose, undefined, false);
      assert.deepEqual(await settle(() => s.iterator[action](s.input)),
        action === 'throw' ? {threw: s.input} : {returned: {value: s.input, done: true}});
      assert.deepEqual(await s.iterator.next(), {value: undefined, done: true});
      assert.deepEqual(s.log, []);
      ++cases;
    }
    const first = activate(choose, undefined, false);
    const second = activate(!choose, undefined, false);
    assert.deepEqual(await first.iterator.next(), {value: first.yielded, done: false});
    assert.deepEqual(await second.iterator.next(), {value: second.yielded, done: false});
    assert.deepEqual(await second.iterator.next(second.input), {value: second.result, done: true});
    assert.deepEqual(first.log, first.prefix.slice(0, 1));
    assert.deepEqual(await settle(() => first.iterator.throw(first.fault)), {threw: first.fault});
    assert.deepEqual(first.log, first.prefix);
    assert.deepEqual(second.log, [...second.prefix, ['tail', second.input]]);
    ++cases;
  }
  return cases;
}

function verifyArkGenerator(abc, source, directory) {
  const record = 'async_generator_finally';
  const compile = (arguments_, output, input) => execFileSync(compiler,
    ['--extension=js', '--target-api-version=24', ...arguments_, '--output', output, input],
    {timeout: 30000});
  const drivers = [0, 1].map(level => {
    const driver = join(directory, `driver-O${level}.abc`);
    compile([`--opt-level=${level}`], driver, join(fixtures, record + '_ark.js'));
    return driver;
  });
  const trace = (driver, input) => {
    const log = execFileSync(arkOracle, [driver, input, record, 'resume'], {encoding: 'utf8', timeout: 30000});
    const lines = [...log.matchAll(/^ABCD-ARK-TRACE (.+)$/gm)];
    assert.equal(lines.length, 1, log);
    return JSON.parse(lines[0][1]);
  };
  const reference = trace(drivers[0], abc);
  assert.deepEqual(trace(drivers[1], abc), reference, 'O1 driver');
  assert.equal(reference.length, 32);
  for (const choose of [false, true]) {
    const rows = reference.filter(row => row.choose === choose);
    const object = rows.find(row => row.test.tail === 'reject-object');
    assert.ok(object.sameReason && object.outcome.result.done && !object.log.includes('reason.then'));
    const injected = rows.find(row => row.test.input === 'reject');
    assert.deepEqual(injected.outcome, {error: 'return rejection'});
    assert.equal(injected.log.filter(item => item === 'cleanup').length, 1);
    const reentry = rows.find(row => row.test.method === 'return' && row.test.cleanup === 'every');
    assert.deepEqual(reentry.outcome, {error: 'cleanup 2'});
    assert.equal(reentry.log.filter(item => item === 'cleanup').length, 2);
  }
  const input = join(directory, record + '.js');
  writeFileSync(input, source);
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const recompiled = join(directory, `recovered-O${level}.abc`);
    compile(['--module', '--merge-abc', `--opt-level=${level}`, `--record-name=${record}`,
      `--source-file=${record}.js`], recompiled, input);
    for (const driver of drivers) {
      assert.deepEqual(trace(driver, recompiled), reference, `Ark O${level} via ${driver}`);
      comparisons += reference.length;
    }
  }
  return comparisons;
}

const evidence = readJson(join(fixtures, 'compiler.json'));
const fixture = evidence.fixtures[name];
assert.ok(fixture);
const compiled = fixture.compiled[optimization];
assert.ok(compiled);
const source = readFileSync(join(fixtures, name + '.js'));
const abc = join(fixtures, name + '-O' + optimization + '.abc');
assert.equal(digest(source), fixture.source_sha256);
assert.equal(digest(readFileSync(abc)), compiled.sha256);
const original = await load(source);
const isAwait = name === 'await' || name === 'await_catch';
const arkCompletion = name === 'async_generator_finally';
const cleanup = name === 'generator_finally' || arkCompletion;
const verify = isAwait ? resume => verifyAwait(resume, name === 'await_catch')
  : resume => verifyGenerator(resume, arkCompletion, cleanup);
const referenceCases = await verify(original.resume);

const mutant = isAwait
  ? async (choose, left, right, tail) => tail(choose ? left() : right())
  : cleanup
    ? (choose, left, right, tail) => original.resume(choose, left, right, tail, () => {})
    : (choose, left, right, tail) => original.resume(choose, left, right, () => tail(undefined));
await assert.rejects(() => verify(mutant), {code: 'ERR_ASSERTION'});

const temporary = mkdtempSync(join(tmpdir(), 'abcd-shared-suspension-'));
try {
  const output = join(temporary, 'source');
  execFileSync(structure, [abc, output, '--value-source', '--workers', '8'], {timeout: 30000});
  const manifest = readJson(join(output, 'manifest.json'));
  assert.deepEqual(manifest.abc_version, evidence.abc_version);
  const record = manifest.records.find(row => ['mjs', 'ets'].some(extension =>
    row.planned_source === `sources/${name}.${extension}`));
  assert.ok(record);
  const metadata = readJson(join(output, record.metadata));
  const method = metadata.methods.find(entry => entry.runtime_name === 'resume');
  const creator = metadata.methods.find(entry => entry.runtime_name === 'func_main_0');
  assert.equal(method?.entity, compiled.method);
  assert.equal(creator?.entity, compiled.creator);
  assert.equal(method.initial_kind, isAwait ? 'async' : arkCompletion ? 'async_generator' : 'generator');

  const result = {fixture: name, optimization: Number(optimization), method: method.entity,
    abc_sha256: compiled.sha256, referenceCases, mutantsDetected: 1};
  assert.equal(record.source_status, 0, JSON.stringify(record));
  assert.equal(record.source_complete, true, JSON.stringify(record));
  assert.equal(record.source_failure, undefined);
  if (arkCompletion) {
    assert.equal(record.source_language, 'arkts');
    assert.ok(record.source.endsWith('.ets'), JSON.stringify(record));
  }
  const emitted = readFileSync(join(output, record.source));
  execFileSync(process.execPath, ['--input-type=module', '--check'], {input: emitted, timeout: 30000});
  const recovered = await load(emitted);
  // Node checks the emitted control flow. Ark separately checks how the native
  // async generator settles an explicit return on this runtime.
  const decompiledCases = cleanup
    ? await verifyGenerator(recovered.resume, arkCompletion, true, true)
    : await verify(recovered.resume);
  assert.equal(decompiledCases, referenceCases);
  const arkComparisons = compiler && arkOracle ? verifyArkGenerator(abc, emitted, temporary) : undefined;
  console.log(JSON.stringify({...result, status: 'verified', decompiledComparisons: decompiledCases, arkComparisons}));
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
