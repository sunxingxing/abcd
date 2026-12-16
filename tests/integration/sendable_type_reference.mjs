// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// A Sendable class field typed with a local class name, such as a static field
// of the class's own type, is stored as the field type mask TYPE_REF (8): the
// class literal keeps the storage mask, not the type's name. The recovered
// ArkTS spells such a field `ESObject`, and the pinned compiler maps
// `ESObject`, with the same primitive union members, to the same mask.
//
// usage: node sendable_type_reference.mjs ABC_STRUCTURE ES2ABC FIXTURE_ABC PROBE
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, writeFileSync, rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {pathToFileURL} from 'node:url';

const [structure, compiler, input, probe] = process.argv.slice(2);
const dir = mkdtempSync(join(tmpdir(), 'abcd-sendable-type-reference-'));
const run = (exe, args) => {
  const result = spawnSync(exe, args, {encoding: 'utf8', timeout: 120000, maxBuffer: 16 * 1024 * 1024});
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  return result.stdout;
};
// The field declarations are storage-only descriptions. Node runs the class as
// ordinary JS; the shared heap and the field type checks are the VM's.
const erase = text => text
  .replace(/^\s*"use (?:shared|sendable)";\s*$/gm, '')
  .replace(/^declare namespace [\w$]+ \{ .* \}\n/gm, '')
  .replace(/^(\s*(?:static )?\w+)\s*:\s*[\w$.]+(?:\s*\|\s*\w+)*(\s*=[^;]*)?;/gm, '$1$2;');
