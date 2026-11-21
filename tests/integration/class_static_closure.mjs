import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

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
      const emitted = join(directory, `${stem}.mjs`);
      writeFileSync(emitted, recovered);
      assert.equal(run(process.execPath, [harness, emitted]), expected, stem);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
