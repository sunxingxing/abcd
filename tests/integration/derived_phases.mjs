// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = new URL('../../', import.meta.url);
const fixtures = new URL('tests/fixtures/isa/derived_phases/manifest.json', root);
const manifest = JSON.parse(fs.readFileSync(fixtures, 'utf8'));
const cli = process.argv[2];
const scenarios = {
  ordinaryCatch: value => [value],
  zeroArgCatch: () => [],
  protectedRethrow: value => [value],
  protectedRetry: value => [value, 'fallback'],
  threeInitializers: (value, mode) => [mode, value],
  memberOrder: (value, mode, object, argument) => [value, object, argument],
  checkedReceiverArguments: (value, mode, object, argument) => [value, object, argument],
  capturedReceiver: (value, mode, object, argument) => [value, object, argument],
  capturedJoinedReceiver: (value, mode) => [mode === 1 ? value : mode],
  capturedNestedReceiver: value => [value],
};
function observe(subclass, makeArgs, scenario) {
  const [mode, superError, visitorError, customReceiver, getError, argError, callError, receiverReadError] = scenario;
  const events = [];
  let receiver, visited;
  let once = true;
  const parentError = new Error('parent'), userError = new Error('visitor'), argumentError = new Error('argument');
  const getterError = new Error('getter'), methodError = new Error('method');
  const receiverError = new Error('receiver read');
  function Alternate() {}
  class Base {
    constructor(value) {
      events.push(['super', value, new.target === Alternate]);
      if (superError && value !== 'fallback') throw parentError;
      receiver = customReceiver ? { supplied: true } : this;
      for (const property of ['arg', 'tail']) {
        Object.defineProperty(receiver, property, {
          get() {
            events.push(['receiver', property]);
            if (receiverReadError && property === (customReceiver ? 'arg' : 'tail')) throw receiverError;
            return property;
          },
        });
      }
      return receiver;
    }
  }
  const labels = new Map([[parentError,'parent'],[userError,'visitor'],[argumentError,'argument'],
    [getterError,'getter'],[methodError,'method'],[receiverError,'receiver read']]);
  function visit(value) {
    events.push(['visit', value === receiver ? 'receiver' : labels.get(value)]);
    if (visitorError && once) {
      once = false;
      throw userError;
    }
    if (typeof value === 'function') {
      let captured = value;
      while (typeof captured === 'function') captured = Reflect.apply(captured, {}, []);
      events.push(['capture', captured === receiver ? 'receiver' : captured]);
    }
    if (!labels.has(value)) visited = value;
  }
  const object = {
    get run() {
      events.push(['get']);
      if (getError) throw getterError;
      return function (...args) {
        events.push(['call', this === object, ...args]);
        if (callError) throw methodError;
      };
    }
  };
  function arg() {
    events.push(['arg']);
    if (argError) throw argumentError;
    return 'arg';
  }
  try {
    const result = Reflect.construct(subclass(Base, visit), makeArgs('value', mode, object, arg), Alternate);
    events.push(['return', result === receiver, visited === result, result.supplied === true]);
  } catch (e) {
    events.push(['throw', labels.get(e) ?? [e.constructor.name, e.message]]);
  }
  return events;
}
function rewriteInstruction(input, offset, instruction, replacement) {
  assert.deepEqual([...input.subarray(offset, offset + instruction.length)], instruction);
  assert.equal(replacement.length, instruction.length);
  const mutated = Buffer.from(input);
  mutated.set(replacement, offset);
  const adlerModulus = 65521;
  let low = 1;
  let high = 0;
  for (const byte of mutated.subarray(12)) {
    low = (low + byte) % adlerModulus;
    high = (high + low) % adlerModulus;
  }
  mutated.writeUInt32LE(high * 65536 + low, 8);
  return mutated;
}
function exportRecord(input, output) {
  execFileSync(cli, [input, output, '--value-source', '--workers', '8', '--debug-artifacts']);
  const { records } = JSON.parse(fs.readFileSync(path.join(output, 'manifest.json'), 'utf8'));
  return records.at(-1);
}
function observeExplicit(Derived, kind, baseMode, useMode) {
  const candidate = {
    object: {}, callable: () => {}, undefined: undefined, null: null,
    number: 0, string: 's', boolean: true, symbol: Symbol(), bigint: 7n,
  }[kind];
  const events = [];
  const baseResult = {};
  const exception = {};
  const oldBase = Object.getPrototypeOf(Derived);
  Object.setPrototypeOf(Derived, function () {
    events.push('base');
    if (baseMode === 'throw') throw exception;
    if (baseMode === 'replace') return baseResult;
  });
  try {
    const result = new Derived({
      get use() {
        events.push('get');
        if (useMode === 'getter-throws') throw exception;
        return value => {
          events.push(value === candidate ? 'candidate' : 'wrong argument');
          if (useMode === 'call-throws' || useMode === 'report-throws') throw exception;
        };
      },
      report(error) {
        events.push(error === exception ? 'caught original' : 'caught other');
        if (useMode === 'report-throws') throw exception;
      },
    }, candidate);
    return [events, result === candidate ? 'candidate' : result === baseResult ? 'base result'
      : result instanceof Derived ? 'receiver' : 'other'];
  } catch (error) {
    return [events, error === exception ? 'original throw' : error.name];
  } finally {
    Object.setPrototypeOf(Derived, oldBase);
  }
}
const temporary = fs.mkdtempSync(path.join(os.tmpdir(), 'abcd-derived-phases-'));
const digest = bytes => createHash('sha256').update(bytes).digest('hex');
let cases = 0;
try {
  for (const fixture of manifest.fixtures) {
    const input = fileURLToPath(new URL(fixture.path, root));
    const source = fs.readFileSync(new URL(fixture.source, root));
    assert.equal(digest(fs.readFileSync(input)), fixture.sha256);
    assert.equal(digest(source), fixture.source_sha256);
    const original = await import('data:text/javascript;base64,' + source.toString('base64'));
    const output = path.join(temporary, path.basename(input));
    const record = exportRecord(input, output);
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const emitted = await import(pathToFileURL(path.join(output, record.source)));
    for (const [name, args] of Object.entries(scenarios)) {
      assert.equal(emitted[name].length, original[name].length);
      for (const mode of [0, 1, 2]) {
        for (let mask = 0; mask < 128; mask++) {
          const flags = Array.from({ length: 7 }, (_, i) => Boolean(mask & (1 << i)));
          const scenario = [mode, ...flags];
          assert.deepEqual(observe(emitted[name], args, scenario), observe(original[name], args, scenario),
            JSON.stringify({ fixture: fixture.path, name, scenario }));
          cases++;
        }
      }
    }
  }
  // The pinned compiler currently emits identical bodies, including the
  // comparison registers and branch offsets used by the mutation probes.
  for (const key of ['explicit_result', 'loop_result', 'capture_store']) {
    const optimized = manifest[key + '_o1'];
    assert.deepEqual(fs.readFileSync(new URL(optimized.path, root)),
      fs.readFileSync(new URL(manifest[key].path, root)), key);
  }
  for (const fixture of [manifest.explicit_result, manifest.explicit_result_o1]) {
    const input = fileURLToPath(new URL(fixture.path, root));
    const source = fs.readFileSync(new URL(fixture.source, root));
    const bytes = fs.readFileSync(input);
    assert.equal(digest(bytes), fixture.sha256);
    assert.equal(digest(source), fixture.source_sha256);
    const original = await import('data:text/javascript;base64,' + source.toString('base64'));
    const output = path.join(temporary, path.basename(input));
    const record = exportRecord(input, output);
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const emitted = await import(pathToFileURL(path.join(output, record.source)));
    for (const kind of ['object', 'callable', 'undefined', 'null', 'number', 'string', 'boolean', 'symbol', 'bigint']) {
      for (const base of ['ordinary', 'replace', 'throw']) {
        for (const use of ['normal', 'getter-throws', 'call-throws', 'report-throws']) {
          assert.deepEqual(observeExplicit(emitted.Derived, kind, base, use),
            observeExplicit(original.Derived, kind, base, use), JSON.stringify({ kind, base, use }));
          ++cases;
        }
      }
    }
  }
  for (const fixture of [manifest.loop_result, manifest.loop_result_o1]) {
    const source = fs.readFileSync(new URL(fixture.source, root));
    const original = await import('data:text/javascript;base64,' + source.toString('base64'));
    const output = path.join(temporary, path.basename(fixture.path));
    const record = exportRecord(fileURLToPath(new URL(fixture.path, root)), output);
    const factories = [original.choose];
    if (record.source_complete) {
      factories.push((await import(pathToFileURL(path.join(output, record.source)))).choose);
    } else {
      // The original return protocol was proved. Its loop-carried expression
      // can still reach the independent expression-ownership obligation.
      assert.deepEqual(record.source_failure.causes, [
        { domain: 'abcd::source::FunctionTreeError', value: 1 },
        { domain: 'abcd::source::ExpressionError', value: 5 },
      ]);
    }
    class Parent { constructor(log) { log.receiver = this; } }
    const derivedClasses = factories.map(choose => choose(Parent));
    const objects = [{}, {}];
    for (const initial of [undefined, objects[0], 7]) {
      for (const sequence of [[], [undefined], [objects[1]], [7], [objects[1], undefined], [7, undefined]]) {
        for (const Derived of derivedClasses) {
          let n = 0;
          const previous = sequence.length > 1 ? sequence.at(-2) : initial;
          // In particular previous may be an object while the latest value is
          // undefined. Choosing that arm by the latest value returns the
          // receiver instead and makes this observable at the call boundary.
          const log = {
            more() { return n < sequence.length; },
            next() { return sequence[n++]; },
            observe(prior, current) {
              assert.equal(prior, previous);
              assert.equal(current, sequence.length ? sequence.at(-1) : initial);
            },
          };
          if (typeof previous === 'number') assert.throws(() => new Derived(log, initial), TypeError);
          else {
            const value = new Derived(log, initial);
            assert.equal(value, previous === undefined ? log.receiver : previous);
          }
          assert.equal(n, sequence.length);
        }
        ++cases;
      }
    }
  }
  for (const fixture of [manifest.explicit_result, manifest.loop_result, manifest.explicit_result_o1, manifest.loop_result_o1]) {
    const input = fileURLToPath(new URL(fixture.path, root));
    const bytes = fs.readFileSync(input);
    assert.equal(digest(bytes), fixture.sha256);
    assert.equal(digest(fs.readFileSync(new URL(fixture.source, root))), fixture.source_sha256);
    // Assert the pinned compiler's complete comparison and successor encoding.
    // The alternate register is the super receiver, or (in the loop) the
    // current iteration's value in place of its separately carried predecessor.
    const site = Buffer.from(fixture.undefined_test);
    const at = bytes.indexOf(site);
    assert.ok(at >= 0 && bytes.lastIndexOf(site) === at);
    for (const [label, offset, replacement, refusal] of [
      ['other-value', 3, fixture.alternate_register, 3],
      ['opposite-arm', 4, 0x51, 3], // JNEZ_IMM8 in place of JEQZ_IMM8
      // JMP_IMM8 makes the receiver guard unreachable. The live return
      // still lacks a defined-value proof and must fail operand checking.
      ['unconditional', 4, 0x4d, 3],
    ]) {
      const mutant = path.join(temporary, path.basename(input) + '-' + label + '.abc');
      fs.writeFileSync(mutant, rewriteInstruction(bytes, at + offset, [site[offset]], [replacement]));
      const refused = exportRecord(mutant, mutant + '-out');
      assert.equal(refused.source_complete, false, label);
      assert.deepEqual(refused.source_failure.causes,
        [{ domain: 'abcd::source::DerivedProjectionError', value: refusal }], label);
    }
  }
  const fixture = manifest.fixtures.find(fixture => fixture.path.endsWith('-O0.abc'));
  assert.ok(fixture);
  const original = fs.readFileSync(new URL(fixture.path, root));
  // The pinned O0 constructor copies a1 (new.target) to unused v1.
  const frameCopy = 0xa5b;
  const samePath = path.join(temporary, 'same-target.abc');
  fs.writeFileSync(samePath, rewriteInstruction(original, frameCopy, [0x44, 0x91], [0x44, 0x99]));
  assert.equal(exportRecord(samePath, path.join(temporary, 'same-target')).source_complete, true);
  const changedPath = path.join(temporary, 'changed-target.abc');
  fs.writeFileSync(changedPath, rewriteInstruction(original, frameCopy, [0x44, 0x91], [0x44, 0xb9]));
  const changed = exportRecord(changedPath, path.join(temporary, 'changed-target'));
  assert.equal(changed.source_complete, false);
  assert.deepEqual(changed.source_failure.causes, [
    { domain: 'abcd::source::DerivedProjectionError', value: 13 }, // kForwardingNewTarget
  ]);
  // A check after the getter now rejects an already-initialized receiver.
  // The same Reference corridor cannot absorb a real throwing guard.
  const guardPath = path.join(temporary, 'throwing-guard.abc');
  fs.writeFileSync(guardPath, rewriteInstruction(original, 0xd11, [0xfe, 0x07, 0x00], [0xfe, 0x07, 0x01]));
  const guard = exportRecord(guardPath, path.join(temporary, 'throwing-guard'));
  assert.equal(guard.source_complete, false);
  assert.deepEqual(guard.source_failure.causes, [
    { domain: 'abcd::source::DerivedProjectionError', value: 3 }, // kOperand
  ]);

  for (const store of [manifest.capture_store, manifest.capture_store_o1]) {
    const storeInput = fileURLToPath(new URL(store.path, root));
    const storeBytes = fs.readFileSync(storeInput);
    assert.equal(digest(storeBytes), store.sha256);
    assert.equal(digest(fs.readFileSync(new URL(store.source, root))), store.source_sha256);
    const originalStore = exportRecord(storeInput, path.join(temporary, path.basename(storeInput)));
    assert.equal(originalStore.source_complete, true, JSON.stringify(originalStore.source_failure));
    // The original writes the adjacent local after creating both closures.
    // Redirect that write to the captured receiver. Creation-time equality
    // alone would incorrectly discharge the child's guard.
    const overwritePath = path.join(temporary, path.basename(storeInput) + '-overwrite.abc');
    fs.writeFileSync(overwritePath, rewriteInstruction(storeBytes, 0x393, [0x3d, 0x00], [0x3d, 0x10]));
    const overwritten = exportRecord(overwritePath, overwritePath + '-out');
    assert.equal(overwritten.source_complete, false);
    assert.deepEqual(overwritten.source_failure.causes, [
      { domain: 'abcd::source::FunctionTreeError', value: 1 },
      { domain: 'abcd::source::ExpressionError', value: 4 },
    ]);
  }
} finally {
  fs.rmSync(temporary, { recursive: true, force: true });
}
console.log(JSON.stringify({ cases, bytecodeMutations: 17 }));
