// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, disassemble, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'async-generator-entry-'));
const sources = {
  empty: '',
  discarded: 'work();',
  'one-await': 'await work(0);',
  'two-awaits': 'await work(1); await work(2);',
};
const settlements = {
  caught: 'try { work(); } catch (error) { report(error); }',
  'caught-branch': 'try { if (work()) report(5); } catch (error) { report(error); }',
  finalizer: 'try { work(); } finally { report(5); }',
  'conditional-catch': 'if (work) { try { work(); } catch (error) { report(error); } }',
  'nested-finalizer': 'try { try { work(); } finally { report(5); } } catch (error) { report(error); }',
};

async function trace(run, request, failure) {
  const events = [];
  const error = {get then() { assert.fail('an exception reason must remain unassimilated'); }};
  const returned = {};
  const result = {then(resolve) { events.push('return payload'); resolve(returned); }};
  const ignored = {get then() { assert.fail('the first next input must remain ignored'); }};
  const iterator = run(value => {
    events.push(['call', value]);
    if (failure === 'call') throw error;
    return {get then() {
      events.push(['read then', value]);
      return (resolve, reject) => {
        events.push(['await', value]);
        if (failure === 'await') reject(error);
        else resolve({});
      };
    }};
  });
  assert.deepEqual(events, []);
  const pending = request === 'next' ? iterator.next(ignored)
    : request === 'return' ? iterator.return(result) : iterator.throw(error);
  const first = pending.then(value => {
    assert.ok(value.value === returned || value.value === undefined);
    return [value.done, value.value === returned ? 'exact returned value' : undefined];
  }, reason => {
    assert.equal(reason, error);
    return 'exact rejection';
  });
  const following = iterator.next();
  return {first: await first, following: await following, events};
}

