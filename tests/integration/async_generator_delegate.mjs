// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, disassemble, build, probe] = process.argv.slice(2);
const temporary = mkdtempSync(join(build, 'async-generator-delegate-'));
const bodies = {
  discarded: 'yield* hooks.items();',
  consumed: 'const result = yield* hooks.items(); hooks.finish(result);',
  repeated: 'yield* hooks.items(); yield* hooks.items();',
  'with-await': 'await hooks.prepare(); const result = yield* hooks.items(); await hooks.finish(result);',
  caught: 'try { yield* hooks.items(); } catch (error) { hooks.report(error); }',
  'caught-with-locals': `const label = hooks.label();
    try { yield* hooks.items(); }
    catch (error) { hooks.report(error, label); backup.finish(label); }`,
};
const enclosures = {
  'for-await': 'for await (const value of input.items()) { yield* value; }',
  'for-of': 'for (const value of input.items()) { yield* value; }',
  finally: 'try { yield* input; } finally { cleanup(); }',
  'awaited-finally': 'try { yield* input; } finally { await cleanup(); }',
};

function inspectReturns(abc) {
  return JSON.parse(execFileSync(probe, ['--delegate-return-ports', abc], {encoding: 'utf8'}));
}

function changePendingReturn(abc, output, port) {
  assert.equal(port.uses.length, 1, JSON.stringify(port));
  const [{byte, previous}] = port.uses;
  const bytes = readFileSync(abc);
  if (port.pending_await) {
    assert.equal(bytes[byte], 0xc4); // ASYNCFUNCTIONAWAITUNCAUGHT reads acc.
    assert.equal(bytes[previous], 0x60); // LDA v8.
    assert.equal(previous + 2, byte);
    assert.notEqual(bytes[previous + 1], bytes[byte + 1]);
    bytes[previous + 1] = bytes[byte + 1];
  } else {
    assert.equal(bytes[byte], 0xb8); // ASYNCGENERATORRESOLVE state, value, done.
    assert.notEqual(bytes[byte + 1], bytes[byte + 2]);
    bytes[byte + 2] = bytes[byte + 1];
  }
  writePatched(output, bytes);
}

function changeReturnTail(abc, output, tail, changeFlag) {
  const bytes = readFileSync(abc);
  if (changeFlag) {
    const site = tail.settlement;
    assert.equal(bytes[site], 0xb8); // ASYNCGENERATORRESOLVE state, value, done.
    assert.notEqual(bytes[site + 1], bytes[site + 3]);
    bytes[site + 3] = bytes[site + 1];
  } else {
    assert.equal(bytes[tail.return], 0x64); // RETURN acc.
    bytes[tail.return] = 0x65; // RETURNUNDEFINED.
  }
  writePatched(output, bytes);
}

async function trace(run, action, close) {
  const events = [];
  const reason = {};
  const result = (name, value) => {
    events.push([name, value === reason ? 'reason' : value]);
    return Promise.resolve({
      get done() { events.push(['get done', name]); return name !== 'first'; },
      get value() { events.push(['get value', name]); return name; },
    });
  };
  const hooks = {
    prepare() { events.push('prepare'); },
    label() { events.push('label'); return 'retained'; },
    items() {
      assert.equal(this, hooks);
      let first = true;
      const iterator = {
        get next() {
          events.push('get next');
          return function (value) {
            assert.equal(this, iterator);
            const name = first ? 'first' : 'next';
            first = false;
            return result(name, value);
          };
        },
        get throw() {
          events.push('get throw');
          return action === 'throw' ? function (value) {
            assert.equal(this, iterator);
            assert.equal(value, reason);
            return result('throw', value);
          } : undefined;
        },
        get return() {
          events.push('get return');
          if (close === 'lookup') throw reason;
          if (close === 'absent') return undefined;
          return function (value) {
            assert.equal(this, iterator);
            if (action === 'missing-throw') assert.equal(arguments.length, 0);
            if (close === 'call') throw reason;
            if (close === 'await') return Promise.reject(reason);
            return result('return', value);
          };
        },
      };
      return {[Symbol.asyncIterator]() { events.push('acquire'); return iterator; }};
    },
    finish(value) { events.push(['finish', value]); },
    report(error, label) {
      assert.equal(this, hooks);
      events.push(['catch', error === reason ? 'reason' : error instanceof TypeError ? 'TypeError' : 'foreign', label]);
    },
  };
  const generator = run(hooks, {finish(value) { events.push(['backup', value]); }});
  assert.deepEqual(events, []);
  const read = pending => pending.then(
    value => [value.done, value.value],
    error => error === reason ? 'reason' : error instanceof TypeError ? 'TypeError' : String(error),
  );
  const first = await read(generator.next('ignored'));
  assert.deepEqual(first, [false, 'first']);
  const second = await read(action === 'next' ? generator.next('payload') :
    action === 'return' ? generator.return('payload') : generator.throw(reason));
  return {events, first, second, third: await read(generator.next('after')), last: await read(generator.next())};
}

