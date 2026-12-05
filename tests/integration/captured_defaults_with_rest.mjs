import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const directory = mkdtempSync(join(process.cwd(), 'abcd-captured-default-rest-'));
const cases = [
  ['async', 'export async function run(a = "", b, c, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }', 0],
  ['method', `export class Owner {
    static async run(a = "", b, c, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }
  }`, 0],
  ['parameter', 'export async function run(a, b, c = a, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }', 2],
  ['sync', 'export function run(a = "", b, c, ...tail) { return () => [a, b, c, tail]; }', 0],
  ['required', 'export async function run(a, b, c, ...tail) { return new Promise(resolve => resolve([a, b, c, tail])); }', 3],
];
const userCodeDefault = `export async function run(a, b = a.make(), ...tail) {
  return new Promise(resolve => resolve([a, b, tail]));
}`;
const guardedFactory = (isAsync, fallback = 'later') => `export function factory(early) {
  const run = ${isAsync ? 'async ' : ''}function run(a, b, c, d = ${fallback}, ...tail) {
    ${isAsync ? 'return new Promise(resolve => resolve([a, b, c, d, tail]));'
    : 'return () => [a, b, c, d, tail];'}
  };
  if (early) return run;
  let later = 'ready';
  return run;
}`;
const guardedModule = `export async function run(a, b, c, d = later, ...tail) {
  return new Promise(resolve => resolve([a, b, c, d, tail]));
}
let later = 'ready';`;

function exportRecord(label, source, opt) {
  const input = join(directory, label + '.js');
  const output = join(directory, `${label}-O${opt}`);
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
  execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record);
  return {output, record};
}

async function observe(module, label, length, args) {
  const run = label === 'method' ? module.Owner.run : module.run;
  assert.equal(run.length, length);
  const read = async () => {
    const value = await run.apply(module.Owner, args);
    if (label !== 'sync') return value;
    const captured = value();
    assert.equal(value()[3], captured[3]);
    return captured;
  };
  const [a, b, c, rest] = await read();
  const [, , , other] = await read();
  assert.notEqual(rest, other);
  assert.deepEqual(rest, args.slice(3));
  for (const [index, item] of rest.entries()) assert.equal(item, args[index + 3]);
  rest.push('change');
  assert.deepEqual(other, args.slice(3));
  return {a, b, c, rest: other};
}

async function observeGuarded(module, early, args) {
  const run = module.factory ? module.factory(early) : module.run;
  assert.equal(run.length, 3);
  const events = [];
  let settled;
  try {
    const value = run(...args);
    if (typeof value === 'function') {
      events.push(['return', value()]);
    } else {
      settled = value.then(value => events.push(['resolve', value]),
        error => events.push(['reject', error.name]));
      events.push(['promise']);
    }
  } catch (error) {
    events.push(['throw', error.name]);
  }
  queueMicrotask(() => events.push(['tick']));
  await settled;
  return events;
}

let comparisons = 0;
let guardedComparisons = 0;
try {
  const marker = {};
  for (const [label, source, length] of cases) {
    const original = await load(source);
    for (const opt of [0, 2]) {
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, `${label} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      const cases = [[], [undefined, marker], [null, 1, undefined], [marker, 0, null, undefined, marker],
        [false, marker, 2, 3, 'extra']];
      for (const args of cases) {
        assert.deepEqual(await observe(recovered, label, length, args), await observe(original, label, length, args));
        ++comparisons;
      }
    }
  }
  for (const opt of [0, 2]) {
    for (const [label, source, async, canSkipInitialization] of [
      ['guarded-async', guardedFactory(true), true, true],
      ['guarded-sync', guardedFactory(false), false, true],
      ['guarded-module', guardedModule, true, false],
    ]) {
      const original = await load(source);
      const {output, record} = exportRecord(label, source, opt);
      assert.ok(record.source_complete, `${label} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const early of canSkipInitialization ? [false, true] : [false]) {
        for (const args of [[], [1, 2, 3, undefined, marker], [1, 2, 3, null, marker, 5]]) {
          const expected = await observeGuarded(original, early, args);
          const actual = await observeGuarded(recovered, early, args);
          assert.deepEqual(actual, expected);
          const completion = actual.find(([kind]) => kind !== 'promise' && kind !== 'tick');
          if (early && args[3] === undefined) {
            assert.deepEqual(completion, [async ? 'reject' : 'throw', 'ReferenceError']);
          } else {
            assert.equal(completion[0], async ? 'resolve' : 'return');
            assert.equal(completion[1][3], args[3] === undefined ? 'ready' : args[3]);
            assert.deepEqual(completion[1][4], args.slice(4));
          }
          ++guardedComparisons;
        }
      }
    }
    for (const [label, source] of [
      ['effectful', userCodeDefault], ['guarded-effectful', guardedFactory(true, 'later()')],
    ]) {
      const {record} = exportRecord(label, source, opt);
      assert.equal(record.source_status, 3, JSON.stringify(record));
      assert.ok(record.source_failure.causes.some(cause =>
        cause.domain === 'abcd::source::RestOwnershipError' && cause.value === 3));
    }
  }
  console.log(`${comparisons} captured-default/rest and ${guardedComparisons} TDZ behavior comparisons, four user-code refusals`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