function record(input, output) {
  execFileSync(structure, [input, output, '--value-source', '--debug-artifacts', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  return manifest.records.find(entry => entry.source_status !== 2);
}

const offset = line => Number.parseInt(line.match(/# offset:\s*0x([0-9a-f]+)/i)[1], 16);

function writePatched(bytes, output) {
  const modulus = 65521;
  let low = 1, high = 0;
  for (const value of bytes.subarray(12)) {
    low = (low + value) % modulus;
    high = (high + low) % modulus;
  }
  bytes.writeUInt32LE(high * 65536 + low, 8);
  writeFileSync(output, bytes);
}

function mutate(input, label, assembly, witness) {
  const lines = assembly.split('\n');
  const creation = lines.findIndex(line => /^\s*createasyncgeneratorobj\s/.test(line));
  assert.ok(creation >= 0);
  const relative = lines.slice(creation);
  const bytes = readFileSync(input);
  const nop = 0xd5, load = 0x60, move = 0x44, loadImmediate = 0x62;
  let check;
  if (witness === 'preparation') {
    const literal = relative.findIndex(line => /^\s*ldai\s/.test(line));
    const suspend = relative.findIndex(line => /^\s*suspendgenerator\s/.test(line));
    assert.ok(literal > 0 && literal + 1 < suspend);
    const begin = offset(relative[literal]), end = offset(relative[literal + 1]);
    assert.equal(bytes[begin], loadImmediate);
    assert.match(relative[literal + 1], /^\s*sta\s/);
    bytes.fill(nop, begin, end);
    check = 1; // The retained store reads the removed CREATE accumulator.
  } else {
    const mode = relative.findIndex(line => /^\s*getresumemode\s/.test(line));
    assert.ok(mode > 0 && /^\s*lda\s+a3\s/.test(relative[mode + 1]));
    assert.match(relative[mode + 2], /^\s*callarg/);
    const begin = offset(relative[mode + 1]);
    assert.equal(bytes[begin], load);
    bytes.set([move, 0x11], begin); // mov v1, v1 leaves mode in the accumulator for CALL.
    check = 8;
  }
  const corrupted = join(root, `${label}-${witness}.abc`);
  writePatched(bytes, corrupted);
  const rejected = record(corrupted, join(root, `${label}-${witness}`));
  assert.equal(rejected.source_status, 3);
  assert.ok(rejected.source_failure.causes.some(
    cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === check),
  JSON.stringify(rejected.source_failure));
}

async function settlementTrace(run, request, failure, choice) {
  const events = [];
  const errors = [{}, {}, {}];
  const describe = value => {
    const index = errors.indexOf(value);
    if (index >= 0) return `reason ${index}`;
    if (value instanceof TypeError) return 'TypeError';
    assert.equal(value, 5);
    return value;
  };
  const returned = {};
  const result = {then(resolve) { events.push('return value'); resolve(returned); }};
  const iterator = run(choice === null ? null : () => {
    events.push('work');
    if (failure === 'work') throw errors[0];
    return choice;
  }, value => {
    events.push(['report', describe(value)]);
    if (failure === 'report') throw errors[1];
  });
  assert.deepEqual(events, []);
  const initial = request === 'next' ? iterator.next()
    : request === 'return' ? iterator.return(result) : iterator.throw(errors[2]);
  const first = await initial.then(value => {
    assert.ok(value.value === returned || value.value === undefined);
    return [value.done, value.value === returned ? 'returned' : undefined];
  }, reason => {
    const description = describe(reason);
    assert.equal(typeof description, 'string');
    return [description];
  });
  return {first, next: await iterator.next(), events};
}

function checkStateWitnesses(input, assembly) {
  const lines = assembly.split('\n');
  const create = lines.findIndex(line => /^\s*createasyncgeneratorobj\s/.test(line));
  const copy = lines.slice(create).find(line => /^\s*mov v1, v0\s/.test(line));
  const sourceLoad = lines.slice(create).find(line => /^\s*lda a3\s/.test(line));
  assert.ok(create >= 0 && copy && sourceLoad);
  const raw = readFileSync(input);
  const [copyPc, loadPc] = [offset(copy), offset(sourceLoad)];
  const argument = raw[loadPc + 1];
  assert.ok(argument > 1 && argument < 16);
  assert.deepEqual([...raw.subarray(copyPc, copyPc + 2)], [0x44, 0x01]);
  assert.equal(raw[loadPc], 0x60);
  for (const [name, pc, value] of [
    ['mixed-catch-state', copyPc + 1, (argument << 4) | 1],
    ['retained-state-use', loadPc + 1, 1],
  ]) {
    const changed = Buffer.from(raw);
    changed[pc] = value;
    const variant = join(root, name + '.abc');
    writePatched(changed, variant);
    const rejected = record(variant, join(root, name));
    assert.equal(rejected.source_status, 3, JSON.stringify(rejected));
    assert.ok(rejected.source_failure.causes.some(
      cause => cause.domain.endsWith('GeneratorCompletionCheck')),
    JSON.stringify(rejected.source_failure));
  }
}

// The SDK assigns several coroutine roles to the same local in these O2
// bodies. Awaited source calls, yield payloads and injected requests must
// still keep their individual observables through each suspension.
const yieldBodies = {
  separate: `const first = yield await hooks.before();
    await hooks.middle(first);
    yield hooks.after();`,
  captured: `const value = await hooks.before();
    let latest = value;
    hooks.capture(() => latest);
    try { latest = yield hooks.first(value); }
    catch (error) { hooks.catch(error, latest); }
    yield hooks.last(latest);`,
  earlyAwait: 'if (hooks.stop()) return; await hooks.before();',
  earlyYield: `if (hooks.stop()) { const ignored = hooks.before(); return; }
    yield hooks.first();
    if (hooks.stop()) return;
    yield hooks.last();`,
  earlyProtected: `try { if (hooks.stop()) return; hooks.before(); }
    catch (error) { hooks.catch(error); }
    hooks.after();`,
  earlyProtectedMixed: `try { if (hooks.stop()) return; hooks.before(); }
    catch (error) { hooks.catch(error); }
    return void 0;`,
};

async function yieldTrace(run, action, failure, stopAt = 0) {
  const events = [];
  const markers = Object.fromEntries(['before', 'first', 'after', 'last', 'injected',
    'return', 'rejection', 'hook error', 'next'].map(name => [name, {}]));
  const names = new Map(Object.entries(markers).map(([name, value]) => [value, name]));
  const name = value => {
    if (value === undefined) return 'undefined';
    assert.ok(names.has(value));
    return names.get(value);
  };
  const thenable = (operation, value, error) => ({get then() {
    events.push(['get then', operation]);
    return (resolve, reject) => {
      events.push(['settle', operation]);
      if (error) reject(error);
      else resolve(value);
    };
  }});
  let captured;
  const hook = operation => (...values) => {
    events.push(['call', operation, values.map(name)]);
    return thenable(operation, markers[operation], operation === failure && markers['hook error']);
  };
  let decisions = 0;
  const iterator = run({before: hook('before'), middle: hook('middle'),
    after: hook('after'), first: hook('first'), last: hook('last'),
    stop() {
      events.push(['stop', ++decisions]);
      if (stopAt === -1) throw markers['hook error'];
      return decisions === stopAt;
    },
    capture(closure) { captured = closure; events.push(['capture', name(closure())]); },
    catch(reason, prior) { events.push(['catch', name(reason), name(prior), name(captured?.())]); },
  });
  const observe = request => request.then(({value, done}) => [done, name(value)],
    reason => [true, 'rejected', name(reason)]);
  const initial = iterator.next();
  initial.then(() => events.push(['initial settled']), () => events.push(['initial rejected']));
  queueMicrotask(() => events.push(['queued microtask']));
  const results = [await observe(initial)];
  if (!results[0][0]) {
    const request = action === 'next' ? iterator.next(markers.next) :
      action === 'throw' ? iterator.throw(markers.injected) :
      iterator.return(thenable('return', markers.return, action === 'reject-return' && markers.rejection));
    results.push(await observe(request));
  }
  if (!results.at(-1)[0]) results.push(await observe(iterator.next()));
  results.push(await observe(iterator.next()));
  return {events, results, captured: captured && name(captured())};
}

function rejectFalseDone(input, label, assembly) {
  const lines = assembly.split('\n');
  const state = lines.findIndex(line => /^\s*setgeneratorstate 0x2\s/.test(line));
  assert.ok(state >= 0 && /^\s*ldfalse\s/.test(lines[state + 1]));
  const bytes = readFileSync(input);
  const at = offset(lines[state + 1]);
  assert.equal(bytes[at], 0x03); // LDFALSE: a yielded value is not a terminal result.
  bytes[at] = 0x02; // LDTRUE: turns an observed yield into a completed settlement.
  const corrupted = join(root, `${label}-settles-done.abc`);
  writePatched(bytes, corrupted);
  const rejected = record(corrupted, join(root, `${label}-settles-done`));
  assert.equal(rejected.source_status, 3, JSON.stringify(rejected));
  assert.ok(rejected.source_failure.causes.some(
    cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 10),
  JSON.stringify(rejected.source_failure));
}

async function checkProtectedFinallyCompletion() {
  const source = join(root, 'protected-finally.js');
  writeFileSync(source, `export async function* run(hooks) {
    try { if (hooks.stop()) return; hooks.before(); }
    finally { hooks.cleanup(); }
    hooks.after();
  }`);
  for (const opt of [0, 1, 2]) {
    const output = join(root, `protected-finally-O${opt}`), abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
    const published = record(abc, output);
    assert.ok(published?.source_complete, JSON.stringify(published?.source_failure));
    const {run} = await import(pathToFileURL(join(output, published.source)));
    const earlyError = {}, handlerError = {};
    let cleanups = 0;
    const hooks = {
      stop: () => true,
      before() { assert.fail('early return reached the rest of the try'); },
      cleanup() { throw ++cleanups === 1 ? earlyError : handlerError; },
      after() { assert.fail('a failed cleanup reached the continuation'); },
    };
    // Ark places its first cleanup copy inside the protected region. A failure
    // reaches the exceptional cleanup and the second failure replaces it.
    await assert.rejects(run(hooks).next(), error => error === handlerError);
    assert.equal(cleanups, 2);
  }
}

async function checkAwaitedReturnCleanup() {
  const cleanups = {
    suspended: 'await hooks.before(); hooks.middle(); yield hooks.last(); hooks.middle();',
    suspendedValue: 'const value = await hooks.before(); hooks.middle(value); yield hooks.last(); hooks.middle(value);',
    single: 'await hooks.before();',
    retained: 'const value = await hooks.before(); hooks.middle(value);',
    loop: 'for (let iteration = 0; iteration < 2; iteration++) await hooks.before();',
  };
  for (const [name, cleanup] of Object.entries(cleanups)) {
    const source = `export async function* run(hooks) {
      try { yield hooks.first(); } finally { ${cleanup} }
      hooks.after();
    }`;
    const input = join(root, `await-cleanup-${name}.js`);
    writeFileSync(input, source);
    const original = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const opt of [0, 1, 2]) {
      const label = `await-cleanup-${name}-O${opt}`, output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${label} ${JSON.stringify(published?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      for (const action of ['next', 'throw', 'return', 'reject-return'])
        for (const failure of [undefined, 'first']) {
          assert.deepEqual(await yieldTrace(run, action, failure), await yieldTrace(original, action, failure),
            `${label}/${action}/${failure}`);
        }
      if (name === 'suspended' && opt === 0) {
        // Make the handler consume a private mode before it is overwritten.
        const assembly = abc + '.pa';
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        const lines = readFileSync(assembly, 'utf8').split(/\r?\n/);
        const call = lines.findIndex(line => /^\s*ldobjbyname .*"last"/.test(line));
        const mode = lines.findIndex((line, i) => i > call && /^\s*getresumemode\s/.test(line));
        const handler = lines.findLastIndex(line => /^handler_end_label_/.test(line));
        const read = lines.findIndex((line, i) => i > handler && /^\s*lda v/.test(line));
        assert.ok(call >= 0 && mode > call && handler > mode && read > handler);
        const bytes = readFileSync(abc);
        const source = offset(lines[mode + 1]), target = offset(lines[read]);
        assert.equal(bytes[source], 0x61);
        assert.equal(bytes[target], 0x60);
        bytes[target + 1] = bytes[source + 1];
        const bad = abc + '-read.abc';
        writePatched(bytes, bad);
        const rejected = record(bad, output + '-read');
        assert.equal(rejected.source_status, 3);
        assert.ok(rejected.source_failure.causes.some(
          cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 12));
      }
      if (name !== 'single') continue;

      const payload = {}, failure = {};
      let release, entered, count = 0;
      const ready = new Promise(resolve => { entered = resolve; });
      const wait = new Promise(resolve => { release = resolve; });
      const hooks = {
        first: () => payload,
        before() { ++count; entered(); return wait; },
        after() { assert.fail('an injected return must not resume the body'); },
      };
      const iterator = run(hooks);
      assert.deepEqual(await iterator.next(), {value: payload, done: false});
      let settled = false;
      const returning = iterator.return(payload).then(value => { settled = true; return value; });
      const queued = iterator.next();
      await ready;
      await Promise.resolve();
      assert.equal(settled, false);
      release();
      assert.deepEqual(await returning, {value: payload, done: true});
      assert.deepEqual(await queued, {value: undefined, done: true});
      assert.equal(count, 1);
      const rejecting = run({...hooks, before() { return ++count === 2 ? Promise.reject(failure) : undefined; }});
      await rejecting.next();
      await assert.rejects(rejecting.return(payload), error => error === failure);
      // Ark protects the first cleanup copy. Its rejected await enters the
      // exceptional cleanup copy before propagating the original rejection.
      assert.equal(count, 3);

      if (opt !== 2) continue;
      const assembly = `${output}.asm`;
      execFileSync(disassemble, ['--verbose', abc, assembly]);
      const lines = readFileSync(assembly, 'utf8').split(/\r?\n/);
      const awaits = lines.flatMap((line, at) => /^\s*asyncfunctionawaituncaught\s/.test(line) ? [at] : []);
      const compare = lines.findIndex((line, at) => at > awaits[0] && /^\s*eq\s/.test(line));
      assert.ok(compare > awaits[0] && compare < awaits[1]);
      assert.match(lines[compare + 1], /^\s*jeqz\s/);
      const alternate = readFileSync(abc);
      const condition = offset(lines[compare]), branch = offset(lines[compare + 1]);
      assert.equal(alternate[condition], 0x0f); // EQ Imm8/V8.
      const opposite = new Map([[0x4f, 0x51], [0x50, 0x9b], [0x9a, 0x9c]]);
      assert.ok(opposite.has(alternate[branch]));
      alternate[condition] = 0x10; // NOTEQ, with the complementary Boolean branch.
      alternate[branch] = opposite.get(alternate[branch]);
      const inline = `${output}-inline-reversed`;
      writePatched(alternate, `${inline}.abc`);
      const observed = record(`${inline}.abc`, inline);
      assert.ok(observed.source_complete, JSON.stringify(observed.source_failure));
      const recovered = (await import(pathToFileURL(join(inline, observed.source)))).run;
      for (const action of ['next', 'throw', 'return', 'reject-return'])
        for (const fault of [undefined, 'first'])
          assert.deepEqual(await yieldTrace(recovered, action, fault), await yieldTrace(original, action, fault));

      const mode = lines.findIndex((line, at) => at > awaits[1] && /^\s*getresumemode\s/.test(line));
      const resume = lines.findIndex((line, at) => at > awaits[1] && /^\s*resumegenerator\s/.test(line));
      const property = lines.findIndex((line, at) => at > mode && /\bldobjbyname\b.*"before"/.test(line));
      const call = lines.findIndex((line, at) => at > property && /^\s*callthis0\s/.test(line));
      assert.ok(resume >= 0 && mode > resume && property > mode && call > property);
      assert.match(lines[property - 1], /^\s*lda\s/);
      for (const [name, store, read, opcode, operand] of [
        ['mode', mode, property - 1, 0x60, 1],
        ['payload', resume, call, 0x2d, 2],
      ]) {
        const slot = Number(lines[store + 1].match(/^\s*sta v(\d+)\s/)[1]);
        const bytes = readFileSync(abc);
        const at = offset(lines[read]);
        assert.equal(bytes[at], opcode);
        bytes[at + operand] = slot;
        const changed = `${output}-observed-removed-${name}`;
        writePatched(bytes, `${changed}.abc`);
        const rejected = record(`${changed}.abc`, changed);
        assert.equal(rejected.source_status, 3, JSON.stringify(rejected));
        assert.ok(rejected.source_failure.causes.some(
          cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 8),
        JSON.stringify(rejected.source_failure));
      }
    }
  }
}

async function checkPendingReturnCopies() {
  const base = join(root, 'await-cleanup-pending-copies');
  const source = `${base}.js`, abc = `${base}.abc`, assembly = `${base}.asm`;
  writeFileSync(source, `export async function* run(hooks) {
    try { yield hooks.first(); } finally {
      const head = 41;
      await hooks.before();
      const tail = 42;
    }
    hooks.after();
  }`);
  const reference = (await import(`data:text/javascript,${encodeURIComponent(readFileSync(source, 'utf8'))}`)).run;
  let original;
  // O1 can eliminate the unused literals. Check the original behavior at
  // both levels, then use the O0 spill slots for the bytecode mutations.
  for (const level of [0, 1]) {
    const output = `${base}-O${level}`;
    const input = level === 0 ? abc : `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${input}`, source]);
    const baseline = record(input, output);
    assert.ok(baseline.source_complete, JSON.stringify(baseline.source_failure));
    const {run} = await import(pathToFileURL(join(output, baseline.source)));
    if (level === 0) original = run;
    for (const action of ['next', 'throw', 'return', 'reject-return']) {
      for (const failure of [undefined, 'first', 'before']) {
        const actual = await yieldTrace(run, action, failure);
        // An injected return runs the protected cleanup. Its rejection
        // reaches the exceptional copy in Ark, unlike a JS finally.
        if (action === 'return' && failure === 'before') {
          assert.equal(actual.events.filter(([event, op]) => event === 'call' && op === 'before').length, 2);
          assert.deepEqual(actual.results[1], [true, 'rejected', 'hook error']);
        } else {
          assert.deepEqual(actual, await yieldTrace(reference, action, failure));
        }
        if (level !== 0) assert.deepEqual(actual, await yieldTrace(original, action, failure));
      }
    }
  }
  execFileSync(disassemble, ['--verbose', abc, assembly]);
  const lines = readFileSync(assembly, 'utf8').split(/\r?\n/);
  const head = lines.findIndex(line => /^\s*ldai 0x29\s/.test(line));
  const tail = lines.findIndex(line => /^\s*ldai 0x2a\s/.test(line));
  assert.ok(head >= 0 && tail > head);
  const slot = line => Number(line.match(/^\s*(?:sta|lda) v(\d+)\s/)[1]);
  const spill = slot(lines[head + 1]), pending = slot(lines[tail + 2]);
  assert.ok(spill < 16 && pending < 16 && spill !== pending);
  const [headAt, tailAt] = [offset(lines[head]), offset(lines[tail])];
  assert.equal(offset(lines[head + 2]) - headAt, 7);
  assert.equal(offset(lines[tail + 2]) - tailAt, 7);
  const move = 0x44, load = 0x60, store = 0x61, truth = 0x02, nop = 0xd5;
  // Replace two unused initializers with a spill and reload around the await.
  // Reuse the original slot in between so that omitting either copy changes
  // the result. The two encodings have identical source-visible effects.
  for (const [name, save, restore] of [
    ['register', [move, (pending << 4) | spill, truth, store, pending, nop, nop],
      [move, (spill << 4) | pending, nop, nop, nop, nop, nop]],
    ['accumulator', [load, pending, store, spill, truth, store, pending],
      [load, spill, store, pending, nop, nop, nop]],
    ['overwritten', [load, pending, store, spill, truth, store, pending],
      [load, pending, store, pending, nop, nop, nop]],
  ]) {
    const bytes = readFileSync(abc), output = `${base}-${name}`;
    bytes.set(save, headAt);
    bytes.set(restore, tailAt);
    writePatched(bytes, `${output}.abc`);
    const recovered = record(`${output}.abc`, output);
    if (name === 'overwritten') {
      assert.equal(recovered.source_status, 3, JSON.stringify(recovered));
      assert.ok(recovered.source_failure.causes.some(
        cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 11),
      JSON.stringify(recovered.source_failure));
      continue;
    }
    assert.ok(recovered.source_complete, JSON.stringify(recovered.source_failure));
    const {run} = await import(pathToFileURL(join(output, recovered.source)));
    for (const action of ['next', 'throw', 'return', 'reject-return'])
      for (const failure of [undefined, 'first', 'before'])
        assert.deepEqual(await yieldTrace(run, action, failure), await yieldTrace(original, action, failure),
          `${name}/${action}/${failure}`);
  }
}

async function checkIteratorInReturnCleanup(localCount, optimization) {
  const label = `await-cleanup-iterator-${localCount}-O${optimization}`, input = join(root, `${label}.js`);
  const output = join(root, label), abc = `${output}.abc`;
  const locals = Array.from({length: localCount}, (_, i) => `value${i}`);
  const initialization = locals.map((name, i) => `const ${name} = hooks.value(${i});`).join('\n');
  const args = locals.join(', ');
  writeFileSync(input, `export async function* run(hooks) {
    ${initialization}
    try { yield hooks.first(); }
    finally {
      for await (const item of hooks.items(${args})) { if (hooks.select(item)) break; }
      ${locals.length ? `hooks.cleaned(${args});` : ''}
    }
    hooks.after(${args});
  }`);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    '--target-api-version=18', `--opt-level=${optimization}`, `--output=${abc}`, input]);
  const published = record(abc, output);
  assert.ok(published?.source_complete, JSON.stringify(published?.source_failure));
  const {run} = await import(pathToFileURL(join(output, published.source)));
  const item = {}, payload = {};
  const values = locals.map(() => ({}));
  const events = [];
  let closeStarted, releaseClose;
  const started = new Promise(resolve => { closeStarted = resolve; });
  const waiting = new Promise(resolve => { releaseClose = resolve; });
  const iterator = {
    async next() { events.push('next'); return {value: item, done: false}; },
    return() { events.push('close'); closeStarted(); return waiting; },
  };
  const generator = run({
    value: index => values[index],
    first: () => item,
    items(...arguments_) {
      assert.deepEqual(arguments_, values);
      assert.ok(arguments_.every((value, index) => value === values[index]));
      return {[Symbol.asyncIterator]() { events.push('open'); return iterator; }};
    },
    select(value) { assert.equal(value, item); events.push('select'); return true; },
    cleaned(...arguments_) {
      assert.equal(arguments_.length, values.length);
      assert.ok(arguments_.every((value, index) => value === values[index]));
      events.push('cleaned');
    },
    after() { assert.fail('pending return must exit after asynchronous iterator close'); },
  });
  assert.deepEqual(await generator.next(), {value: item, done: false});
  let settled = false;
  const returning = generator.return(payload).then(result => { settled = true; return result; });
  const next = generator.next();
  await Promise.race([started, returning.then(() => assert.fail('return skipped its iterator cleanup'))]);
  assert.deepEqual(events, ['open', 'next', 'select', 'close']);
  assert.equal(settled, false);
  releaseClose({done: true});
  assert.deepEqual(await returning, {value: payload, done: true});
  assert.deepEqual(await next, {value: undefined, done: true});
  assert.deepEqual(events, ['open', 'next', 'select', 'close', ...(localCount ? ['cleaned'] : [])]);
}

function rejectBareExitChanges(input, label, assembly) {
  const lines = assembly.split('\n').filter(line => /# offset:/.test(line));
  const complete = lines.findIndex(line => /^\s*setgeneratorstate 0x4\s/.test(line));
  assert.ok(complete >= 4 && /^\s*asyncgeneratorresolve\s/.test(lines[complete + 1]));
  const done = lines[complete - 3], save = lines[complete - 4];
  const branch = lines.slice(0, complete).findLast(line => /^\s*jnez\s/.test(line));
  assert.match(done, /^\s*ldtrue\s/);
  assert.match(save, /^\s*sta\s/);
  assert.ok(branch);
  const original = readFileSync(input);
  const branchPc = offset(branch), delta = offset(save) - branchPc;
  assert.equal(original[branchPc], 0x51); // JNEZ imm8.
  assert.ok(delta > 0 && delta < 128);
  for (const [name, at, value] of [
    ['return-interior-entry', branchPc + 1, delta],
    ['return-not-done', offset(done), 0x03], // LDFALSE.
  ]) {
    const bytes = Buffer.from(original);
    bytes[at] = value;
    const altered = join(root, `${label}-${name}.abc`);
    writePatched(bytes, altered);
    const rejected = record(altered, join(root, `${label}-${name}`));
    assert.equal(rejected.source_status, 3, JSON.stringify(rejected));
    assert.ok(rejected.source_failure.causes.some(cause =>
      cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 13),
    JSON.stringify(rejected.source_failure));
  }
}

async function checkProtectedAwaitEndpoint(optimization) {
  const source = `export async function* run(hooks, pick) {
    if (pick) hooks.extra();
    try { await hooks.before(); }
    catch (error) { hooks.catch(error); }
    hooks.after();
  }`;
  const label = `protected-await-endpoint-O${optimization}`;
  const src = join(root, label + '.js'), abc = join(root, label + '.abc');
  const output = join(root, label), assembly = join(root, label + '.asm');
  writeFileSync(src, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    '--target-api-version=18', `--opt-level=${optimization}`, `--output=${abc}`, src]);
  const published = record(abc, output);
  assert.ok(published?.source_complete, JSON.stringify(published?.source_failure));
  const original = await import('data:text/javascript,' + encodeURIComponent(source));
  const {run} = await import(pathToFileURL(join(output, published.source)));
  async function observe(producer, pick, rejected) {
    const events = [], reason = {};
    const result = await producer({extra() { events.push('extra'); },
      before() { events.push('before'); if (rejected) return Promise.reject(reason); },
      catch(error) { assert.equal(error, reason); events.push('caught'); },
      after() { events.push('after'); },
    }, pick).next();
    return {events, result};
  }
  for (const pick of [false, true])
    for (const rejected of [false, true])
      assert.deepEqual(await observe(run, pick, rejected), await observe(original.run, pick, rejected));

  execFileSync(disassemble, ['--verbose', abc, assembly]);
  const lines = readFileSync(assembly, 'utf8').split(/\r?\n/);
  const branch = lines.find(line => /^\s*jnez try_begin_label_\d+\s/.test(line));
  assert.ok(branch);
  const id = branch.match(/try_begin_label_(\d+)/)[1];
  const end = lines.indexOf(`try_end_label_${id}:`);
  assert.ok(end > 1 && /^\s*throw\s/.test(lines[end - 1]));
  const bytes = readFileSync(abc), from = offset(branch);
  assert.equal(bytes[from], 0x51); // JNEZ imm8, from outside the await's try.
  for (const [boundary, target] of [['interior', lines[end - 1]], ['continuation', lines[end + 1]]]) {
    const delta = offset(target) - from;
    assert.ok(delta > 0 && delta < 128);
    const mutant = Buffer.from(bytes);
    mutant[from + 1] = delta;
    const changed = join(root, `${label}-${boundary}.abc`);
    writePatched(mutant, changed);
    const rejected = record(changed, join(root, `${label}-${boundary}`));
    assert.equal(rejected.source_status, 3, JSON.stringify(rejected));
    assert.ok(rejected.source_failure.causes.some(
      cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 13),
    JSON.stringify(rejected.source_failure));
  }
}

async function checkSharedYieldContinuation() {
  const source = `export async function* run(hooks, pick) {
    let saved = hooks.initial();
    if (pick) saved = yield hooks.first();
    hooks.after(saved);
  }`;
  const label = 'shared-yield-continuation';
  const src = join(root, label + '.js');
  writeFileSync(src, source);
  for (const opt of [0, 1, 2]) {
    const output = join(root, `${label}-O${opt}`), abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, src]);
    const published = record(abc, output);
    assert.ok(published?.source_complete, JSON.stringify(published?.source_failure));
    const {run} = await import(pathToFileURL(join(output, published.source)));
    for (const useYield of [false, true]) {
      const initial = {}, payload = {}, injected = {}, events = [];
      const iterator = run({initial: () => initial, first: () => payload,
        after(value) { events.push(value); },
      }, useYield);
      const step = await iterator.next();
      if (useYield) {
        assert.equal(step.done, false);
        assert.equal(step.value, payload);
        assert.deepEqual(events, []);
        assert.deepEqual(await iterator.next(injected), {done: true, value: undefined});
      } else {
        assert.deepEqual(step, {done: true, value: undefined});
      }
      assert.equal(events.length, 1);
      assert.equal(events[0], useYield ? injected : initial);
    }
    if (opt !== 2) continue;
    const assembly = output + '.asm';
    execFileSync(disassemble, ['--verbose', abc, assembly]);
    const lines = readFileSync(assembly, 'utf8').split(/\r?\n/);
    const external = lines.find(line => /^\s*jnez jump_label_\d+\s/.test(line));
    assert.ok(external);
    const target = external.match(/jump_label_\d+/)[0];
    const end = lines.indexOf(`${target}:`);
    assert.ok(end > 1 && lines.some(line => new RegExp(`^\\s*jeqz ${target}\\s`).test(line)));
    assert.match(lines[end + 1], /^\s*lda\s/);
    assert.match(lines[end + 2], /^\s*ldobjbyname\s/);
    const bytes = readFileSync(abc), at = offset(lines[end + 1]);
    assert.equal(bytes[at], 0x60); // LDA v8, a known overwrite of the mode-test result.
    bytes.fill(0xd5, at, offset(lines[end + 2])); // Preserve the now-observed accumulator instead.
    const mutant = output + '-observed-mode.abc';
    writePatched(bytes, mutant);
    const refused = record(mutant, output + '-observed-mode');
    assert.equal(refused.source_status, 3, JSON.stringify(refused));
    assert.ok(refused.source_failure.causes.some(
      cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === 8),
    JSON.stringify(refused.source_failure));
  }
}

