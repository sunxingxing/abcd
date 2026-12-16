// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {runInNewContext} from 'node:vm';
import {createHash} from 'node:crypto';
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'abcd-close-continuation-'));
const source = `export async function run(items, actions, token) {
  try {
    for (const item of items) {
      if (actions.stop(item)) return;
      await actions.step(item);
    }
  } finally {
    if (token !== null) actions.cleanup(token);
  }
  return actions.done();
}`;

async function observe(run, stop, token, fault) {
  const log = [];
  const error = new Error(fault);
  const event = (name, ...args) => {
    log.push([name, ...args]);
    if (name === fault) throw error;
  };
  const items = {[Symbol.iterator]() {
    event('iterator');
    let item = 0;
    return {
      next() { event('next'); return {value: ++item, done: item > 2}; },
      get return() {
        event('get return');
        return () => { event('close'); return {}; };
      },
    };
  }};
  const actions = {
    stop(item) { event('stop', item); return item === stop; },
    use(item) { event('use', item); },
    fail(reason) { assert.equal(reason, error); event('caught'); },
    async step(item) { await Promise.resolve(); event('step', item); },
    cleanup(value) { event('cleanup', value); },
    done() { event('done'); return 'finished'; },
  };
  try {
    return {log, value: await run(items, actions, token)};
  } catch (caught) {
    assert.equal(caught, error);
    return {log, threw: true};
  }
}

async function checkLoopTransfers() {
  const cases = [
    ['enumeration', 'outer: for (const key in more()) { for (const item of items) { if (test(item, key)) continue outer; effect(item); } done(); }', [0]],
    ['local-continue', 'for (const key in more()) { for (const item of items) { if (test(item, key)) continue; effect(item); } done(); }', [0, 2]],
    ['while', 'outer: while (more()) { for (const item of items) { if (test(item)) continue outer; effect(item); } done(); }', [0]],
    ['nested', 'outer: while (more()) { for (const item of items) { for (const child of item) { if (test(child)) continue outer; effect(child); } done(); } }', [0, 2]],
  ];
  function trace(run, name, count, selected, fault) {
    const events = [], marker = new Error(fault);
    const visit = (site, ...args) => {
      events.push([site, ...args]);
      if (site === fault) throw marker;
    };
    const iterable = (site, nested) => ({
      [Symbol.iterator]() {
        visit(`${site} acquire`);
        let index = 0;
        const iterator = {
          next() {
            assert.equal(this, iterator);
            visit(`${site} advance`, index);
            if (index === count) return {done: true};
            ++index;
            return {value: nested ? iterable('child', false) : index, done: false};
          },
          get return() {
            assert.equal(this, iterator);
            visit(`${site} lookup`);
            if (fault === 'absent') return undefined;
            return function () {
              assert.equal(this, iterator);
              visit(`${site} close`);
              return fault === 'primitive' ? 0 : {};
            };
          },
        };
        return iterator;
      },
    });
    let round = 0;
    const more = () => {
      visit('more', round);
      return name === 'enumeration' || name === 'local-continue' ? {first: true, second: true} : round++ < 2;
    };
    const test = (item, key) => { visit('test', item, key); return item === selected; };
    try {
      const value = run(iterable('item', name === 'nested'), more, test, item => visit('effect', item), () => visit('done'));
      return {events, value};
    } catch (error) {
      assert.ok(error === marker || (fault === 'primitive' && error instanceof TypeError));
      return {events, exception: error === marker ? 'marker' : error.name};
    }
  }

  for (const [name, body, levels] of cases) {
    const code = `export function run(items, more, test, effect, done) { ${body} }`;
    const input = join(work, `${name}.js`);
    writeFileSync(input, code);
    const original = (await import(`data:text/javascript,${encodeURIComponent(code)}`)).run;
    for (const api of [18, 24]) for (const level of levels) {
      const label = `${name}-api${api}-O${level}`;
      const abc = join(work, `${label}.abc`), out = join(work, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(out, record.source)))).run;
      for (const count of [0, 1, 3]) for (const selected of [0, 1, 3]) {
        for (const fault of ['', 'test', 'item lookup', 'item close', 'child close', 'absent', 'primitive']) {
          assert.deepEqual(trace(recovered, name, count, selected, fault),
            trace(original, name, count, selected, fault), `${label}/${count}/${selected}/${fault}`);
        }
      }
    }
  }
}

