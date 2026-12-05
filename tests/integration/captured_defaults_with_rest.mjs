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

let comparisons = 0;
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
    const {record} = exportRecord('effectful', userCodeDefault, opt);
    assert.equal(record.source_status, 3, JSON.stringify(record));
    assert.ok(record.source_failure.causes.some(cause =>
      cause.domain === 'abcd::source::RestOwnershipError' && cause.value === 3));
  }
  console.log(`${comparisons} captured-default/rest behavior comparisons and two user-code refusals`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