async function checkAsyncIteratorResumeReturn() {
  const bodies = {
    inside: `export async function* run(items, hook, tail) {
      for await (const item of items) {
        let count = hook(item);
        while (count > 0) { yield item; count -= 1; }
      }
      if (tail) yield tail;
    }`,
    outside: `export async function* run(items, hooks) {
      for await (const item of items) { hooks.visit(item); }
      yield hooks.after();
    }`,
    nested: `export async function* run(items, hooks) {
      for await (const item of items) { hooks.visit(async function*() { yield item; }); }
      yield hooks.after();
    }`,
    iterable: `export async function* run(initial, hooks) {
      for await (const item of (yield initial)) { hooks.visit(item); }
      yield hooks.after();
    }`,
  };
  for (const optimization of [1, 2]) for (const [name, body] of Object.entries(bodies)) {
    const label = `yield-${name}-async-iterator-O${optimization}`;
    const src = join(root, label + '.js'), output = join(root, label), abc = output + '.abc';
    writeFileSync(src, body);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', `--opt-level=${optimization}`, `--output=${abc}`, src]);
    const published = record(abc, output);
    assert.ok(published?.source_complete, JSON.stringify(published?.source_failure));
    if (name !== 'inside') {
      assert.match(published.source, /\.mjs$/);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      const item = {}, terminal = {}, events = [];
      const hooks = {visit(value) { events.push(value); }, after() { return terminal; }};
      const iterator = run(name === 'iterable' ? 'activation pending' : [item], hooks);
      if (name === 'iterable') {
        assert.deepEqual(await iterator.next(), {value: 'activation pending', done: false});
        assert.deepEqual(events, []);
      }
      const step = await iterator.next([item]);
      assert.equal(step.value, terminal);
      assert.equal(step.done, false);
      assert.equal(events.length, 1);
      const value = name === 'nested' ? (await events[0]().next()).value : events[0];
      assert.equal(value, item);
    } else {
      // Ark's direct RETURN path inside the async iterator bypasses close.
      // A standard ECMAScript for-await loop would add that observable action.
      assert.match(published.source, /\.ets$/);
      const recovered = join(output, published.source);
      assert.match(readFileSync(recovered, 'utf8'), /export \{ run as run \};/);
      for (const opt of [0, 1, 2]) {
        const compiled = `${output}-roundtrip-O${opt}.abc`;
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
          '--target-api-version=24', `--opt-level=${opt}`, `--output=${compiled}`, recovered]);
      }
    }
  }
}

