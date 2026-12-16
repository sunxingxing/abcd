// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {createHash} from 'node:crypto';
import {runInNewContext} from 'node:vm';
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-generator-yield-reference-'));
// Ark previewer 26.0.0.105, API 18 O0/O2. Normalize only the additional
// completed-result wrapper on RETURN. All cleanup re-entry events stay.
const cleanupTraces = new Map([
  ['delegated_finally', 'e3bc494b861147ae70996390f0db78c22a00987b2af48cc3e656bf19a6c4cd69'],
  ['delegated_finally_call', '074be782e8f1efca29d24c93f9b2f01e93eca7349f328675d34b215f13b942aa'],
]);
const cases = {
  resume_after_catch: `for (let i = 0; i < 3; ++i) {
    try { probe.save(yield probe.offer(i)); } catch (error) { probe.save(i); }
  }`,
  resume_after_continue: `for (let i = 0; i < 3; ++i) {
    try { if (i) yield probe.offer(i); } catch (error) { continue; }
  }`,
  delegated_finally: 'try { yield 1; } finally { yield* iterable; }',
  delegated_finally_call: 'try { yield probe.offer(1); } finally { probe.save(yield* probe.delegate(2)); }',
  delegated_sibling: 'try { yield 2; } finally { probe.save(3); } yield* probe.delegate(1);',
  delegated_loop: 'for (const x of iterable) { yield x; yield* probe.delegate(x); }',
  delegated_store: 'receiver.value = yield* probe.delegate(receiver.input);',
  delegated_transform: 'if (receiver.enabled) receiver.value = probe.before(yield* probe.delegate(receiver.input));',
  delegated_read: 'probe.save(yield* probe.delegate(receiver.input));',
  named: 'for (const x of iterable) { probe.save(receiver.method(probe.before(x), yield probe.offer(x), probe.after())); }',
  computed: 'for (const x of iterable) { probe.save(receiver[probe.key()](probe.before(x), yield probe.offer(x))); }',
  inner_call: 'for (const x of iterable) { probe.save(receiver.method(receiver.prepare(x), yield probe.offer(x))); }',
  same_call: 'for (const x of iterable) { probe.save(receiver.method(receiver.method(x), yield probe.offer(x))); }',
  returned: 'for (const x of iterable) { const received = yield probe.offer(x); if (received) return received; }',
  shared: 'for (const x of iterable) { const received = yield probe.offer(x); probe.save(receiver.method(received, received)); }',
  delayed: 'for (const x of iterable) { const received = yield probe.offer(x); probe.save(receiver.method(received)); }',
};

const guardedCases = {
  guarded_sum: 'let total = 0; for (const x of iterable) { total += receiver.method(config.before(x), yield probe.offer(x)); } return total;',
  guarded_computed_argument: 'let total = 0; for (const x of iterable) { total += receiver.method(config[probe.key()](x), yield probe.offer(x)); } return total;',
};

function generator(module, capture) {
  if (capture === 'none') return module.run;
  return (probe, receiver, iterable) => {
    let run;
    const stop = {};
    try {
      module.make(value => {
        run = value;
        if (capture === 'uninitialized') throw stop;
      }, probe);
    } catch (error) {
      assert.equal(error, stop);
    }
    assert.equal(typeof run, 'function');
    return run(probe, receiver, iterable);
  };
}

function observe(run, steps, failure, close) {
  const log = [];
  const injected = {};
  const caller = {};
  const fault = new Error('observation');
  function event(name, value) {
    log.push(name);
    if (name === failure) throw fault;
    return value;
  }
  let callee = function(...args) {
    assert.equal(this, receiver);
    return event('original:' + args.join(','), args.length);
  };
  const receiver = {
    enabled: true, input: 9,
    set value(value) { assert.equal(this, receiver); event('write:' + value); },
    get method() { return event('get method', callee); },
    prepare(value) { assert.equal(this, receiver); return event('prepare', value); },
  };
  const probe = {
    *delegate(value) { yield event('offer', value); return value + 1; },
    key() { return event('key', 'method'); },
    before(value) { return event('before', value + 10); },
    method(value) { assert.equal(this, probe); return event('before', value + 10); },
    offer(value) { return event('offer', value); },
    after() { return event('after', 23); },
    save(value) { return event('save:' + value); },
  };
  let position = 0;
  const iterator = {
    next() { return {value: ++position, done: position > 2}; },
    get return() {
      event('close getter');
      if (close === 'absent') return undefined;
      if (close === 'noncallable') return 2;
      return function() {
        assert.equal(this, iterator);
        assert.equal(arguments.length, 0);
        return event('close call', close === 'primitive' ? 1 : {});
      };
    },
  };
  const iterable = {[Symbol.iterator]: () => iterator};
  const generator = run(probe, receiver, iterable);
  const values = [];
  for (const operation of steps) {
    try {
      const r = generator[operation](operation === 'return' ? caller : operation === 'throw' ? injected : 17);
      values.push({done: r.done, value: r.value === caller ? 'caller' : r.value});
    } catch (error) {
      values.push(error === injected ? 'injected' : error === fault ? 'fault' : error.name);
    }
    if (operation === 'next') callee = function(...args) {
      assert.equal(this, receiver);
      return event('replacement:' + args.join(','), -1);
    };
  }
  return {log, values};
}

