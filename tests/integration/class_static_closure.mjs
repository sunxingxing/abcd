import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-static-closure-'));
const run = (program, args) => {
  const result = spawnSync(program, args, {encoding: 'utf8', timeout: 30000});
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  return result.stdout;
};
const config = `
export class Config {
  static choice = read('choice');
  static convert = (value) => value === 'y' || value === 'yes';
  static check() { return Config.convert(Config.choice); }
}`;
const before = `
export class Before {
  static number = 41;
  static get() { return Before.number; }
}`;
const after = `
export class After {
  static number = 43;
  static get() { return After.number; }
}`;

try {
  writeFileSync(join(directory, 'dependency.mjs'), `
export const trace = [];
export function read(key) { trace.push(key); return 'yes'; }
`);
  const harness = join(directory, 'harness.mjs');
  writeFileSync(harness, `
import { trace } from './dependency.mjs';
const {Config, Before, After} = await import(process.argv[2]);
const descriptor = Object.getOwnPropertyDescriptor(Config, 'convert');
console.log(JSON.stringify({
  trace, state: [Config.choice, Config.check.call(null), Config.convert('n')],
  descriptor: [descriptor.value.name, descriptor.value.length,
               descriptor.enumerable, descriptor.configurable, descriptor.writable],
  siblingValues: [Before?.get(), After?.get()],
}));
`);
  for (const [name, members] of [['single', config], ['siblings', before + config + after]]) {
    const source = `import { read } from './dependency.mjs';\n${members}`;
    const input = join(directory, `${name}.ts`);
    const original = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    writeFileSync(original, source);
    const expected = run(process.execPath, [harness, original]);
    for (const optimize of ['default', 'O0']) {
      const stem = `${name}-${optimize}`;
      const abc = join(directory, `${stem}.abc`);
      const output = join(directory, stem);
      const flags = optimize === 'O0' ? ['--opt-level=0'] : [];
      run(compiler, ['--module', '--merge-abc', '--extension=ts', '--record-name=static_closure',
        ...flags, `--output=${abc}`, input]);
      run(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(r => r.planned_source === 'sources/static_closure.mjs');
      assert.ok(row?.source_complete && row.method_positions && row.entry_positions, JSON.stringify(row));
      const recovered = readFileSync(join(output, row.source), 'utf8');
      const entry = JSON.parse(readFileSync(join(output, row.entry_positions))).positions;
      const methods = JSON.parse(readFileSync(join(output, row.method_positions))).positions;
      const bytes = Buffer.from(recovered);
      assert.ok(entry.length && methods.length, stem);
      for (const {begin, end} of [...entry, ...methods]) {
        assert.ok(begin[0] >= bytes.indexOf('\n') + 1 && begin[0] <= end[0] && end[0] <= bytes.length, stem);
        for (const [offset, line, column] of [begin, end]) {
          const lines = bytes.subarray(0, offset).toString().split('\n');
          assert.equal(line, lines.length, stem);
          assert.equal(column, Buffer.byteLength(lines.at(-1)), stem);
        }
      }
      const located = text => methods.find(({begin, end}) => bytes.subarray(begin[0], end[0]).toString() === text);
      const initializer = located('"choice"');
      const closure = located('"yes"');
      assert.ok(initializer && closure && initializer.method !== closure.method, stem);
      const emitted = join(directory, `${stem}.mjs`);
      writeFileSync(emitted, recovered);
      assert.equal(run(process.execPath, [harness, emitted]), expected, stem);
    }
  }
  // Branch elimination removes the child's receiver read, but the class
  // initializer can retain the lexical save used by the field's own base.
  const withoutCapture = '(value) => { if (false) return this; return value === 7; }';
  const fixtures = [
    ['unusedReceiver', withoutCapture],
    ['effectfulValue', `retain(${withoutCapture})`],
  ];
  const receiverOracle = join(directory, 'receiver-oracle.mjs');
  writeFileSync(receiverOracle, `
import assert from 'node:assert/strict';
const events = [];
globalThis.retain = value => {
  events.push(value(7), value(8));
  if (process.argv[3] === 'throw') throw new Error('initialization failed');
  return value;
};
let result;
try {
  const {Config} = await import(process.argv[2]);
  const property = Object.getOwnPropertyDescriptor(Config, 'convert');
  assert.equal(typeof property.value, 'function');
  result = {
    calls: [Config.convert(7), Config.convert.call({}, 8)],
    descriptor: [property.value.name, property.value.length, property.enumerable,
      property.configurable, property.writable],
  };
} catch (error) {
  result = {error: error.message};
}
console.log(JSON.stringify({events, result}));
`);
  for (const [name, expression] of fixtures) {
    const source = `export class Config { static convert = ${expression}; }`;
    const input = join(directory, `${name}.ts`);
    const original = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    writeFileSync(original, source);
    for (const api of [12, 18]) {
      const stem = `${name}-API${api}`;
      const abc = join(directory, `${stem}.abc`);
      const output = join(directory, stem);
      run(compiler, ['--module', '--merge-abc', '--extension=ts', `--record-name=${name}`,
        `--target-api-version=${api}`, '--opt-level=2', '--branch-elimination', `--output=${abc}`, input]);
      run(structure, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source === `sources/${name}.mjs`);
      assert.ok(row?.source_complete, JSON.stringify(row));
      const emitted = join(output, row.source);
      assert.match(readFileSync(emitted, 'utf8'), /static convert = /);
      for (const fault of ['ok', 'throw']) {
        assert.equal(run(process.execPath, [receiverOracle, pathToFileURL(emitted).href, fault]),
          run(process.execPath, [receiverOracle, pathToFileURL(original).href, fault]), `${stem}/${fault}`);
      }
    }
  }
  // A genuine closure read observes the receiver slot after field
  // publication. If a later projection supports it, require identity in a
  // detached call. A refused projection must not publish executable source.
  const liveSource = join(directory, 'liveReceiver.ts');
  writeFileSync(liveSource, 'export class Config { static convert = () => this; }');
  for (const level of [0, 2]) {
    const output = join(directory, `liveReceiver-O${level}`);
    const abc = output + '.abc';
    run(compiler, ['--module', '--merge-abc', '--extension=ts', '--record-name=liveReceiver',
      '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, liveSource]);
    run(structure, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const row = records.find(record => record.planned_source === 'sources/liveReceiver.mjs');
    assert.ok(row);
    if (row.source_complete) {
      const {Config} = await import(pathToFileURL(join(output, row.source)));
      assert.equal(Config.convert.call({}), Config);
    } else {
      assert.equal(row.source_status, 3);
      assert.equal(row.executable, false);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