async function observeIteratorResume(run, asyncIterator, select, action, fault, indexed) {
  const events = [];
  const yielded = {}, returned = {}, resumed = {}, payloadError = {}, closeError = {}, terminal = {};
  const identity = new Map([[yielded, 'yielded'], [returned, 'returned'], [resumed, 'resumed'],
    [payloadError, 'payload error'], [closeError, 'close error'], [terminal, 'terminal']]);
  const tag = value => identity.get(value) ?? (value instanceof Error ? value.name : value);
  const thenable = (name, value, reject) => ({get then() {
    events.push(['get then', name]);
    return (resolve, fail) => { events.push(['settle', name]); (reject ? fail : resolve)(value); };
  }});
  let count = 0;
  const iterator = {
    next() {
      assert.equal(this, iterator);
      const done = count++ >= (indexed ? 2 : 1);
      events.push(['next', done]);
      return {done, value: done ? undefined : yielded};
    },
    get return() {
      events.push('get return');
      if (fault === 'getter') throw closeError;
      if (fault === 'missing') return undefined;
      return function (...args) {
        assert.equal(this, iterator);
        events.push(['close', args.map(tag)]);
        if (fault === 'call') throw closeError;
        if (fault === 'primitive') return 1;
        if (asyncIterator) return thenable('close', fault === 'reject' ? closeError : {}, fault === 'reject');
        return {};
      };
    },
  };
  const protocol = asyncIterator ? Symbol.asyncIterator : Symbol.iterator;
  const items = {[protocol]() { events.push('acquire'); return iterator; }};
  const hooks = {
    read(value) { events.push(['read', tag(value)]); },
    fail(reason) { events.push(['catch', tag(reason)]); },
    done() { events.push('done'); return terminal; },
  };
  const generator = run(items, hooks, select);
  const observe = request => request.then(({value, done}) =>
    [done, Array.isArray(value) ? value.map(tag) : tag(value)], reason => ['error', tag(reason)]);
  const first = await observe(generator.next());
  if (first[0] !== false) return {first, events};
  const request = action === 'next' ? generator.next(resumed) : action === 'throw' ? generator.throw(payloadError) :
    generator.return(thenable('payload', action === 'reject' ? payloadError : returned, action === 'reject'));
  const queued = generator.next();
  return {first, resumed: await observe(request), queued: await observe(queued), events};
}

