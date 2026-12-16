// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, disassembler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'async-branch-relocation-'));
const branchAt = (assembly, width, delta) => assembly.split('\n').some(line => {
  const raw = line.match(/\bjmp\s+.*\[IMM(8|16)\].*\[(0x[\da-f]+(?: 0x[\da-f]+)+)\]/i);
  if (!raw || Number(raw[1]) !== width) return false;
  const [, low, high = 0] = raw[2].split(' ').map(Number);
  const encoded = low | (high << 8);
  return (encoded << (32 - width) >> (32 - width)) === delta;
});

function writeAbc(file, bytes) {
  let low = 1, high = 0;
  for (const byte of bytes.subarray(12)) {
    low = (low + byte) % 65521;
    high = (high + low) % 65521;
  }
  bytes.writeUInt32LE(high * 65536 + low, 8);
  writeFileSync(file, bytes);
}

async function trace(run, count, condition, failure) {
  const events = [];
  const error = new Error(failure);
  function call(label) {
    return () => {
      events.push(['call', label]);
      if (failure === 'call') throw error;
      return {get then() {
        events.push(['get then', label]);
        return (resolve, reject) => {
          events.push(['await', label]);
          if (failure === 'await') reject(error);
          else resolve(null);
        };
      }};
    };
  }
  try {
    await run(count, condition, call('first'), call('second'), (index, selected) => {
      events.push(['tap', index, selected]);
      if (failure === 'tap' && index === 1) throw error;
    });
    events.push('completed');
  } catch (reason) {
    assert.equal(reason, error);
    events.push('original rejection');
  }
  return events;
}

