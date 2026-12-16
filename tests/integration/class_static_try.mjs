// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-class-static-try-'));
const fixtures = [
  {name: 'closed', argument: '', handler: 'error'},
  {name: 'class-inner', argument: 'C', handler: 'C, error'},
  {name: 'capturing-closure', argument: '() => C', handler: 'C, error'},
  {name: 'field-and-catch', argument: '() => C', handler: 'C, error', fields: true},
];
const marker = {};
const replacement = {};

async function observe(url, fixture, outcome) {
  const trace = [];
  let initialized;
  globalThis.beforeField = () => {
    trace.push('before');
    if (outcome === 'field-error') throw marker;
    return 1;
  };
  globalThis.afterField = () => {
    trace.push('after');
    return 2;
  };
  globalThis.onInit = (...args) => {
    trace.push('init');
    if (fixture.argument === '() => C') initialized = args[0]();
    else if (fixture.argument) initialized = args[0];
    else assert.equal(args.length, 0);
    if (fixture.fields) {
      assert.equal(initialized.before, 1);
      assert.equal(Object.hasOwn(initialized, 'after'), false);
    }
    if (outcome !== 'normal') throw marker;
  };
  globalThis.onError = (...args) => {
    trace.push('handler');
    if (fixture.argument) assert.equal(args.shift(), initialized);
    assert.deepEqual(args, [marker]);
    if (outcome === 'rethrow') throw replacement;
  };
  try {
    if (outcome === 'field-error') {
      await assert.rejects(import(url), error => error === marker);
      assert.deepEqual(trace, ['before']);
      return;
    }
    if (outcome === 'rethrow') {
      await assert.rejects(import(url), error => error === replacement);
    } else {
      const {C, complete} = await import(url);
      assert.equal(complete, C);
      if (fixture.argument) assert.equal(C, initialized);
      if (fixture.fields) assert.equal(C.after, 2);
    }
    const expected = fixture.fields ? ['before'] : [];
    expected.push('init');
    if (outcome !== 'normal') expected.push('handler');
    if (outcome !== 'rethrow' && fixture.fields) expected.push('after');
    assert.deepEqual(trace, expected);
  } finally {
    delete globalThis.beforeField;
    delete globalThis.afterField;
    delete globalThis.onInit;
    delete globalThis.onError;
  }
}