async function checkIteratorReturnPayload() {
  const cases = {
    indexed: 'let index = 0; for await (const item of items) { yield [index++, item]; }',
    sync: 'for (const item of items) { yield item; hooks.read(item); } return hooks.done();',
    async: 'for await (const item of items) { const value = yield item; hooks.read(value); if (select) break; } return hooks.done();',
    guarded: 'try { for await (const item of items) { if (select) yield item; } } catch (error) { hooks.fail(error); }',
  };
  for (const optimization of [1, 2]) for (const [name, body] of Object.entries(cases)) {
    const code = `export async function* run(items, hooks, select) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const label = `yield-iterator-payload-${name}-O${optimization}`, input = join(root, `${label}.js`);
    const output = join(root, label), abc = `${output}.abc`;
    writeFileSync(input, code);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    const published = record(abc, output);
    assert.ok(published?.source_complete, `${label} ${JSON.stringify(published?.source_failure)}`);
    const source = readFileSync(join(output, published.source), 'utf8');
    const {run} = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const select of [false, true])
      for (const action of ['next', 'throw', 'return', 'reject'])
        for (const fault of [undefined, 'missing', 'getter', 'call', 'primitive', 'reject']) {
          const args = [name !== 'sync', select, action, fault, name === 'indexed'];
          assert.deepEqual(await observeIteratorResume(run, ...args), await observeIteratorResume(original, ...args),
            `${label} ${select} ${action} ${fault}`);
        }
  }
}

function threadIteratorResume(input, assembly, output) {
  const lines = readFileSync(assembly, 'utf8').split(/\r?\n/);
  const branchIndex = lines.findIndex((line, i) => /^\s*jeqz try_end_label_\d+\s/.test(line) &&
    /^\s*throw\s/.test(lines[i + 6] ?? ''));
  assert.ok(branchIndex > 8);
  const label = lines[branchIndex].match(/\btry_end_label_\d+/)[0];
  const exit = lines.indexOf(`${label}:`);
  const jump = lines[exit + 1].match(/^\s*jmp (\w+)\s/);
  assert.ok(jump);
  const loop = lines.indexOf(`${jump[1]}:`);
  assert.ok(loop >= 0 && loop < branchIndex);
  const landing = offset(lines[loop + 1]);
  const branch = offset(lines[branchIndex]);
  const copies = lines.slice(branchIndex - 4, branchIndex).map(line => line.match(/^\s*mov v(\d+), v(\d+)\s/));
  assert.ok(copies.every(Boolean));
  const prefix = lines.slice(branchIndex - 10, branchIndex - 4);
  assert.ok(copies.every(copy => prefix.some(line => line.startsWith(copy[0]))));
  const start = offset(lines[branchIndex - 4]);
  assert.equal(branch - start, 8);
  const bytes = readFileSync(input);
  assert.deepEqual([...bytes.subarray(start, branch + 2).filter((_, i) => i % 2 === 0)],
    [0x44, 0x44, 0x44, 0x44, 0x4f]); // Four MOV V4/V4 and JEQZ IMM8.
  const [, destination, source] = copies[0].map(Number);
  // Elide the second redundant copy and use the wide encoding of the
  // first. The same-sized interval now accommodates a direct backedge.
  const code = Buffer.from([0x45, destination, source,
    bytes[start + 4], bytes[start + 5], bytes[start + 6], bytes[start + 7], 0x50, 0, 0]);
  code.writeInt16LE(landing - (start + 7), 8); // JEQZ IMM16 displacement is relative to its opcode.
  bytes.set(code, start);
  writePatched(bytes, output);
}

async function checkThreadedIteratorResume() {
  for (const optimization of [1, 2]) for (const asyncIterator of [false, true]) {
    const label = `yield-threaded-iterator-${asyncIterator ? 'async' : 'sync'}`;
    const code = `export async function* run(items, hooks, select) {
      for ${asyncIterator ? 'await ' : ''}(const item of items) { if (select) yield item; }
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(root, `${label}.js`), abc = join(root, `${label}.abc`);
    const assembly = `${abc}.asm`, edited = `${abc}.threaded.abc`, output = join(root, label + '-O' + optimization);
    writeFileSync(input, code);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(disassemble, ['--verbose', abc, assembly]);
    threadIteratorResume(abc, assembly, edited);
    const published = record(edited, output);
    assert.ok(published?.source_complete, `${label} ${JSON.stringify(published?.source_failure)}`);
    const source = readFileSync(join(output, published.source), 'utf8');
    const {run} = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const select of [false, true])
      for (const action of ['next', 'throw', 'return', 'reject'])
        for (const fault of [undefined, 'missing', 'getter', 'call', 'primitive', 'reject']) {
          const args = [asyncIterator, select, action, fault];
          assert.deepEqual(await observeIteratorResume(run, ...args), await observeIteratorResume(original, ...args),
            `${label} ${select} ${action} ${fault}`);
        }
  }
}

