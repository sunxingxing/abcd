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
  for (const [name, protectedCode] of Object.entries(variants)) {
    const code = `export async function run(hooks, flag) {
      let result = await hooks.before();
      try { ${protectedCode} }
      catch (error) {
        try { result = await hooks.handle(error); }
        catch (reason) { hooks.report(reason); }
      }
      return hooks.after(result);
    }`;
    const label = join(directory, `catch-await-${name}`);
    const input = `${label}.js`, abc = `${label}.abc`, assembly = `${label}.pa`;
    writeFileSync(input, code);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=2', `--output=${abc}`, input]);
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
    let low = 1, high = 0;
    for (const byte of bytes.subarray(12)) {
      low = (low + byte) % 65521;
      high = (high + low) % 65521;
    }
    bytes.writeUInt32LE(high * 65536 + low, 8);
    const changed = `${label}-wrong-rejection`;
    writeFileSync(`${changed}.abc`, bytes);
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
} finally {
  rmSync(directory, {recursive: true, force: true});
}