try {
  const out = join(dir, 'out');
  run(structure, [input, out, '--debug-artifacts']);
  const record = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records
    .find(item => item.source_status !== 2);
  assert.equal(record.source_complete, true, JSON.stringify(record));
  assert.equal(record.source_language, 'arkts');
  assert.match(record.source, /\.ets$/);
  const text = readFileSync(join(out, record.source), 'utf8');
  assert.match(text, /"use shared";/);
  // Both placements: the instance field and the static one.
  assert.match(text, /^\s*tail: ESObject;/m);
  assert.match(text, /^\s*static head: ESObject;/m);
  assert.match(text, /^\s*weight: number;/m);
  assert.doesNotMatch(text, /\bChain\s*;/);

  // The spelling must recompile to the same storage: masks, placements, members.
  const emitted = join(dir, 'emitted.ets');
  const recompiled = join(dir, 'recompiled.abc');
  writeFileSync(emitted, text);
  for (const level of [0, 1]) {
    run(compiler, ['--module', '--merge-abc', '--extension=ts', `--opt-level=${level}`, '--record-name=chain',
      `--output=${recompiled}`, emitted]);
    assert.deepEqual(JSON.parse(run(probe, [recompiled])), JSON.parse(run(probe, [input])));
  }

  const module = join(dir, 'chain.mjs');
  writeFileSync(module, erase(text));
  const {Chain} = await import(pathToFileURL(module));
  assert.equal(Chain.name, 'Chain');
  assert.equal(Chain.length, 0);
  const head = Chain.start();
  const next = new Chain();
  assert.equal(head.link(next), next);
  // [the static field keeps the class's own instance, the instance field its
  //  argument, the declared initializer ran once per instance, no static
  //  initializer ran twice]
  assert.deepEqual([head === Chain.head, head.tail === next, head.weight, next.weight, next.tail],
    [true, true, 1, 1, undefined]);

  // A real import can shadow ESObject. A fresh type-only alias must preserve
  // the field masks and leave the original import and its value use intact.
  const shadowed = join(dir, 'shadowed.ts');
  const shadowedAbc = join(dir, 'shadowed.abc');
  writeFileSync(shadowed, `
"use shared";
import { ArkTSUtils as ESObject, ArkTSUtils as ArkStorage0 } from '@ohos:arkts.utils';
export class Chain<T> {
  static head: Chain | undefined;
  tail: Chain | null;
  value: T;
  constructor() { "use sendable"; }
  link(next: Chain) { this.tail = next; return next; }
  static start() { Chain.head = new Chain(); return Chain.head; }
}
export function peek() { return [ESObject, ArkStorage0]; }
`);
  for (const level of [0, 1]) {
    const shadowedOut = join(dir, 'shadowed-' + level);
    const compileShadowed = (file, output) =>
      run(compiler, ['--module', '--merge-abc', '--extension=ts', `--opt-level=${level}`,
        '--record-name=shadowed', `--output=${output}`, file]);
    compileShadowed(shadowed, shadowedAbc);
    run(structure, [shadowedAbc, shadowedOut, '--debug-artifacts']);
    const shadowedRecord = JSON.parse(readFileSync(join(shadowedOut, 'manifest.json'), 'utf8')).records
      .find(item => item.source_status !== 2);
    assert.equal(shadowedRecord.source_complete, true, JSON.stringify(shadowedRecord));
    assert.equal(shadowedRecord.source_language, 'arkts');
    const shadowedText = readFileSync(join(shadowedOut, shadowedRecord.source), 'utf8');
    writeFileSync(emitted, shadowedText);
    compileShadowed(emitted, recompiled);
    assert.deepEqual(JSON.parse(run(probe, [recompiled])), JSON.parse(run(probe, [shadowedAbc])));
    assert.match(shadowedText, /original annotation is unavailable/);
    const alias = /^type (ArkStorage\d+) = unknown;$/m.exec(shadowedText)?.[1];
    assert.ok(alias && alias !== 'ArkStorage0', shadowedText);
    assert.ok(shadowedText.includes(`static head: ${alias} | undefined;`), shadowedText);
    assert.ok(shadowedText.includes(`tail: ${alias} | null;`), shadowedText);
    const storageNamespace = /^declare namespace (ArkStorage\d+) \{/m.exec(shadowedText)?.[1];
    assert.ok(storageNamespace && storageNamespace !== 'ArkStorage0' && storageNamespace !== alias,
      shadowedText);
    assert.ok(shadowedText.includes(`value: ${storageNamespace}.Generic;`), shadowedText);
    assert.match(shadowedText, /ArkTSUtils as ESObject\b/);
    assert.match(shadowedText, /return \[ESObject, ArkStorage0\];/);
  }

  // Exercise the initialized receiver at both optimization levels. The
  // different-slot case must preserve the read of Other in its TDZ.
  const cases = [
    ['class-read', `class Chain {
  static head: Chain | undefined = Chain.head;
  constructor() { "use sendable"; }
}
export function marker() { return 1; }
`],
    ['shared-receiver', `"use shared";
export class Chain {
  static head: Chain | undefined = new Chain();
  constructor() { "use sendable"; }
}
`],
    ['different-slot', `"use shared";
export class Chain {
  static head: Chain | undefined = new Chain();
  static other: number = Other.tail;
  constructor() { "use sendable"; }
}
class Other {
  static tail: number = 3;
  constructor() { "use sendable"; }
}
`],
  ];
  for (const opt of [0, 1, 2]) {
    for (const [name, source] of cases) {
      const label = `${name}-O${opt}`;
      const file = join(dir, `${label}.ts`);
      const abc = join(dir, `${label}.abc`);
      const output = join(dir, label);
      const compile = (input, target) =>
        run(compiler, ['--module', '--merge-abc', '--extension=ts', `--opt-level=${opt}`,
          `--record-name=${name}`, `--output=${target}`, input]);
      writeFileSync(file, source);
      compile(file, abc);
      run(structure, [abc, output, '--debug-artifacts', '--workers', '1']);
      const result = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(item => item.source_status !== 2);
      assert.equal(result.source_complete, true, JSON.stringify(result));
      assert.equal(result.source_language, 'arkts');
      const recovered = readFileSync(join(output, result.source), 'utf8');
      assert.match(recovered, name === 'class-read' ? /= this\.head;/ : /= new this\(\);/);
      writeFileSync(emitted, recovered);
      compile(emitted, recompiled);
      const [{sendable_environments: afterEnvironments, ...after}] = JSON.parse(run(probe, [recompiled]));
      const [{sendable_environments: beforeEnvironments, ...before}] = JSON.parse(run(probe, [abc]));
      // The different-slot read retains a Sendable environment. The other
      // fixtures can drop it after recovery of the native static receiver.
      assert.equal(beforeEnvironments, 1);
      assert.equal(afterEnvironments, name === 'different-slot' ? 1 : 0);
      assert.deepEqual(after, before);
      if (name === 'different-slot') {
        assert.match(recovered, /static other: number = Other\.tail;/);
        for (const [kind, body] of [['original', source], ['recovered', recovered]]) {
          const js = join(dir, `${label}-${kind}.mjs`);
          writeFileSync(js, erase(body));
          await assert.rejects(import(pathToFileURL(js)), {
            name: 'ReferenceError',
            message: /Cannot access 'Other' before initialization/,
          });
        }
      } else if (name === 'shared-receiver') {
        for (const [kind, body] of [['original', source], ['recovered', recovered]]) {
          const js = join(dir, `${label}-${kind}.mjs`);
          writeFileSync(js, erase(body));
          const {Chain} = await import(pathToFileURL(js));
          assert.equal(Chain.head.constructor, Chain);
          assert.ok(Chain.head instanceof Chain);
        }
      }
    }
  }

  // Qualified names, module types and imports all produce the same GENERIC
  // storage bit. A static own definition must keep its initializer and may
  // share a key with a separate, import-backed instance field.
  writeFileSync(join(dir, 'asset.mjs'), 'export class Asset {}\n');
  const staticGenerics = [
    ['qualified-static', `declare namespace Model { type Stored = unknown; }
export const log = [];
export class Slots {
  static first: Model.Stored | number = log.push("first");
  static second: Model.Stored | string = String(log.push("second"));
  static absent: Model.Stored | undefined = undefined;
  constructor() { "use sendable"; }
}
`, ({Slots, log}) => [Slots.first, Slots.second,
      Object.getOwnPropertyDescriptor(Slots, 'absent'), log]],
    ['module-static', `export class Stored { constructor() { "use sendable"; } }
export class Slots {
  static value: Stored = new Stored();
  constructor() { "use sendable"; }
}
`, ({Slots, Stored}) => [Slots.value instanceof Stored, new Slots().value, Object.hasOwn(Slots, 'value')]],
    ['imported-static', `import { Asset } from './asset.mjs';
export class Slots {
  static value: Asset | null = null;
  value: Asset;
  constructor() { "use sendable"; this.value = new Asset(); }
}
`, ({Slots}) => [Slots.value, new Slots().value.constructor.name,
      Object.hasOwn(Slots, 'value'), Object.hasOwn(new Slots(), 'value')]],
  ];
  for (const opt of [0, 1, 2]) {
    for (const [name, source, observe] of staticGenerics) {
      const label = `${name}-O${opt}`;
      const file = join(dir, `${label}.ts`);
      const abc = join(dir, `${label}.abc`);
      const output = join(dir, label);
      const compile = (input, target) =>
        run(compiler, ['--module', '--merge-abc', '--extension=ts', `--opt-level=${opt}`,
          `--record-name=${name}`, `--output=${target}`, input]);
      writeFileSync(file, source);
      compile(file, abc);
      run(structure, [abc, output, '--debug-artifacts', '--workers', '1']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      const recovered = readFileSync(join(output, record.source), 'utf8');
      const storage = /^declare namespace (ArkStorage\d+) \{/m.exec(recovered)?.[1];
      assert.ok(storage, recovered);
      assert.match(recovered, /original annotation is unavailable/);
      assert.ok(recovered.includes(`: ${storage}.Generic`), recovered);
      if (name === 'imported-static') {
        assert.ok(recovered.includes(`static value: ${storage}.Generic | null = null;`), recovered);
        assert.match(recovered, /^\s+value: Asset;/m);
      }
      writeFileSync(emitted, recovered);
      compile(emitted, recompiled);
      assert.deepEqual(JSON.parse(run(probe, [recompiled])), JSON.parse(run(probe, [abc])));
      const outcomes = [];
      for (const [kind, body] of [['original', source], ['recovered', recovered]]) {
        const js = join(dir, `${label}-${kind}.mjs`);
        writeFileSync(js, erase(body));
        outcomes.push(observe(await import(pathToFileURL(js))));
      }
      assert.deepEqual(outcomes[1], outcomes[0], label);
    }
    const mixed = join(dir, `mixed-static-O${opt}.ts`);
    const mixedAbc = join(dir, `mixed-static-O${opt}.abc`);
    const rejected = join(dir, `mixed-static-O${opt}`);
    writeFileSync(mixed, `declare namespace Model { type Stored = unknown; }
export class Slots {
  static value: Model.Stored | Slots;
  constructor() { "use sendable"; }
}
`);
    run(compiler, ['--module', '--merge-abc', '--extension=ts', `--opt-level=${opt}`,
      '--record-name=mixed-static', `--output=${mixedAbc}`, mixed]);
    run(structure, [mixedAbc, rejected, '--debug-artifacts', '--workers', '1']);
    const mixedRecord = JSON.parse(readFileSync(join(rejected, 'manifest.json'), 'utf8')).records
      .find(item => item.source_status !== 2);
    // A combined GENERIC and TYPE_REF still requires its own spelling.
    assert.equal(mixedRecord.source_status, 3, JSON.stringify(mixedRecord));
    assert.equal(mixedRecord.source_sendable?.mask, 40, JSON.stringify(mixedRecord));
  }
  const accessors = `
"use shared";
export class Counter {
  value: number = 1;
  static total: number = 4;
  constructor() { "use sendable"; }
  get score() { return this.value; }
  set score(next) { this.value = next; }
  static get points() { return this.total; }
  static set points(next) { this.total = next; }
}
`;
  const verifyAccessors = async (label, body) => {
    const js = join(dir, label + '.mjs');
    writeFileSync(js, erase(body));
    const {Counter} = await import(pathToFileURL(js));
    const item = new Counter();
    for (const [owner, name] of [[Counter.prototype, 'score'], [Counter, 'points']]) {
      const descriptor = Object.getOwnPropertyDescriptor(owner, name);
      assert.deepEqual([descriptor.get.length, descriptor.set.length, descriptor.enumerable], [0, 1, false]);
    }
    assert.deepEqual([item.score, Counter.points], [1, 4]);
    item.score = 7;
    Counter.points = 9;
    assert.deepEqual([item.score, item.value, Counter.points, Counter.total], [7, 7, 9, 9]);
  };
  await verifyAccessors('accessors-original', accessors);
  for (const opt of [0, 1, 2]) {
    const file = join(dir, `accessors-O${opt}.ts`);
    const abc = join(dir, `accessors-O${opt}.abc`);
    const output = join(dir, `accessors-O${opt}`);
    const compile = (path, target) => run(compiler, ['--module', '--merge-abc', '--extension=ts',
      `--opt-level=${opt}`, '--record-name=accessors', `--output=${target}`, path]);
    writeFileSync(file, accessors);
    compile(file, abc);
    run(structure, [abc, output, '--debug-artifacts', '--workers', '1']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
      .find(item => item.source_status !== 2);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    const recovered = readFileSync(join(output, record.source), 'utf8');
    writeFileSync(emitted, recovered);
    compile(emitted, recompiled);
    assert.deepEqual(JSON.parse(run(probe, [recompiled])), JSON.parse(run(probe, [abc])));
    await verifyAccessors(`accessors-recovered-O${opt}`, recovered);
  }

  const privateClass = `class Item {
  size: number = 7;
  constructor() { "use sendable"; }
}
`;
  const sharedReaders = [
    ['constructor', `export class Carrier {
  item: ESObject;
  constructor() { "use sendable"; this.item = new Item(); }
}
${privateClass}`, ({Carrier}) => new Carrier().item.size],
    ['members', `export class Carrier {
  constructor() { "use sendable"; }
  read() { return new Item(); }
  static read() { return new Item(); }
  deferred() { return () => new Item(); }
}
${privateClass}`, ({Carrier}) => {
      const carrier = new Carrier();
      const items = [carrier.read(), Carrier.read(), carrier.deferred()()];
      return [items.map(item => item.size), items.every(item => item.constructor === items[0].constructor),
        new Set(items).size];
    }],
    ['hoisted', `export function open() { return new Item(); }
${privateClass}`, ({open}) => open().size],
    ['catch-tdz', `export class Carrier {
  constructor() { "use sendable"; }
  static read() { return new Item(); }
}
export function snapshot() {
  try { return Carrier.read(); } catch (error) { return error.name; }
}
export const result = snapshot();
${privateClass}`, ({snapshot, result}) => {
      assert.equal(result, 'ReferenceError');
      return snapshot().size;
    }],
    ['throw-tdz', `export class Carrier {
  constructor() { "use sendable"; }
  static read() { return new Item(); }
}
export const result = Carrier.read();
${privateClass}`, null],
  ];
  for (const api of [17, 24]) for (const opt of [0, 1, 2]) {
    for (const [name, body, observe] of sharedReaders) {
      const label = `${name}-shared-${api}-O${opt}`;
      const source = `"use shared";\n${body}`;
      const file = join(dir, `${label}.ts`);
      const abc = join(dir, `${label}.abc`);
      const output = join(dir, label);
      const compile = (input, target) => run(compiler, ['--module', '--merge-abc', '--extension=ts',
        `--target-api-version=${api}`, `--opt-level=${opt}`, '--dump-assembly',
        `--record-name=${label}`, `--output=${target}`, input]);
      const slotOperations = text => [
        text.match(/^\s+callruntime\.ldsendablevar\b/gm)?.length ?? 0,
        text.match(/^\s+throw\.undefinedifholewithname (?:"Item"|Item)\s*$/gm)?.length ?? 0,
      ];
      writeFileSync(file, source);
      const operations = slotOperations(compile(file, abc));
      assert.ok(operations[0] > 0 && operations[0] === operations[1], label);
      run(structure, [abc, output, '--debug-artifacts', '--workers', '1']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      writeFileSync(emitted, recovered);
      assert.deepEqual(slotOperations(compile(emitted, recompiled)), operations, label);
      assert.deepEqual(JSON.parse(run(probe, [recompiled])), JSON.parse(run(probe, [abc])));
      const outcomes = [];
      for (const [kind, text] of [['original', source], ['recovered', recovered]]) {
        const js = join(dir, `${label}-${kind}.mjs`);
        writeFileSync(js, erase(text));
        const evaluated = import(pathToFileURL(js));
        if (observe) outcomes.push(observe(await evaluated));
        else await assert.rejects(evaluated, ReferenceError);
      }
      assert.deepEqual(outcomes[1], outcomes[0], label);
    }
    const label = `assigned-shared-${api}-O${opt}`;
    const file = join(dir, `${label}.ts`);
    const abc = join(dir, `${label}.abc`);
    const output = join(dir, label);
    writeFileSync(file, `"use shared";
export class Carrier {
  constructor() { "use sendable"; }
  static read() { return new Item(); }
}
${privateClass}
class Replacement {
  size: number = 11;
  constructor() { "use sendable"; }
}
export function replace() { Item = Replacement; }
`);
    const assembly = run(compiler, ['--module', '--merge-abc', '--extension=ts',
      `--target-api-version=${api}`, `--opt-level=${opt}`, '--dump-assembly',
      `--record-name=${label}`, `--output=${abc}`, file]);
    assert.equal(assembly.match(/^\s+callruntime\.stsendablevar\b/gm)?.length, 3, label);
    run(structure, [abc, output, '--debug-artifacts', '--workers', '1']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
      .find(item => item.source_status !== 2);
    assert.equal(record.source_status, 3, JSON.stringify(record));
    assert.equal(record.source_failure?.internal_value?.input?.kind, 3, JSON.stringify(record));
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