async function checkHoistedGeneratorClosures() {
  async function trace(run, stop, reject) {
    const values = [], effects = [];
    const failure = {};
    const observe = (tag, fail = false) => (change, read) => {
      effects.push([tag, read()]);
      if (fail) throw failure;
      values.push({change, read});
    };
    const first = run(3, observe('first', reject));
    const second = run(9, observe('second'));
    const ignored = run(0, observe('unstarted'));
    assert.deepEqual(effects, []);
    assert.deepEqual(await ignored.return('skipped'), {value: 'skipped', done: true});
    const next = async iterator => {
      try { return await iterator.next(); }
      catch (error) { assert.equal(error, failure); return 'observer error'; }
    };
    const steps = [await next(first), await next(second)];
    if (reject) {
      steps.push(await next(first));
    } else {
      assert.notEqual(values[0].read, values[1].read);
      assert.notEqual(values[0].change, values[1].change);
      effects.push([values[0].change(4), values[0].read(), values[1].read()]);
      steps.push(stop ? await first.return('closed') : await first.next(2));
    }
    steps.push(await second.next(-1));
    effects.push(values.map(({read}) => read()));
    return {steps, effects};
  }
  for (const asynchronous of [false, true]) {
    const name = asynchronous ? 'async-hoisted-closures' : 'sync-hoisted-closures';
    const code = `export ${asynchronous ? 'async ' : ''}function* run(value, observe) {
      function change(amount) { value += amount; return read(); }
      function read() { return value; }
      observe(change, read);
      const amount = yield read();
      yield change(amount);
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(root, `${name}.js`);
    writeFileSync(input, code);
    for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-O${opt}`), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${name}-O${opt} ${JSON.stringify(published?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      for (const [stop, reject] of [[false, false], [true, false], [false, true]])
        assert.deepEqual(await trace(run, stop, reject), await trace(original, stop, reject));
    }
  }
}