const sequences = [['next','next','next','next'], ['next','return','next'], ['next','throw','next'],
  ['next','next','return','next'], ['return','next'], ['throw','next']];
let comparisons = 0;
try {
  // O0 re-enters a private delegate range. O2 recycles scratch. Each resumed
  // write must use the index saved before suspension, even on the next trip.
  const loop = `export function* run(rows, f, g) {
    let out = [], n = 0;
    for (let i = 0; i < rows.length; i++) {
      const row = rows[i];
      if (row.active) g(out, n++, {value: yield* f(row.x)});
      g(i, n);
    }
    return out;
  }`;
  function counters(run, steps) {
    const log = [];
    const it = run([{active: true, x: 3}, {active: false}, {active: true, x: 5}],
      function* (x) { yield x; return x + 1; }, (out, index, item) => {
        if (item) out[index] = item.value;
        else log.push([out, index]);
      });
    for (const step of steps) {
      try { log.push(it[step](42)); }
      catch (e) { assert.equal(e, 42); log.push('throw'); }
    }
    return log;
  }
  for (const level of [0, 1, 2]) {
    const file = join(root, 'counters.js'), output = join(root, 'counters-' + level);
    writeFileSync(file, loop);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + output + '.abc', file]);
    execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
    const row = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
    assert.ok(row.source_complete, JSON.stringify(row.source_failure));
    const generated = await import(pathToFileURL(join(output, row.source)));
    const reference = await import('data:text/javascript,' + encodeURIComponent(loop));
    for (const steps of sequences)
      assert.deepEqual(counters(generated.run, steps), counters(reference.run, steps));
  }
  for (const [name, body] of Object.entries({...cases, ...guardedCases})) {
    const guarded = Object.hasOwn(guardedCases, name);
    const parameters = 'probe, receiver, iterable';
    const code = guarded ? `export function make(publish, initial) {
      publish(function* run(${parameters}) { ${body} });
      let config = initial;
    }` : `export function* run(${parameters}) { ${body} }`;
    const source = join(root, name + '.js');
    writeFileSync(source, code);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 1, 2]) {
      const out = join(root, name + '-O' + level);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module','--merge-abc','--extension=js','--target-api-version=18',
        '--opt-level=' + level, '--output=' + abc, source]);
      execFileSync(engine, [abc,out,'--workers','8','--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out,'manifest.json')));
      const record = records.find(item => item.source_status !== 2);
      if (cleanupTraces.has(name)) {
        assert.equal(record.source_approximate, true, JSON.stringify(record.source_failure));
        const file = join(out, record.approximate_source);
        assert.match(readFileSync(file, 'utf8'), /APPROXIMATE.*delegated iterator/);
        const {run} = await import(pathToFileURL(file));
        const context = {abcdOracleConstructor: run};
        runInNewContext(readFileSync(new URL('./generator_finally_trace.js', import.meta.url), 'utf8'), context);
        const rows = JSON.parse(context.abcdOracleTrace);
        assert.equal(rows.length, 54);
        assert.equal(createHash('sha256').update(context.abcdOracleTrace).digest('hex'), cleanupTraces.get(name));
        comparisons += rows.length;
        continue;
      }
      assert.ok(record?.source_complete, `${name} O${level}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await import(pathToFileURL(join(out, record.source)));
      for (const capture of guarded ? ['initialized', 'uninitialized'] : ['none']) {
        for (const steps of sequences) for (const fault of [undefined,'get method','key','before','offer','after','close getter','close call'])
          for (const close of ['valid','absent','noncallable','primitive']) {
            assert.deepEqual(observe(generator(recovered, capture), steps, fault, close),
              observe(generator(original, capture), steps, fault, close),
              `${out}/${capture}/${steps}/${fault}/${close}`);
            ++comparisons;
          }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(`Generator member calls across yield: ${comparisons} behavior comparisons passed`);