function staticFieldOperations(assembly) {
  const body = assembly.match(/^\.function .*#static_initializer[^\n]*\{([\s\S]*?)^\}/m)?.[1];
  assert.ok(body, 'compiled static initializer');
  return body.split('\n').flatMap(line => {
    const name = /\bldobjbyname\s+[^,]+,\s*"?(probeKey|probeValue)"?\s*$/.exec(line)?.[1];
    if (name) return [name];
    const opcode = /^\s*(callthis0\b|callruntime\.(?:topropertykey|definefieldbyvalue)\b)/.exec(line)?.[1];
    return opcode ? [opcode] : [];
  });
}

function compareLateKeys() {
  const variants = [
    {name: 'closed-late-key', key: 'hooks.probeKey()'},
    {name: 'class-inner-late-key', key: 'C.probeKey()', member: 'static probeKey() { return hooks.probeKey(); }'},
  ];
  let compared = 0;
  for (const {name, key, member} of variants) {
    const input = join(directory, name + '.ts');
    writeFileSync(input, `import { hooks } from './hooks';
      export class C {
        static headers = { [${key}]: hooks.probeValue() };
        ${member ?? ''}
      }`);
    for (const opt of [0, 1, 2]) {
      const target = join(directory, `${name}-O${opt}`);
      const options = ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${opt}`, '--dump-assembly'];
      const original = execFileSync(compiler, [...options, `--output=${target}.abc`, input], {encoding: 'utf8'});
      execFileSync(structure, [target + '.abc', target, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(target, 'manifest.json'), 'utf8'));
      const [record] = records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.equal(record.source_language, 'arkts');
      assert.ok(record.source.endsWith('.ets'));
      assert.equal(record.host_operations, undefined);
      const emitted = join(target, record.source);
      const rebuilt = execFileSync(compiler, [...options, `--output=${target}-emitted.abc`, emitted], {encoding: 'utf8'});
      const wanted = ['probeKey', 'callthis0', 'probeValue', 'callthis0', 'callruntime.definefieldbyvalue'];
      assert.deepEqual(staticFieldOperations(original), wanted, `${name}/O${opt} original order`);
      assert.deepEqual(staticFieldOperations(rebuilt), wanted, `${name}/O${opt} recovered order`);
      compared++;
    }
  }
  return compared;
}

async function compareFieldOperands() {
  const dependency = `export default {
    get Array() {
      globalThis.fieldOperand('constructor lookup');
      return class { constructor(...args) { globalThis.fieldOperand('construct'); this.args = args; } };
    },
    get first() { globalThis.fieldOperand('first'); return 1; },
    get second() { globalThis.fieldOperand('second'); return 2; },
    get third() { globalThis.fieldOperand('third'); return 3; }
  };`;
  writeFileSync(join(directory, 'operand-dependency.mjs'), dependency);
  const dependencyUrl = pathToFileURL(join(directory, 'operand-dependency.mjs')).href;
  const erase = text => text.replace(/^(?:\/\* Sendable storage.*\*\/|declare namespace ArkStorage.*)\n/gm, '')
    .replace(/static keys: (?:library\.Array<string>|ArkStorage\d+\.Generic) = /g, 'static keys = ')
    .replace('"./operand-dependency.mjs"', JSON.stringify(dependencyUrl));
  let cases = 0;
  for (const operands of [['first', 'second'], ['first', 'second', 'third']]) {
    const name = `operands-${operands.length}`;
    const getters = operands.map(key => `static get ${key}() { return library.${key}; }`).join('\n');
    const source = `import library from "./operand-dependency.mjs";
      export class C {
        ${getters}
        static keys: library.Array<string> = new library.Array(${operands.map(key => `C.${key}`).join(', ')});
        constructor() { "use sendable"; }
      }`;
    const input = join(directory, name + '.ts');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const target = join(directory, `${name}-O${opt}`);
      const options = ['--module', '--merge-abc', '--extension=ts', `--opt-level=${opt}`];
      execFileSync(compiler, [...options, `--output=${target}.abc`, input]);
      execFileSync(structure, [target + '.abc', target, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(target, 'manifest.json'), 'utf8'));
      const [record] = records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      assert.ok(record.source.endsWith('.ets'));
      const emitted = join(target, record.source);
      execFileSync(compiler, [...options, `--output=${target}-emitted.abc`, emitted]);
      const recovered = readFileSync(emitted, 'utf8');
      const events = ['constructor lookup', ...operands, 'construct'];
      for (const fail of [undefined, ...events]) {
        const expected = fail ? events.slice(0, events.indexOf(fail) + 1) : events;
        const marker = {};
        for (const [kind, text] of [['source', source], ['recovered', recovered]]) {
          const trace = [];
          globalThis.fieldOperand = event => { trace.push(event); if (event === fail) throw marker; };
          try {
            const imported = import(`data:text/javascript,${encodeURIComponent(erase(text))}#${name}-${opt}-${kind}-${fail}`);
            if (fail) await assert.rejects(imported, error => error === marker);
            else assert.deepEqual((await imported).C.keys.args, operands.map((_, index) => index + 1));
            assert.deepEqual(trace, expected);
          } finally {
            delete globalThis.fieldOperand;
          }
        }
        cases++;
      }
    }
  }
  return cases;
}

let cases = 0;
let keyOrders = 0;
let operandOrders = 0;
try {
  for (const fixture of fixtures) {
    const input = join(directory, fixture.name + '.js');
    const source = `export class C {
      ${fixture.fields ? 'static before = globalThis.beforeField();' : ''}
      static {
        try { globalThis.onInit(${fixture.argument}); }
        catch (error) { globalThis.onError(${fixture.handler}); }
      }
      ${fixture.fields ? 'static after = globalThis.afterField();' : ''}
    }
    export const complete = C;`;
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const out = join(directory, `${fixture.name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${out}.abc`, input]);
      execFileSync(structure, [out + '.abc', out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      for (const outcome of ['normal', 'caught', 'rethrow', ...(fixture.fields ? ['field-error'] : [])]) {
        const tag = `#O${opt}-${outcome}`;
        await observe(`data:text/javascript,${encodeURIComponent(source)}${tag}`, fixture, outcome);
        await observe(pathToFileURL(join(out, record.source)).href + tag, fixture, outcome);
        cases++;
      }
    }
  }
  keyOrders = compareLateKeys();
  operandOrders = await compareFieldOperands();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(`${cases} static initializer comparisons, ${keyOrders} ArkTS key-order round trips, and ${operandOrders} field operand comparisons`);