async function checkRecycledAwaitCleanupSlots() {
  const source = `export async function* run(input, report) {
    try { yield 1; } finally { report(await input); }
  }`;
  const input = join(root, 'recycled-await-cleanup.js');
  writeFileSync(input, source);
  const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
  async function observe(run, action, thenable) {
    const history = [];
    const token = {};
    const value = thenable ? {get then() {
      history.push('then getter');
      return resolve => { history.push('then call'); resolve(2); };
    }} : 2;
    const iterator = run(value, item => history.push(['report', item]));
    const first = await iterator.next();
    const request = iterator[action](token);
    const queued = iterator.next();
    let result;
    try {
      const {done, value} = await request;
      result = [done, value === token ? 'input token' : value];
    } catch (error) {
      assert.equal(error, token);
      result = 'input exception';
    }
    return {first, result, queued: await queued, history};
  }
  for (const opt of [0, 1, 2]) {
    const output = join(root, `recycled-await-cleanup-O${opt}`), abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    const published = record(abc, output);
    assert.ok(published?.source_complete, JSON.stringify(published?.source_failure));
    const {run} = await import(pathToFileURL(join(output, published.source)));
    for (const action of ['next', 'return', 'throw'])
      for (const thenable of [false, true])
        assert.deepEqual(await observe(run, action, thenable), await observe(original, action, thenable),
          `O${opt} ${action}, thenable ${thenable}`);
  }
}