async function traceEnclosed(run, action, delegated, enclosing, synchronous = false) {
  const iterator = synchronous ? Symbol.iterator : Symbol.asyncIterator;
  const events = [];
  const reason = {};
  let innerNext = 0, outerNext = 0;
  const inner = {
    [iterator]() { return this; },
    next(value) {
      assert.equal(this, inner);
      events.push(['inner next', value]);
      return {done: innerNext++ !== 0, value: 'element'};
    },
    get return() {
      events.push('inner return lookup');
      if (delegated === 'absent') return undefined;
      return function (value) {
        assert.equal(this, inner);
        events.push(['inner return', arguments.length, value]);
        if (delegated === 'throw') throw reason;
        if (delegated === 'reject') return Promise.reject(reason);
        return {done: delegated !== 'continues', value: 'delegated return'};
      };
    },
  };
  const outer = {
    [iterator]() { return this; },
    next() {
      assert.equal(this, outer);
      events.push('outer next');
      return {done: outerNext++ !== 0, value: inner};
    },
    get return() {
      events.push('outer return lookup');
      if (enclosing === 'absent') return undefined;
      if (enclosing === 'lookup') throw reason;
      return function () {
        assert.equal(this, outer);
        assert.equal(arguments.length, 0);
        events.push('outer return');
        if (enclosing === 'call') throw reason;
        if (enclosing === 'reject') return Promise.reject(reason);
        return enclosing === 'primitive' ? 1 : {done: true};
      };
    },
  };
  const generator = run({items() { return outer; }});
  const observe = step => Promise.resolve().then(step).then(({done, value}) => [done, value],
    error => error === reason ? 'reason' : error instanceof TypeError ? 'TypeError' : String(error));
  const first = await observe(() => generator.next());
  assert.deepEqual(first, [false, 'element']);
  const second = await observe(() => action === 'throw' ? generator.throw(reason) :
    generator.return(action === 'reject-return' ? Promise.reject(reason) : 'returned'));
  const later = await observe(() => generator.next());
  return {events, first, second, later};
}

