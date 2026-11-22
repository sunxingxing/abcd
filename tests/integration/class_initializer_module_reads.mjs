import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const bindings = 'export enum Switch { OFF = "off", ON = "on" }';
const fields = 'static list = [Switch.OFF, Switch.ON];';
const configs = `export class Config { ${fields} }
  export class Instance { list = [Switch.ON, Switch.OFF]; }
  export function read() { return [Switch.OFF, Switch.ON]; }`;
const variants = {
  ordinary: `${bindings}\n${configs}`,
  protected: `${bindings}\nexport let Config;
    try { Config = class { ${fields} }; } catch (error) { throw error; }`,
  catchBody: `${bindings}\nexport function guard(run) {
    try { run(); } catch (error) { return class { ${fields} }; }
  }`,
  family: `${bindings}\nexport class Config { ${fields} static read = () => [Switch.OFF, Switch.ON]; }`,
  self: `${bindings}\nexport class Config { ${fields} static self() { return Config; } }`,
  hoistedUndefined: `export class Config { ${fields} }\n${bindings}`,
};

function load(source) {
  return import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));
}

function observe(module, failure) {
  const events = [];
  const sentinel = new Error('enum getter');
  for (const key of ['OFF', 'ON'])
    Object.defineProperty(module.Switch, key, {get() {
      events.push(key);
      if (key === failure) throw sentinel;
      return key.toLowerCase() + '-updated';
    }});
  try {
    const {Config, Instance, read, guard} = module;
    const descriptor = Config && Object.getOwnPropertyDescriptor(Config, 'list');
    const skipped = guard?.(() => {});
    const captured = guard?.(() => { throw sentinel; });
    const values = [descriptor, skipped, captured?.list, Config?.self?.() === Config,
      Instance && new Instance().list, read?.(), Config?.read?.()];
    return {events, values};
  } catch (error) {
    assert.equal(error, sentinel);
    return {events, threw: true};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-class-module-reads-'));
let cases = 0;
try {
  for (const [name, source] of Object.entries(variants)) {
    const input = join(scratch, `${name}.ts`);
    writeFileSync(input, source);
    // es2abc emits live enum property reads here. Preserve the hoisted
    // undefined slot and runtime enum assignments in the JS oracle.
    const reference = source.replace(bindings, `export var Switch;
      (function(value) { value.OFF = "off"; value.ON = "on"; })(Switch || (Switch = {}));`);
    for (const level of [0, 2]) {
      const out = join(scratch, `${name}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}/O${level}: ${JSON.stringify(record)}`);
      const emitted = readFileSync(join(out, record.source), 'utf8');
      if (name === 'hoistedUndefined') {
        await assert.rejects(load(reference), TypeError);
        await assert.rejects(load(emitted), TypeError);
        cases++;
        continue;
      }
      for (const failure of [undefined, 'OFF', 'ON']) {
        const nonce = `\n// ${name}/O${level}/${failure}`;
        assert.deepEqual(observe(await load(emitted + nonce), failure),
          observe(await load(reference + nonce), failure), nonce);
        cases++;
      }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${cases} O0/O2 class initializer module behavior comparisons`);