let comparisons = 0;
try {
  await checkHoistedGeneratorClosures();
  await checkRecycledAwaitCleanupSlots();
  await checkThreadedIteratorResume();
  await checkIteratorReturnPayload();
  for (const [name, body] of Object.entries(sources)) {
    const code = `export async function* run(work) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const src = join(root, `${name}.js`);
    writeFileSync(src, code);
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, src]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${label} ${JSON.stringify(published?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      for (const request of ['next', 'return', 'throw'])
        for (const failure of [undefined, 'call', 'await']) {
          const expected = await trace(original.run, request, failure);
          assert.deepEqual(await trace(run, request, failure), expected, `${label} ${request} ${failure}`);
          ++comparisons;
        }
      if (opt === 2 && (name === 'two-awaits' || name === 'discarded')) {
        const assembly = `${output}.asm`;
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        mutate(abc, label, readFileSync(assembly, 'utf8'), name === 'two-awaits' ? 'preparation' : 'resume');
      }
    }
  }
  console.log(`${comparisons} O0/O1/O2 async generator entry traces and two erased accumulator witnesses`);
  let checkedSettlements = 0;
  for (const [name, body] of Object.entries(settlements)) {
    const code = `export async function* run(work, report) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const src = join(root, `${name}.js`);
    writeFileSync(src, code);
    for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, src]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${output} ${JSON.stringify(published?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      for (const request of ['next', 'return', 'throw'])
        for (const failure of [undefined, 'work', 'report'])
          for (const choice of [false, true, null]) {
            assert.deepEqual(await settlementTrace(run, request, failure, choice),
              await settlementTrace(original.run, request, failure, choice),
              `${name} O${opt} ${request} ${failure} ${choice}`);
            ++checkedSettlements;
          }
      if (opt === 2 && name === 'caught') {
        const assembly = `${output}.asm`;
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        checkStateWitnesses(abc, readFileSync(assembly, 'utf8'));
      }
    }
  }
  console.log(`${checkedSettlements} O0/O1/O2 async generator settlement traces and two retained-state witnesses`);
  let checkedYields = 0;
  for (const [name, body] of Object.entries(yieldBodies)) {
    const code = `export async function* run(hooks) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const src = join(root, `yield-${name}.js`);
    writeFileSync(src, code);
    for (const opt of name === 'captured' ? [1, 2] : [0, 1, 2]) {
      const label = `yield-${name}-O${opt}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, src]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${label} ${JSON.stringify(published?.source_failure)}`);
      const recovered = join(output, published.source);
      const text = readFileSync(recovered, 'utf8');
      if (name.startsWith('early')) assert.match(text, /\breturn;/);
      const mixed = name === 'earlyProtectedMixed';
      if (mixed) assert.match(text, /\breturn void 0;/);
      const {run} = await import(mixed ? 'data:text/javascript,' + encodeURIComponent(text) : pathToFileURL(recovered));
      const stops = name.startsWith('earlyProtected') ? [-1, 0, 1, 2] : name.startsWith('early') ? [0, 1, 2] : [0];
      for (const action of ['next', 'throw', 'return', 'reject-return'])
        for (const failure of [undefined, 'before', 'first', 'middle', 'after', 'last']) {
          for (const stopAt of stops) {
            assert.deepEqual(await yieldTrace(run, action, failure, stopAt),
              await yieldTrace(original.run, action, failure, stopAt), `${label} ${action} ${failure} ${stopAt}`);
            ++checkedYields;
          }
        }
      if (name === 'separate' && opt === 2) {
        const assembly = `${output}.asm`;
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        rejectFalseDone(abc, label, readFileSync(assembly, 'utf8'));
      }
      if (name === 'earlyYield' && opt === 0) {
        const assembly = `${output}.asm`;
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        rejectBareExitChanges(abc, label, readFileSync(assembly, 'utf8'));
      }
    }
  }
  console.log(`${checkedYields} O0/O1/O2 async generator yield traces and three settlement witnesses`);
  await checkProtectedFinallyCompletion();
  await checkAwaitedReturnCleanup();
  await checkPendingReturnCopies();
  for (const optimization of [1, 2]) {
    for (const localCount of [0, 2, 10, 19, 33]) await checkIteratorInReturnCleanup(localCount, optimization);
    await checkProtectedAwaitEndpoint(optimization);
    console.log(`O${optimization}: four protected await traces and two rejected external branch targets`);
  }
  await checkSharedYieldContinuation();
  console.log('four shared yield continuation traces and one rejected live mode result');
  await checkAsyncIteratorResumeReturn();
  console.log('ArkTS iterator-return round trips at O0/O2 and three portable yield paths');
} finally {
  rmSync(root, {recursive: true, force: true});
}