function exportRecord(abc, output) {
  execFileSync(structure, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  return manifest.records.find(record => record.source_status !== 2);
}

function disassembleFile(abc) {
  const assembly = `${abc}.asm`;
  execFileSync(disassemble, ['--verbose', abc, assembly]);
  return readFileSync(assembly, 'utf8').split('\n');
}

function offset(line) {
  assert.match(line, /# offset:\s*0x[0-9a-f]+/i);
  return Number.parseInt(line.match(/# offset:\s*0x([0-9a-f]+)/i)[1], 16);
}

function writePatched(output, bytes) {
  let low = 1, high = 0;
  for (const byte of bytes.subarray(12)) {
    low = (low + byte) % 65521;
    high = (high + low) % 65521;
  }
  bytes.writeUInt32LE(high * 65536 + low, 8);
  writeFileSync(output, bytes);
}

function changeReceiver(abc, output) {
  const call = disassembleFile(abc).find(line => /^\s*callthis1\s/.test(line));
  const site = offset(call);
  const bytes = readFileSync(abc);
  assert.equal(bytes[site], 0x2e); // CALLTHIS1 imm8, receiver v8, payload v8.
  assert.notEqual(bytes[site + 2], bytes[site + 3]);
  bytes[site + 2] = bytes[site + 3]; // Call with the sent value instead of the iterator.
  writePatched(output, bytes);
}

function changeCatchTransport(abc, output) {
  const lines = disassembleFile(abc);
  const begin = lines.findIndex(line => /^\s*getasynciterator\s/.test(line));
  assert.ok(begin >= 0);
  const receiver = /^\s*mov\s+(v\d+), a3\s/;
  const earlier = new Set(lines.slice(0, begin).map(line => line.match(receiver)?.[1]));
  const copy = lines.slice(begin + 1).find(line => earlier.has(line.match(receiver)?.[1]) && receiver.test(line));
  const site = offset(copy);
  const bytes = readFileSync(abc);
  assert.equal(bytes[site], 0x45); // MOV v8, v8. The register after a3 is a4.
  bytes[site + 2] += 1; // Only the internal copy now supplies the other argument to catch.
  writePatched(output, bytes);
}

// A source finalizer may forward the suspended return or replace it.
// Inspect the raw SSA evidence even when source projection is unavailable.
function checkSyncPorts(abc, preserves, otherReturn = false, escapes = true, nested = false) {
  const routes = inspectReturns(abc);
  assert.equal(routes.length, 1, abc);
  const [route] = routes;
  assert.equal(route.close_and_return, false);
  assert.equal(route.paired, preserves && (!otherReturn || nested), abc);
  for (const port of [route.without_method, route.completed_method]) {
    assert.ok(port);
    assert.equal(port.pending_await, false);
    assert.equal(port.uses.length, preserves ? 1 : 0, abc);
    assert.equal(port.exits.filter(kind => kind === 'forwarded').length, preserves ? 1 : 0, abc);
    assert.equal(port.exits.includes('other'), otherReturn, abc);
    assert.equal(port.exits.includes('throw'), escapes, abc);
    assert.ok(!port.exits.includes('normal'), abc);
  }
  return Math.min(route.without_method.entry, route.completed_method.entry);
}

try {
  for (const opt of [0, 1, 2]) {
    for (const [form, cleanup] of [['argument', 'yield marker;'], ['constant', 'yield 42;'],
        ['prefix', 'yield marker;'], ['call', 'notify();']]) {
      const base = join(temporary, `async-cleanup-${form}-O${opt}`);
      const source = `export async function* run(input, marker, notify) {
        try { ${form === 'prefix' ? 'yield await notify();' : ''} yield* input; } finally { ${cleanup} }
      }`;
      writeFileSync(base + '.js', source);
      const abc = base + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, base + '.js']);
      const [ports] = inspectReturns(abc);
      assert.ok(ports?.paired, base);
      const record = exportRecord(abc, base);
      assert.equal(record.source_status, 5, JSON.stringify(record.source_failure));
      const text = readFileSync(join(base, record.approximate_source), 'utf8');
      assert.match(text, /APPROXIMATE/);
      const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
      for (const closes of [true, false]) {
        for (const action of ['next', 'return', 'throw']) {
          const events = [];
          const input = { [Symbol.asyncIterator]() { return this; },
            async next() { return {value: 5, done: false}; } };
          if (closes) input.return = async value => ({value: value + 2, done: true});
          const it = run(input, 37, () => events.push('notify'));
          if (form === 'prefix') assert.deepEqual(await it.next(), {value: 1, done: false});
          assert.deepEqual(await it.next(), {value: 5, done: false});
          const result = await it.return(11);
          const completed = {value: closes ? 13 : 11, done: true};
          if (form === 'call') {
            assert.deepEqual(result, completed);
            assert.deepEqual(events, ['notify']);
            continue;
          }
          const suspended = {value: form === 'constant' ? 42 : 37, done: false};
          assert.deepEqual(result, suspended);
          if (action === 'throw') {
            // The original handler also covers the inlined cleanup.
            assert.deepEqual(await it.throw(19), suspended);
            await assert.rejects(it.next(), error => error === 19);
          } else {
            assert.deepEqual(await it[action](8), action === 'next' ? completed : {value: 8, done: true});
          }
        }
      }
      for (const role of ['without_method', 'completed_method']) {
        const changed = base + '-' + role + '.abc';
        changePendingReturn(abc, changed, ports[role]);
        assert.equal(inspectReturns(changed)[0]?.paired, false);
        assert.equal(exportRecord(changed, changed + '-out').source_status, 3);
      }
    }
  }
  for (const opt of [0, 1, 2]) {
    for (const [name, cleanup, preserves, otherReturn] of [
      ['conditional', 'if (flag) cleanup();', true],
      ['guarded', 'try { if (flag) cleanup(() => other); } catch (error) { cleanup(error); }', true],
      ['ignored', 'try { cleanup(); } catch (error) {}', true],
      ['closure', 'if (flag) cleanup(() => other);', true],
      ['template', 'cleanup(flag ? { item: other } : null);', true],
      ['receiver', 'other.invoke(input);', true],
      ['pause', 'yield 23;', true, true],
      ['pauseCall', 'yield cleanup(other);', true, true],
      ['nested', 'yield* other;', true, true],
      ['nestedGuard', 'if (flag) yield* other;', true, true],
      ['nestedTwice', 'yield* other; yield* other;', true, true],
      ['iteration', 'for (const value of other) cleanup(value);', true],
      ['replace', 'return cleanup();', false, true],
      ['mixed', 'if (flag) return cleanup();', true, true],
      ['throw', 'throw other;', false],
    ]) {
      const base = join(temporary, `sync-${name}-${opt}`);
      writeFileSync(base + '.js', `export function* run(input, other, cleanup, flag) {
        try { yield* input; } finally { ${cleanup} }
      }`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${base}.abc`, base + '.js']);
      const pauses = name.startsWith('pause');
      const nested = name.startsWith('nested') || pauses;
      const entry = checkSyncPorts(base + '.abc', preserves, otherReturn, name !== 'ignored', nested);
      if (name === 'pause' && opt === 0) {
        // One arm suspends with a different literal, even though the two
        // paths still forward the expected incoming return values.
        const abc = base + '.abc';
        const site = offset(disassembleFile(abc).find(line => /^\s*ldai\s+0x17\b/.test(line)));
        const bytes = readFileSync(abc);
        assert.equal(bytes.readInt32LE(site + 1), 23);
        bytes.writeInt32LE(24, site + 1);
        const changed = base + '-changed.abc';
        writePatched(changed, bytes);
        const [different] = inspectReturns(changed);
        assert.equal(different.paired, false);
      }
      if (name === 'receiver') {
        // Vary the receiver and argument independently without changing
        // either pending return or the iterator protocol.
        const abc = base + '.abc';
        const [route] = inspectReturns(abc);
        const boundary = Math.min(route.without_method.uses[0].byte, route.completed_method.uses[0].byte);
        const calls = disassembleFile(abc).filter(line => /^\s*callthis1\s/.test(line) && offset(line) < boundary);
        const site = offset(calls.at(-1));
        const receiver = site + 2, argument = site + 3; // CALLTHIS1 imm8, receiver v8, argument v8.
        for (const [destination, source] of [[receiver, argument], [argument, receiver]]) {
          const bytes = readFileSync(abc);
          assert.equal(bytes[site], 0x2e);
          assert.notEqual(bytes[destination], bytes[source]);
          bytes[destination] = bytes[source];
          const changed = base + '-changed.abc';
          writePatched(changed, bytes);
          const [different] = inspectReturns(changed);
          assert.equal(different.paired, false);
          assert.deepEqual(different.without_method.uses, route.without_method.uses);
          assert.deepEqual(different.completed_method.uses, route.completed_method.uses);
        }
      }
      const record = exportRecord(base + '.abc', base);
      if (pauses) {
        assert.equal(record.source_status, 5);
        const text = readFileSync(join(base, record.approximate_source), 'utf8');
        const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
        for (const closes of [false, true]) {
          for (const action of ['next', 'return', 'throw']) {
            const events = [];
            const input = [1][Symbol.iterator]();
            if (closes) input.return = value => ({value: value + 1, done: true});
            const it = run(input, 22, value => { events.push(value); return value + 1; }, true);
            assert.deepEqual(it.next(), {value: 1, done: false});
            assert.deepEqual(it.return(6), {value: 23, done: false});
            if (action === 'throw') {
              // Both emitted suspension sites are covered by the compiler's
              // catch-all. The shared cleanup runs before rethrowing.
              assert.deepEqual(it.throw(8), {value: 23, done: false});
              assert.throws(() => it.next(), error => error === 8);
            }
            else assert.deepEqual(it[action](8), {value: action === 'return' ? 8 : closes ? 7 : 6, done: true});
            assert.deepEqual(events, name === 'pauseCall' ? (action === 'throw' ? [22, 22] : [22]) : []);
          }
        }
      } else if (nested) {
        assert.equal(record.source_status, 5);
        const text = readFileSync(join(base, record.approximate_source), 'utf8');
        const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
        for (const interrupt of [false, true]) {
          const it = run([1], [3], null, true);
          assert.deepEqual(it.next(), {value: 1, done: false});
          assert.deepEqual(it.return(7), {value: 3, done: false});
          if (name === 'nestedTwice') assert.deepEqual(it.next(), {value: 3, done: false});
          assert.deepEqual(interrupt ? it.return(9) : it.next(), {value: interrupt ? 9 : 7, done: true});
        }
      } else if (preserves && !otherReturn && name !== 'iteration') {
        assert.ok(record.source_complete, JSON.stringify(record.source_failure));
        if (name === 'guarded' || name === 'ignored') {
          const text = readFileSync(join(base, record.source), 'utf8');
          const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
          const events = [];
          const outer = run([1], 11, value => {
            if (typeof value === 'function') events.push(value());
            else if (value === 7) { events.push(value); return; }
            else events.push('ignored');
            throw 7;
          }, true);
          assert.deepEqual(outer.next(), {value: 1, done: false});
          assert.deepEqual(outer.return(9), {value: 9, done: true});
          assert.deepEqual(events, name === 'guarded' ? [11, 7] : ['ignored']);
        }
      } else if (!record.source_complete) {
        assert.equal(record.source_failure?.pc, entry, base);
        const returnCleanup = 11, delegateCleanup = 16;
        const expected = preserves && !otherReturn ? returnCleanup : delegateCleanup;
        assert.ok(record.source_failure.causes.some(cause =>
          cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === expected), base);
      }
    }
    for (const [name, body] of [
      ['caught', 'try { yield first; } catch { try { yield* second; } finally { log(); } }'],
      ['shared', 'try { yield* first; } catch { yield* second; } finally { log(); }'],
      ['reused', 'try { yield* first; yield* second; yield* first; yield second; } catch { yield* second; } finally { log(); }'],
    ]) {
      const base = join(temporary, `sync-reuse-${name}-${opt}`);
      writeFileSync(base + '.js', `export function* run(first, second, log) { ${body} }`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${base}.abc`, base + '.js']);
      const record = exportRecord(base + '.abc', base);
      assert.ok(record.source_complete, JSON.stringify(record.source_failure));
      const text = readFileSync(join(base, record.source), 'utf8');
      const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
      let count = 0;
      const it = run([1], [2], () => ++count);
      assert.deepEqual(it.next(), {value: name === 'caught' ? [1] : 1, done: false});
      assert.deepEqual(it.throw(4), {value: 2, done: false});
      assert.equal(count, 0);
      assert.equal(it.next().done, true);
      assert.equal(count, 1);
    }
    for (const report of [false, true]) {
      const base = join(temporary, `sync-catch-state-${report}-${opt}`);
      const abc = base + '.abc';
      writeFileSync(base + '.js', `export function* run(first, second, log) {
        try { yield* first; } catch (error) { ${report ? 'log(error);' : ''} yield* second; }
      }`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, base + '.js']);
      const record = exportRecord(abc, base);
      assert.ok(record.source_complete, JSON.stringify(record.source_failure));
      const text = readFileSync(join(base, record.source), 'utf8');
      const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
      function* broken() { yield 1; throw 7; }
      const events = [];
      assert.deepEqual([...run(broken(), [2, 3], e => events.push(e))], [1, 2, 3]);
      assert.deepEqual(events, report ? [7] : []);
      assert.deepEqual([...run([4], [5])], [4]);

      // The result object at the final suspension is not the generator.
      const lines = disassembleFile(abc);
      const index = lines.findLastIndex(line => /^\s*suspendgenerator\s/.test(line));
      const source = lines[index - 1].match(/^\s*lda v(\d+)/);
      assert.ok(source);
      const bytes = readFileSync(abc);
      const at = offset(lines[index]);
      assert.equal(bytes[at], 0xc3);
      assert.notEqual(bytes[at + 1], Number(source[1]));
      bytes[at + 1] = Number(source[1]);
      writePatched(base + '-bad.abc', bytes);
      assert.equal(exportRecord(base + '-bad.abc', base + '-bad').source_complete, false);
    }
    const custom = join(temporary, 'sync-finally-' + opt);
    writeFileSync(custom + '.js',
      'export function* run(input, cleanup) { try { yield* input; } finally { cleanup(); } }');
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', `--opt-level=${opt}`, `--output=${custom}.abc`, custom + '.js']);
    checkSyncPorts(custom + '.abc', true);
    const result = exportRecord(custom + '.abc', custom);
    assert.ok(result.source_complete, JSON.stringify(result.source_failure));
    {
      const text = readFileSync(join(custom, result.source), 'utf8');
      const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
      const events = [];
      const iterator = run([1, 2], () => events.push('cleanup'));
      assert.deepEqual(iterator.next(), {value: 1, done: false});
      assert.deepEqual(events, []);
      assert.deepEqual(iterator.return(7), {value: 7, done: true});
      assert.deepEqual(events, ['cleanup']);
      for (const mode of ['done', 'more', 'throw', 'cleanup']) {
        const events = [];
        const failure = new Error(mode);
        const replacement = new Error('replacement');
        const inner = {
          [Symbol.iterator]() { return this; },
          next() { return {value: 1, done: false}; },
          return(value) {
            events.push(value);
            if (mode === 'throw') throw failure;
            return {value: value + 1, done: mode !== 'more'};
          }
        };
        const outer = run(inner, () => {
          events.push('cleanup');
          // API 18 puts the RETURN copy inside the catch-all. Its first
          // exception reaches the shared finalizer with the guard unset.
          if (mode === 'cleanup') throw events.length === 2 ? failure : replacement;
        });
        outer.next();
        if (mode === 'throw' || mode === 'cleanup') {
          assert.throws(() => outer.return(8), error => error === (mode === 'cleanup' ? replacement : failure));
        } else {
          assert.deepEqual(outer.return(8), {value: 9, done: mode === 'done'});
        }
        const expected = mode === 'more' ? [8] : [8, 'cleanup'];
        if (mode === 'cleanup') expected.push('cleanup');
        assert.deepEqual(events, expected, mode);
      }
    }
    // A normal break and a protected RETURN cleanup may both introduce
    // forward labels. The NEXT and RETURN continuations stay independent.
    for (const guarded of [false, true]) {
      const base = join(temporary, `sync-labelled-${opt}-${guarded}`);
      const abc = base + '.abc';
      const body = 'if (i || stop) log(stop);';
      writeFileSync(base + '.js', `export function* run(items, stop, log) {
        for (let i = 0; i < 3; ++i) {
          try { yield* items; if (stop) break; }
          catch (error) { log(error); }
          finally { ${guarded ? 'try {' + body + '} catch (error) { log(error); }' : body} }
        }
      }`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, base + '.js']);
      const record = exportRecord(abc, base);
      assert.ok(record.source_complete, JSON.stringify(record.source_failure));
      const text = readFileSync(join(base, record.source), 'utf8');
      const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
      for (const stop of [true, false]) {
        const events = [];
        const start = () => run([6, 9], stop, value => events.push(value));
        const early = start();
        assert.deepEqual(early.next(), {value: 6, done: false});
        assert.deepEqual(early.return(42), {value: 42, done: true});
        assert.deepEqual(events, stop ? [true] : []);
        events.length = 0;
        assert.deepEqual([...start()], stop ? [6, 9] : [6, 9, 6, 9, 6, 9]);
        assert.deepEqual(events, stop ? [true] : [false, false]);
      }
    }
    const used = join(temporary, 'sync-result-' + opt);
    writeFileSync(used + '.js',
      'export function* run(input, cleanup) { try { return yield* input; } finally { cleanup(); } }');
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', `--opt-level=${opt}`, `--output=${used}.abc`, used + '.js']);
    const restored = exportRecord(used + '.abc', used);
    assert.ok(restored.source_complete, JSON.stringify(restored.source_failure));
    {
      const text = readFileSync(join(used, restored.source), 'utf8');
      const {run} = await import('data:text/javascript,' + encodeURIComponent(text));
      const events = [];
      function* sequence() { yield 3; return 42; }
      const outer = run(sequence(), () => events.push('cleanup'));
      assert.deepEqual(outer.next(), {value: 3, done: false});
      assert.deepEqual(outer.next(), {value: 42, done: true});
      assert.deepEqual(events, ['cleanup']);
    }
    const base = join(temporary, 'sync-loop-' + opt);
    const source = base + '.js', abc = base + '.abc';
    const code = 'export function* run(input) { for (const value of input.items()) { yield* value; } }';
    writeFileSync(source, code);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
    const record = exportRecord(abc, base);
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const load = text => import('data:text/javascript,' + encodeURIComponent(text));
    const original = (await load(code)).run;
    const emitted = (await load(readFileSync(join(base, record.source), 'utf8'))).run;
    for (const action of ['return', 'throw']) {
      for (const delegated of ['absent', 'done', 'continues', 'throw']) {
        for (const enclosing of ['absent', 'done', 'lookup', 'call', 'primitive']) {
          assert.deepEqual(await traceEnclosed(emitted, action, delegated, enclosing, true),
            await traceEnclosed(original, action, delegated, enclosing, true),
            `sync/O${opt}/${action}/${delegated}/${enclosing}`);
        }
      }
    }
  }
  for (const [label, body] of Object.entries(enclosures)) {
    const source = join(temporary, `${label}.js`);
    writeFileSync(source, `export async function* run(input, cleanup) { ${body} }`);
    for (const opt of [0, 1, 2]) {
      const abc = join(temporary, `${label}-O${opt}.abc`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
      const routes = inspectReturns(abc);
      assert.equal(routes.length, 1, `${label}/O${opt} ${JSON.stringify(routes)}`);
      const {without_method: absent, completed_method: completed} = routes[0];
      assert.ok(absent && completed, JSON.stringify(routes));
      assert.notEqual(absent.entry, completed.entry);
      assert.ok(absent.copies > 0 && completed.copies > 0);
      assert.equal(absent.pending_await, true);
      assert.equal(completed.pending_await, false);
      const asyncIteration = label === 'for-await';
      assert.equal(routes[0].close_and_return, asyncIteration, `${label}/O${opt}`);
      assert.equal(routes[0].normalized_close, asyncIteration, `${label}/O${opt}`);
      if (asyncIteration) {
        const output = abc.replace(/\.abc$/, '-source');
        const record = exportRecord(abc, output);
        assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
        const recovered = readFileSync(join(output, record.source), 'utf8');
        assert.match(recovered, /\bfor\s+await\s*\(/);
        assert.match(recovered, /\byield\s*\*/);
        const load = code => import('data:text/javascript,' + encodeURIComponent(code));
        const original = (await load(readFileSync(source, 'utf8'))).run;
        const emitted = (await load(recovered)).run;
        for (const action of ['return', 'throw', 'reject-return']) {
          for (const delegated of ['absent', 'done', 'continues', 'reject']) {
            for (const enclosing of ['absent', 'done', 'lookup', 'call', 'reject', 'primitive']) {
              assert.deepEqual(await traceEnclosed(emitted, action, delegated, enclosing),
                await traceEnclosed(original, action, delegated, enclosing),
                `${label}/O${opt}/${action}/${delegated}/${enclosing}`);
            }
          }
        }
        const [comparison] = routes[0].close_comparisons;
        assert.ok(comparison);
        const modified = readFileSync(abc);
        assert.ok([0x0f, 0x10].includes(modified[comparison])); // EQ/NOTEQ imm8, v8.
        modified[comparison] = 0x0a; // ADD2 imm8, v8 can invoke coercion hooks.
        const changed = abc.replace(/\.abc$/, '-effectful-comparison.abc');
        writePatched(changed, modified);
        const [refused] = inspectReturns(changed);
        assert.ok(refused);
        assert.equal(refused.normalized_close, false);
      }
      for (const [role, other] of [['without_method', 'completed_method'], ['completed_method', 'without_method']]) {
        const changed = abc.replace(/\.abc$/, `-${role}-foreign-payload.abc`);
        changePendingReturn(abc, changed, routes[0][role]);
        const [refused] = inspectReturns(changed);
        assert.ok(refused, `${label}/O${opt}/${role}`);
        assert.deepEqual(refused[role].uses, []);
        assert.deepEqual(refused[other].uses, routes[0][other].uses);
        assert.equal(refused.close_and_return, false);
        if (asyncIteration) {
          const tail = routes[0][role].tail;
          assert.ok(tail, `${label}/O${opt}/${role} ${JSON.stringify(routes[0][role])}`);
          assert.equal(tail.rejections, role === 'without_method' ? 4 : 1);
          for (const [name, changeFlag] of [['flag', true], ['result', false]]) {
            const changed = abc.replace(/\.abc$/, `-${role}-wrong-terminal-${name}.abc`);
            changeReturnTail(abc, changed, tail, changeFlag);
            const [refusedTail] = inspectReturns(changed);
            assert.ok(refusedTail, `${label}/O${opt}/${role}/${name}`);
            assert.equal(refusedTail.close_and_return, false);
            assert.equal(refusedTail[role].tail, null);
            assert.deepEqual(refusedTail[other].tail, routes[0][other].tail);
          }
        }
      }
      const changed = abc.replace(/\.abc$/, '-foreign-receiver.abc');
      changeReceiver(abc, changed);
      assert.deepEqual(inspectReturns(changed), []);
    }
  }
  for (const [label, body] of Object.entries(bodies)) {
    const code = `export async function* run(hooks, backup) { ${body} }`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const input = join(temporary, `${label}.js`);
    writeFileSync(input, code);
    for (const opt of [0, 1, 2]) {
      const output = join(temporary, `${label}-O${opt}`), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      const record = exportRecord(abc, output);
      assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
      assert.match(record.source, /\.ets$/);
      const source = join(output, record.source);
      const recovered = readFileSync(source, 'utf8');
      assert.match(recovered, /\byield\s*\*/);
      const {run} = await import('data:text/javascript,' + encodeURIComponent(recovered));
      for (const [action, close] of [['next'], ['throw'], ['return'], ['return', 'absent'],
        ...['absent', 'lookup', 'call', 'await', undefined].map(close => ['missing-throw', close])]) {
        assert.deepEqual(await trace(run, action, close), await trace(original, action, close),
          `${label}/O${opt}/${action}/${close}`);
      }
      if (label === 'discarded') {
        const changed = `${output}-foreign-receiver`;
        changeReceiver(abc, `${changed}.abc`);
        assert.equal(exportRecord(`${changed}.abc`, changed).source_status, 3);
      }
      if (label === 'caught' && opt === 2) {
        const changed = `${output}-foreign-catch-receiver`;
        changeCatchTransport(abc, `${changed}.abc`);
        const rejected = exportRecord(`${changed}.abc`, changed);
        assert.equal(rejected.source_status, 3);
        assert.ok(rejected.source_failure.causes.some(
          cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 8),
        JSON.stringify(rejected.source_failure));
      }
    }
  }
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
