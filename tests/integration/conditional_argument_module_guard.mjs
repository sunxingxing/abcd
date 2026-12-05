import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-conditional-argument-module-guard-'));
const moduleImport = 'import {Palette, config} from "./deps.mjs";';
const condition = '!config.open() ? {id: 1, params: []} : ' +
  '[Palette.red, Palette.blue].includes(state.model?.color) ? "red" : {id: 2, params: []}';
const fixtures = {
  imported: `export function run(state) { Text.tint(${condition}); }`,
  captured: `export function run(state) { return size => {
    Text.prev(state.model?.title); Text.tint(${condition}); Text.tail(size);
  }; }`,
};

async function observe(source, captured, open, color, fault, early) {
  const events = [];
  const marker = {};
  let replacement = false;
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const Text = {
    get tint() {
      event('look up tint');
      const name = replacement ? 'replacement' : 'tint';
      return function (value) {
        assert.equal(this, Text);
        event(name);
        events.push(JSON.stringify(value));
      };
    },
    prev(value) { event('previous'); events.push(value); },
    tail(value) { event('tail'); events.push(value); },
  };
  const config = {open() { assert.equal(this, config); replacement = true; return event('open', open); }};
  const Palette = {
    get red() { return event('red', 'red'); },
    get blue() { return event('blue', 'blue'); },
  };
  const model = {get color() { return event('color', color); }, title: 'title'};
  const state = {get model() { return event('model', color === null ? null : model); }};
  const invoke = run => {
    const result = run(state);
    if (captured) result(12);
  };
  const context = vm.createContext({Text, config, Palette, invoke, early});
  const root = new vm.SourceTextModule(source, {context});
  const dep = new vm.SourceTextModule(`import {run} from './main.mjs';
    export const config = globalThis.config;
    if (early) invoke(run);
    export const Palette = globalThis.Palette;`, {context});
  await root.link(specifier => {
    if (specifier === './deps.mjs') return dep;
    assert.equal(specifier, './main.mjs');
    return root;
  });
  try {
    // Evaluate the cyclic dependency as entry. The exported call is available
    // when the dependency reaches invoke, before it initializes Palette.
    await dep.evaluate();
    if (!early) invoke(root.namespace.run);
    return {events};
  } catch (error) {
    if (error === marker) return {events, thrown: 'marker'};
    assert.equal(error.name, 'ReferenceError');
    assert.match(error.message, /Palette/);
    return {events, thrown: 'TDZ'};
  }
}

try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `${moduleImport}\n${body}`;
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const label = `${name}-O${opt}`, output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = readFileSync(join(output, record.source), 'utf8');
      for (const open of [false, true]) for (const color of ['red', 'other', null]) {
        for (const fault of ['', 'look up tint', 'open', 'red', 'blue', 'model', 'color', 'tint']) {
          assert.deepEqual(await observe(actual, name === 'captured', open, color, fault, false),
            await observe(source, name === 'captured', open, color, fault, false), `${label}/${open}/${color}/${fault}`);
        }
        const early = await observe(source, name === 'captured', open, color, '', true);
        assert.equal(early.thrown, open ? 'TDZ' : undefined);
        assert.deepEqual(await observe(actual, name === 'captured', open, color, '', true), early);
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
