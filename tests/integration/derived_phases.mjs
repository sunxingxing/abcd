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
};
function observe(subclass, makeArgs, scenario) {
  const [mode, superError, visitorError, customReceiver, getError, argError, callError] = scenario;
  const events = [];
  let receiver, visited;
  let once = true;
  const parentError = new Error('parent'), userError = new Error('visitor'), argumentError = new Error('argument');
  const getterError = new Error('getter'), methodError = new Error('method');
  function Alternate() {}
  class Base {
    constructor(value) {
      events.push(['super', value, new.target === Alternate]);
      if (superError && value !== 'fallback') throw parentError;
      receiver = customReceiver ? { supplied: true } : this;
      return receiver;
    }
  }
  const labels = new Map([[parentError,'parent'],[userError,'visitor'],[argumentError,'argument'],
    [getterError,'getter'],[methodError,'method']]);
  function visit(value) {
    events.push(['visit', value === receiver ? 'receiver' : labels.get(value)]);
    if (visitorError && once) {
      once = false;
      throw userError;
    }
    if (!labels.has(value)) visited = value;
  }
  const object = {
    get run() {
      events.push(['get']);
      if (getError) throw getterError;
      return function (argument) {
        events.push(['call', this === object, argument]);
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
function rewriteFrameCopy(input, operand) {
  // The pinned O0 constructor copies a1 (new.target) to unused v1.
  // Replace this occurrence with a write to a1 without resizing the code.
  const offset = 0x683;
  assert.deepEqual([...input.subarray(offset, offset + 2)], [0x44, 0x91]);
  const mutated = Buffer.from(input);
  mutated[offset + 1] = operand;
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
  execFileSync(cli, [input, output, '--value-source']);
  const { records } = JSON.parse(fs.readFileSync(path.join(output, 'manifest.json'), 'utf8'));
  return records.at(-1);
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
        for (let mask = 0; mask < 64; mask++) {
          const flags = Array.from({ length: 6 }, (_, i) => Boolean(mask & (1 << i)));
          const scenario = [mode, ...flags];
          assert.deepEqual(observe(emitted[name], args, scenario), observe(original[name], args, scenario),
            JSON.stringify({ fixture: fixture.path, name, scenario }));
          cases++;
        }
      }
    }
  }
  const fixture = manifest.fixtures.find(fixture => fixture.path.endsWith('-O0.abc'));
  assert.ok(fixture);
  const original = fs.readFileSync(new URL(fixture.path, root));
  const samePath = path.join(temporary, 'same-target.abc');
  fs.writeFileSync(samePath, rewriteFrameCopy(original, 0x99)); // mov a1, a1
  assert.equal(exportRecord(samePath, path.join(temporary, 'same-target')).source_complete, true);
  const changedPath = path.join(temporary, 'changed-target.abc');
  fs.writeFileSync(changedPath, rewriteFrameCopy(original, 0xb9)); // mov a1, a3
  const changed = exportRecord(changedPath, path.join(temporary, 'changed-target'));
  assert.equal(changed.source_complete, false);
  assert.deepEqual(changed.source_failure.causes, [
    { domain: 'abcd::source::DerivedProjectionError', value: 13 }, // kForwardingNewTarget
  ]);
} finally {
  fs.rmSync(temporary, { recursive: true, force: true });
}
console.log(JSON.stringify({ cases, frameMutations: 2 }));