async function checkRetainedFinallyWrite() {
  const variants = {
    returnLiteral: ['return;', 'true'],
    returnComputed: ['return;', 'actions.replacement()'],
    breakLiteral: ['break exit;', 'true'],
    throwLiteral: ['throw actions.failure;', 'true'],
  };
  async function trace(create, count, fault) {
    const events = [];
    const failure = new Error('body');
    const closeFailure = new Error('close');
    let captured;
    const items = {[Symbol.asyncIterator]() {
      events.push('open');
      let index = 0;
      return {
        async next() { events.push(`next:${index}`); return {value: index, done: index++ === count}; },
        get return() {
          events.push('lookup');
          if (fault === 'absent') return undefined;
          if (fault === 'lookup') throw closeFailure;
          return async () => {
            events.push('close');
            if (fault === 'close') throw closeFailure;
            return {};
          };
        },
      };
    }};
    const actions = {
      failure,
      capture(action) { captured = action; },
      async step(item) { events.push(`step:${item}`); },
      replacement() { events.push('replacement'); return true; },
      after() { events.push('after'); },
    };
    const action = create(items, actions);
    assert.equal(action, captured);
    for (let execution = 0; execution < 2; execution++) {
      try { events.push(['value', await action()]); }
      catch (error) {
        assert.ok(error === failure || error === closeFailure);
        events.push(['error', error === failure ? 'body' : 'close']);
      }
    }
    return events;
  }
  for (const [name, [transfer, rhs]] of Object.entries(variants)) {
    const code = `export function create(items, actions) {
      const action = async () => {
        exit: try {
          for await (const item of items) {
            if (!finished) { ${transfer} }
            await actions.step(item);
          }
        } finally { finished = ${rhs}; actions.after(); }
        return finished;
      };
      actions.capture(action);
      let finished = false;
      return action;
    }`;
    const input = join(work, `${name}.js`);
    writeFileSync(input, code);
    const {create: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`, out = join(work, label), abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {create: recovered} = await import(pathToFileURL(join(out, record.source)));
      for (const count of [0, 1, 2]) for (const fault of ['', 'absent', 'lookup', 'close']) {
        assert.deepEqual(await trace(recovered, count, fault), await trace(original, count, fault),
          `${label}/${count}/${fault}`);
      }
    }
  }
}

// A step in finally can fail after the outer iterator has closed.
// The catch must see the cleanup assignment, with no second outer close.
async function checkNestedSteps() {
  for (const suspend of [false, true]) {
    const text = `export async function run(xs, ys, a) {
      let saved = a.initial;
      try {
        try {
          for (const x of xs) if (a.test(x)) return a.value(x);
          saved = a.exhausted();
        } finally {
          saved = a.cleanup(saved);
          for (const y of ys) ${suspend ? 'await ' : ''}a.consume(y);
        }
      } catch (error) { return a.catch(error, saved); }
      return a.done(saved);
    }`;
    const input = join(work, 'steps-' + suspend + '.js');
    writeFileSync(input, text);
    for (const level of [0, 1, 2]) {
      const out = input + '-' + level;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        '--opt-level=' + level, '--output=' + out + '.abc', input]);
      execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const row = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.ok(row.source_complete, JSON.stringify(row.source_failure));
      const actual = (await import(pathToFileURL(join(out, row.source)))).run;
      // Ark re-enters finally on a failed return-path cleanup. Compare
      // against the original ABC trace, not the pre-compilation JS.
      const context = {abcdOracleConstructor: actual};
      await runInNewContext(readFileSync(new URL('./closed_nested_steps.js', import.meta.url), 'utf8'), context);
      assert.equal(createHash('sha256').update(context.abcdOracleTrace).digest('hex'),
        '4d55950c9a40f0376f286a54de9c9eeb4e585f5b2b476c99d80544c575fb7ff3');
    }
  }
}

async function checkConditionalCleanup() {
  const cases = [
    ['one', 'if (actions.enabled) actions.done();'],
    ['both', 'if (actions.enabled) actions.done(); else actions.other();'],
    ['nested', 'if (actions.enabled) { if (actions.extra) actions.done(); }'],
    ['successive', 'if (actions.enabled) actions.done(); if (actions.extra) actions.other();'],
    ['forward', 'if (actions.enabled) actions.done(); if (actions.extra) actions.other();'],
    ['captured', 'if (actions.enabled) actions.done(actions.detail.value); if (actions.extra) actions.other();'],
    ['throwAfterLoop', 'try { actions.done(); } finally { actions.other(); }'],
    ['throwWithGuards', 'try { if (token !== null) actions.done(); } finally { if (actions.extra) actions.other(); }'],
    ['twoReturns', 'try { actions.done(); } finally { actions.other(); }'],
    ['pairedConditions', 'try { if (token !== null && token !== undefined) actions.done(); } finally { if (actions.extra) actions.other(); }'],
    ['cleanupFinally', 'try { actions.done(); } finally { actions.other(); }'],
    ['conditionalFinally', 'try { if (token !== null) actions.done(); } finally { if (actions.extra) actions.other(); }'],
    ['handled', 'try { actions.done(); } catch (e) { actions.fail(e); }'],
    ['handledCondition', 'try { if (token !== null) actions.done(); } catch (e) { actions.fail(e); }'],
    ['conditionalHandler', 'if (token !== null) { try { actions.done(); } catch (e) { actions.fail(e); } }'],
    ['innerHandler', 'try { try { actions.done(); } catch (e) { actions.fail(e); } } catch (e) { actions.other(); }'],
    ['siblings', 'try { actions.done(); } catch (e) { actions.fail(e); } try { actions.other(); } catch (e) { actions.fail(e); }'],
    ['rethrow', 'try { actions.done(); } catch (e) { throw e; }'],
    ['nullable', 'if (token !== null) actions.done();'],
    ['nullableElse', 'if (token === null) actions.done(); else actions.other();'],
    ['twoChecks', 'if (token !== null) actions.done(); if (token != null) actions.other();'],
    ['abrupt', 'if (actions.enabled) actions.done(); else throw actions.error;'],
    // A closure allocation needs a separate environment correspondence proof.
    ['closure', 'if (actions.enabled) actions.done(() => 1);'],
  ];
  const load = async code => (await import('data:text/javascript,' + encodeURIComponent(code))).Worker;
  async function observe(Worker, stop, enabled, extra, fault) {
    const events = [];
    const visit = name => {
      events.push(name);
      if (fault === name) throw new Error(name);
    };
    function* items() {
      try { yield 1; yield 2; } finally { visit('close'); }
    }
    const actions = {
      stop(x) { visit('stop'); return x === stop; },
      test(x) { visit('test'); return stop === 0 && x === 2; },
      use(x) { visit('use' + x); },
      fail(e) { events.push(e.message); },
      get enabled() { visit('enabled'); return enabled; },
      get extra() { visit('extra'); return extra; },
      get detail() { visit('detail'); return {value: 7}; },
      done() { visit('done'); },
      other() { visit('other'); },
    };
    try { events.push(await new Worker().scan(items(), actions, enabled ? 0 : extra ? null : undefined)); }
    catch (e) { events.push('throw', e.message); }
    return events;
  }
  for (const [name, cleanup] of cases) {
    const input = join(work, name + '.js');
    const forwarded = name === 'forward' || name === 'captured';
    const throwsAfterLoop = name === 'throwAfterLoop' || name === 'throwWithGuards';
    const secondReturn = throwsAfterLoop || name === 'twoReturns' || name === 'pairedConditions';
    const nullable = secondReturn || ['nullable', 'nullableElse', 'twoChecks', 'handled', 'handledCondition', 'conditionalHandler',
      'innerHandler', 'siblings', 'rethrow', 'cleanupFinally', 'conditionalFinally'].includes(name);
    const code = `export class Worker {
      ready() { return true; }
      ${forwarded || nullable ? 'async ' : ''}scan(items, actions${nullable ? ', token' : ''}) {
        ${name === 'captured' ? 'actions.read = () => actions;' : ''}
        ${forwarded ? 'try {' : ''}
        try {
          for (const item of items) {
            try { if (actions.stop(item)) return item; ${secondReturn ? 'if (actions.test(item)) return token;' : ''} }
            catch (error) { actions.fail(error); }
            actions.use(item);
          }
          ${throwsAfterLoop ? "throw new Error('exhausted');" : ''}
        } finally { ${cleanup} }
        ${forwarded ? '} catch (e) { actions.fail(e); }' : ''}
      }
    }`;
    writeFileSync(input, code);
    for (const level of [0, 1, 2]) {
      const out = join(work, 'conditional-' + name + level);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, '--output=' + abc, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'abrupt' || name === 'closure' || name === 'rethrow') {
        assert.equal(record.source_status, 4);
        assert.equal(record.source_omitted_members.length, 1);
        if (name === 'closure') {
          const [{causes}] = record.source_omitted_members;
          assert.ok(causes.some(cause => cause.domain === 'abcd::source::CompletionError'));
        }
        const source = readFileSync(join(out, record.incomplete_source), 'utf8');
        assert.match(source, /ready\(\)/);
        assert.doesNotMatch(source, /\bscan\s*\([^)]*\)\s*\{/);
        continue;
      }
      assert.equal(record.source_status, throwsAfterLoop ? 0 : 5, name + level + JSON.stringify(record.source_failure));
      const source = readFileSync(join(out, throwsAfterLoop ? record.source : record.approximate_source), 'utf8');
      if (!throwsAfterLoop) assert.match(source, /APPROXIMATE/);
      const original = await load(code), recovered = await load(source);
      for (const stop of [0, 1, 2, 3]) for (const enabled of [false, true]) for (const extra of [false, true])
        for (const fault of ['', 'stop', 'test', 'use1', 'enabled', 'extra', 'detail', 'close', 'done', 'other']) {
          assert.deepEqual(await observe(recovered, stop, enabled, extra, fault),
            await observe(original, stop, enabled, extra, fault), JSON.stringify({name, level, stop, enabled, extra, fault}));
        }
    }
  }
}

async function checkSharedCleanup() {
  for (const [name, prefix, body, shared, asyncRun = Boolean(prefix)] of [
    ['direct', '', 'try { for (const x of rows) { try { if (h.stop(x)) return x; } catch (e) { h.fail(e); } h.use(x); } } finally { h.done(); }', true],
    ['binding', 'function finish(h) { h.done(); }', 'try { for (const x of rows) { try { if (h.stop(x)) return x; } catch (e) { h.fail(e); } h.use(x); } } finally { finish(h); }', true],
    // An outer catch splits the optimized handler and body exits. Both
    // direct and captured cleanup calls must keep their original dispatch.
    ['outer', '', 'try { try { for (const x of rows) { try { if (h.stop(x)) return x; } catch (e) { h.fail(e); } h.use(x); } } finally { h.done(); } } catch (e) { h.fail(e); }', true],
    ['outerBinding', 'function finish(h) { h.done(); }', 'try { try { for (const x of rows) { try { if (h.stop(x)) return x; } catch (e) { h.fail(e); } h.use(x); } } finally { finish(h); } } catch (e) { h.fail(e); }', true],
    // The inner cleanup precedes iterator close. Only the outer one
    // belongs to the retained return, including a bare async return.
    ['nestedReturn', '', 'try { for (const x of rows) { try { try { if (h.stop(x)) return x; } catch (e) { h.fail(e); } h.use(x); } finally { h.use(0); h.use(1); } } } finally { h.done(); }', true],
    ['nestedBare', '', 'try { for (const x of rows) { try { try { if (h.stop(x)) return; } catch (e) { h.fail(e); } h.use(x); } finally { h.use(0); h.use(1); } } } finally { h.done(); }', true, true],
    // A per-item finally runs before close and belongs inside the catch.
    ['inner', '', 'for (const x of rows) { try { try { if (h.stop(x)) return x; } finally { h.done(); } } catch (e) { h.fail(e); } h.use(x); }', false],
  ]) {
    for (const level of [0, 1, 2]) {
      const input = join(work, name + level + '.js');
      const abc = input + '.abc';
      const out = join(work, name + level);
      const code = prefix + ' export ' + (asyncRun ? 'async ' : '') + 'function run(rows,h) {' + body + '}';
      writeFileSync(input, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, '--output=' + abc, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, shared ? 5 : 0, name + level + JSON.stringify(record.source_failure));
      const text = readFileSync(join(out, shared ? record.approximate_source : record.source), 'utf8');
      assert.equal(text.includes('APPROXIMATE'), shared);
      const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;
      const original = await load(code), recovered = await load(text);
      for (const stop of [0, 1, 2]) {
        for (const fault of ['', 'stop', 'use', 'close', 'done']) {
          const expected = await observe(original, stop, null, fault);
          // The compiled return executes its first cleanup inside the
          // item catch. A failing call is caught, then the ordinary item
          // path runs and its finally attempts the cleanup again.
          if ((name === 'nestedReturn' || name === 'nestedBare') && stop === 1 && fault === 'use') {
            const first = expected.log.findIndex(([event]) => event === 'use');
            expected.log.splice(first + 1, 0, ['caught'], ['use', 1], ['use', 0]);
          }
          // Ark re-enters the per-item finally if inline return cleanup fails.
          if (!shared && stop && fault === 'done') {
            const index = expected.log.findIndex(([event, item]) => event === 'stop' && item === stop);
            expected.log.splice(index + 1, 0, ['done']);
          }
          assert.deepEqual(await observe(recovered, stop, null, fault), expected,
            JSON.stringify({name, level, stop, fault}));
        }
      }
    }
  }
}

try {
  const input = join(work, 'continuation.js');
  writeFileSync(input, source);
  const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
  for (const level of [0, 1, 2]) {
    const abc = join(work, `continuation-O${level}.abc`);
    const out = join(work, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const recovered = (await import(pathToFileURL(join(out, record.source)))).run;
    for (const stop of [0, 1, 2]) {
      for (const token of [null, undefined, 'value']) {
        for (const fault of ['', 'iterator', 'next', 'stop', 'step', 'get return', 'close', 'done']) {
          const label = JSON.stringify({level, stop, token, fault});
          assert.deepEqual(await observe(recovered, stop, token, fault),
            await observe(original, stop, token, fault), label);
        }
      }
    }
  }
  await checkSharedCleanup();
  await checkConditionalCleanup();
  await checkNestedSteps();
  await checkLoopTransfers();
  await checkRetainedFinallyWrite();
} finally {
  rmSync(work, {recursive: true, force: true});
}
