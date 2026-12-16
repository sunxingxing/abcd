// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-nested-reference-prefix-ownership-'));
const color = label => `{id:-delta,type:10001,params:["${label}"],bundleName:bundle,moduleName:moduleName}`;
const values = `[state.preferred ? ${color('a')} : ((state.ready() || state.item?.meta?.visible) || ${color('b')})]`;
const translate = `new Transition().translate(${values})`;
const align = `${translate}.align(state.min >= delta ? "large" : "small")`;
const kind = 'kind: state.matches ? Modes.FORWARD : Modes.BACKWARD';
const fixtures = {
  outer: `View.appearance(state.show ? {effects:${align}, ${kind}} : undefined);`,
  withoutAlign: `View.appearance(state.show ? {effects:${translate}, ${kind}} : undefined);`,
  localWithoutAlign: `return layer.apply(state.show ? {effects:${translate}, ${kind}} : undefined);`,
  local: `return layer.apply(state.show ? {effects:${align}, ${kind}} : undefined);`,
};

async function observe(source, mode, fault) {
  const events = [];
  const marker = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  let instance;
  let replaceOuter = false;
  let replaceInner = false;
  function Transition() { instance = this; event('construct'); }
  Object.defineProperties(Transition.prototype, {
    translate: {get() {
      assert.equal(this, instance);
      const name = replaceInner ? 'replacement translate' : 'translate';
      return event('look up translate', function (items) {
        assert.equal(this, instance);
        event(name);
        events.push(JSON.stringify(items));
        return this;
      });
    }},
    align: {get() {
      assert.equal(this, instance);
      return event('look up align', function (size) {
        assert.equal(this, instance);
        event('align'); events.push(size);
        return this;
      });
    }},
  });
  function appearance(receiver) {
    const name = replaceOuter ? 'replacement appearance' : 'appearance';
    return event('look up appearance', function (data) {
      assert.equal(this, receiver);
      event(name);
      if (data) assert.equal(data.effects, instance);
      const result = data ? [Object.keys(data), data.kind] : undefined;
      events.push(result);
      return result;
    });
  }
  const View = {get appearance() { return appearance(this); }};
  const layer = {get apply() { return appearance(this); }};
  const Modes = {get FORWARD() { return event('forward', 1); }, get BACKWARD() { return event('backward', 2); }};
  const item = {get meta() { return event('meta', {get visible() { return event('visible', mode === 'visible'); }}); }};
  const state = {
    get show() { replaceOuter = true; return event('show', mode !== 'hidden'); },
    get preferred() { replaceInner = true; return event('preferred', mode === 'preferred'); },
    ready() { assert.equal(this, state); return event('ready', mode === 'ready' ? 'ready' : false); },
    get item() { return event('item', mode === 'fallback' ? null : item); },
    get min() { return event('min', 7); },
    get matches() { return event('matches', mode === 'ready'); },
  };
  const delta = {[Symbol.toPrimitive]() { return event('coerce', 5); }};
  const bundle = 'bundle';
  const moduleName = 'module';
  const context = vm.createContext({View, Modes});
  const dependency = new vm.SyntheticModule(['Transition', 'bundle', 'moduleName'], function () {
    for (const [name, value] of Object.entries({Transition, bundle, moduleName})) this.setExport(name, value);
  }, {context});
  const root = new vm.SourceTextModule(source, {context});
  await root.link(specifier => { assert.equal(specifier, './deps.mjs'); return dependency; });
  await root.evaluate();
  try {
    return {events, result: root.namespace.run(layer, state, delta, Transition, bundle, moduleName)};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: true};
  }
}

try {
  for (const level of [1, 2]) for (const [name, body] of Object.entries(fixtures)) {
    const imported = !name.startsWith('local');
    const modules = imported ? 'import {Transition, bundle, moduleName} from "./deps.mjs";' : '';
    const parameters = imported ? 'layer,state,delta' : 'layer,state,delta,Transition,bundle,moduleName';
    const source = `${modules}\nexport function run(${parameters}) { ${body} }`;
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    const output = join(directory, name + level), abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${level}`,
      `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const actual = readFileSync(join(output, record.source), 'utf8');
    for (const mode of ['hidden', 'preferred', 'ready', 'visible', 'fallback']) {
      for (const fault of ['', 'look up appearance', 'construct', 'look up translate',
        'ready', 'visible', 'coerce', 'translate', 'align', 'matches', 'appearance']) {
        assert.deepEqual(await observe(actual, mode, fault), await observe(source, mode, fault), `${name}/${mode}/${fault}`);
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