async function checkAwaitInDormantCatch() {
  const variants = {
    pure: 'result = false;',
    conditional: 'if (flag) result = false;',
    live: 'result = hooks.obtain(result);',
  };
  const observe = async (run, flag, fault) => {
    const events = [], failure = {}, handled = {}, token = {};
    const hooks = {
      before() { events.push('before'); return fault === 'before' ? Promise.reject(failure) : token; },
      obtain(value) {
        assert.equal(value, token);
        events.push('obtain');
        if (fault === 'obtain' || fault === 'handle') throw failure;
        return value;
      },
      handle(reason) {
        assert.equal(reason, failure);
        events.push('handle');
        return fault === 'handle' ? Promise.reject(handled) : true;
      },
      report(reason) { assert.equal(reason, handled); events.push('report'); },
      after(value) { events.push(value === token ? 'token' : value); return value; },
    };
    try {
      const result = await run(hooks, flag);
      return {events, result: result === token ? 'token' : result};
    } catch (reason) {
      assert.equal(reason, failure);
      return {events, rejected: true};
    }
  };
  for (const optimization of [1, 2]) for (const [name, protectedCode] of Object.entries(variants)) {
    const code = `export async function run(hooks, flag) {
      let result = await hooks.before();
      try { ${protectedCode} }
      catch (error) {
        try { result = await hooks.handle(error); }
        catch (reason) { hooks.report(reason); }
      }
      return hooks.after(result);
    }`;
    const label = join(directory, `catch-await-${name}-O${optimization}`);
    const input = `${label}.js`, abc = `${label}.abc`, assembly = `${label}.pa`;
    writeFileSync(input, code);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(disassembler, ['--verbose', abc, assembly]);
    const lines = readFileSync(assembly, 'utf8').split('\n');
    const awaits = lines.flatMap((line, at) => /^\s*asyncfunctionawaituncaught\s/.test(line) ? [at] : []);
    assert.equal(awaits.length, 2);
    const mode = lines.findIndex((line, at) => at > awaits[1] && /^\s*getresumemode\s/.test(line));
    const rejection = lines.findIndex((line, at) => at > mode && /^\s*throw\s/.test(line));
    assert.ok(mode > awaits[1] && rejection > mode);
    const slot = Number(lines[mode + 1].match(/^\s*sta v(\d+)\s/)[1]);
    const load = lines[rejection - 1];
    assert.match(load, /^\s*lda\s/);
    const pc = Number.parseInt(load.match(/# offset:\s*0x([\da-f]+)/i)[1], 16);
    const bytes = readFileSync(abc);
    assert.equal(bytes[pc], 0x60);
    assert.notEqual(bytes[pc + 1], slot);
    // On a live path, THROW must still use the rejected value. Change it
    // to the resume mode without changing layout or exception metadata.
    bytes[pc + 1] = slot;
    const changed = `${label}-wrong-rejection`;
    writeAbc(`${changed}.abc`, bytes);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const exportRecord = (abc, output) => {
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      return JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(entry => entry.source_status !== 2);
    };
    const patched = exportRecord(`${changed}.abc`, changed);
    if (name === 'live') {
      assert.equal(patched.source_status, 3, JSON.stringify(patched));
      assert.ok(patched.source_failure.causes.some(
        cause => cause.domain.endsWith('AsyncCompletionCheck') && cause.value === 19));
    }
    const output = name === 'live' ? label : changed;
    const restored = name === 'live' ? exportRecord(abc, label) : patched;
    assert.ok(restored.source_complete, JSON.stringify(restored.source_failure));
    const {run} = await import(pathToFileURL(join(output, restored.source)));
    for (const flag of [false, true]) for (const fault of [undefined, 'before', 'obtain', 'handle'])
      assert.deepEqual(await observe(run, flag, fault), await observe(original, flag, fault),
        `${name}/${flag}/${fault}`);
  }
}

async function checkObservedComparison() {
  const input = join(directory, 'compare.js');
  writeFileSync(input, 'export async function run(value) { return await value; }');
  for (const level of [0, 1, 2]) {
    const abc = join(directory, `compare-O${level}.abc`);
    const asm = abc + '.pa';
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(disassembler, ['--verbose', abc, asm]);
    const lines = readFileSync(asm, 'utf8').split('\n');
    const awaitAt = lines.findIndex(line => /^\s*asyncfunctionawaituncaught\s/.test(line));
    const testAt = lines.findIndex((line, at) => at > awaitAt && /^\s*eq\s/.test(line));
    const target = lines[testAt + 1].match(/^\s*jeqz (\S+)/)[1];
    const fulfilled = lines.findIndex(line => line.trim() === target + ':') + 1;
    assert.match(lines[fulfilled], /^\s*lda\s/);
    const pc = line => Number.parseInt(line.match(/# offset:\s*0x([\da-f]+)/i)[1], 16);
    const [comparison, branch, load] = [lines[testAt], lines[testAt + 1], lines[fulfilled]].map(pc);
    for (const negated of [false, true]) {
      const bytes = readFileSync(abc);
      assert.deepEqual([bytes[comparison], bytes[branch], bytes[load]], [0x0f, 0x4f, 0x60]);
      // Consume the Boolean at the original fulfilled entry. The rejected
      // edge still reloads and throws the input rejection. Flipping both EQ
      // and its branch polarity preserves control while changing that Boolean.
      bytes.fill(0xd5, load, load + 2);
      if (negated) { bytes[comparison] = 0x10; bytes[branch] = 0x51; }
      const output = join(directory, `observed-O${level}-${negated}`);
      writeAbc(output + '.abc', bytes);
      execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
      const row = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(entry => entry.source_status !== 2);
      assert.ok(row?.source_complete, JSON.stringify(row?.source_failure));
      const {run} = await import(pathToFileURL(join(output, row.source)));
      const effects = [];
      assert.equal(await run({then(resolve) { effects.push('fulfilled'); resolve(9); }}), negated);
      const reason = {};
      await assert.rejects(run({then(_resolve, reject) { effects.push('rejected'); reject(reason); }}),
        error => error === reason);
      assert.deepEqual(effects, ['fulfilled', 'rejected']);
    }
  }
}

async function checkAwaitAfterProtectedAssignments() {
  const source = `export async function run(call, recover, flag) {
    let first = 1, second = 0;
    try {
      if (flag) second = await call(first);
      else second = await recover(first);
      first = second;
      second = 0;
    } catch (error) {
      second = await recover(error);
    }
    return [first, second];
  }`;
  const input = join(directory, 'await-protected-assignments.js');
  writeFileSync(input, source);
  const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
  async function observe(run, flag, failure, rejectRecovery) {
    const effects = [];
    const reason = new Error('initial failure');
    const recoveryFailure = new Error('recovery failure');
    const marker = {};
    const consult = label => {
      effects.push(label);
      if (failure === 'throw') throw reason;
      return {
        then(resolve, reject) {
          effects.push('first await');
          if (failure === 'reject') reject(reason);
          else resolve(marker);
        },
      };
    };
    const call = value => {
      assert.equal(value, 1);
      return consult('call');
    };
    const recover = value => {
      if (value === 1) return consult('alternate');
      assert.equal(value, reason);
      effects.push('recover');
      return {
        then(resolve, reject) {
          effects.push('catch await');
          if (rejectRecovery) reject(recoveryFailure);
          else resolve(marker);
        },
      };
    };
    if (rejectRecovery) {
      await assert.rejects(run(call, recover, flag), error => error === recoveryFailure);
    } else {
      const [first, second] = await run(call, recover, flag);
      assert.equal(first, failure ? 1 : marker);
      assert.equal(second, failure ? marker : 0);
    }
    return effects;
  }
  for (const level of [0, 1, 2]) {
    const output = join(directory, `await-protected-assignments-O${level}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    const {run} = await import(pathToFileURL(join(output, record.source)));
    for (const flag of [false, true]) for (const [failure, rejectRecovery] of [
      [undefined, false], ['throw', false], ['reject', false],
      ['throw', true], ['reject', true],
    ]) {
      assert.deepEqual(await observe(run, flag, failure, rejectRecovery),
        await observe(original, flag, failure, rejectRecovery));
    }
  }
}

try {
  const cases = [
    [7, 2, 8, -121],
    [8, 0],
    [8, 2, 8, -127],
    [9, 2, 16, -133],
  ];
  for (const [taps, level, width, delta] of cases) {
    const name = `taps${taps}-O${level}`;
    const file = join(directory, name + '.mjs');
    const abc = join(directory, name + '.abc');
    const pa = join(directory, name + '.pa');
    const output = join(directory, name);
    const source = `export async function run(n, cond, first, second, tap) {
      for (let i = 0; i < n; ++i) {
        ${'tap(i, cond);\n'.repeat(taps)}
        if (cond) await first();
        else await second();
      }
    }`;
    writeFileSync(file, source);
    const js = join(directory, name + '.js');
    writeFileSync(js, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${level}`,
      `--output=${abc}`, js]);
    if (width) {
      execFileSync(disassembler, ['--verbose', abc, pa]);
      assert.ok(branchAt(readFileSync(pa, 'utf8'), width, delta), name);
    }
    execFileSync(engine, [abc, output, '--workers', '8', '--value-source', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(entry => entry.source_status !== 2);
    assert.equal(record?.source_complete, true, `${name}: ${JSON.stringify(record)}`);
    const {run: original} = await import(pathToFileURL(file));
    const {run: restored} = await import(pathToFileURL(join(output, record.source)));
    for (const [count, condition, failure] of [
      [0, true], [1, true], [3, false], [3, true], [2, false, 'call'],
      [2, true, 'await'], [2, true, 'tap'],
    ]) {
      assert.deepEqual(await trace(restored, count, condition, failure),
        await trace(original, count, condition, failure), name);
    }
  }
  await checkAwaitInDormantCatch();
  await checkObservedComparison();
  await checkAwaitAfterProtectedAssignments();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
