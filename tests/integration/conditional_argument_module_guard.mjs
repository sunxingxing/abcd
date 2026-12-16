// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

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

async function checkObjectPredicateOperands() {
  const observe = async (source, kind, failAt) => {
    const events = [];
    const marker = {};
    let replacement = false;
    const event = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw marker;
      return value;
    };
    const view = {get show() {
      const name = replacement ? 'replacement' : 'show';
      return event('lookup show', function(panel, record) {
        assert.equal(this, view);
        assert.equal(panel, 'panel');
        return event(name, JSON.stringify(record));
      });
    }};
    const style = {get Panel() { return event('panel', 'panel'); }};
    const Flags = {
      get A() { return event('A', 'red'); },
      get B() { return event('B', 'blue'); },
    };
    const input = kind === 'absent' ? null : {
      get a() { replacement = true; return event('a', kind); },
      get data() { return event('data', {get name() { return event('name', 'detail'); }}); },
    };
    const context = vm.createContext({console: {info() { event('log'); }}});
    const dep = new vm.SyntheticModule(['view', 'style', 'Flags'], function() {
      this.setExport('view', view);
      this.setExport('style', style);
      this.setExport('Flags', Flags);
    }, {context});
    const root = new vm.SourceTextModule(source, {context});
    await root.link(specifier => {
      assert.equal(specifier, './operand-deps.mjs');
      return dep;
    });
    await root.evaluate();
    const result = root.namespace.run(input, error => {
      assert.equal(error, marker);
      events.push('catch');
      return 'caught';
    });
    return {events, result};
  };
  let comparisons = 0;
  for (const [name, fields, negated] of [
    ['single', '', false], ['multiple', 'a: x?.a, note: "note", detail: x?.data?.name,', true],
  ]) {
    const predicate = negated ? 'x?.a !== Flags.A && x?.a !== Flags.B' : 'x?.a === Flags.A || x?.a === Flags.B';
    const source = `import {view, style, Flags} from './operand-deps.mjs';
      export function run(x, fail) {
        try {
          console.info('event', x);
          return view.show(style.Panel, {${fields} flag: ${predicate}});
        } catch (error) { return fail(error); }
      }`;
    const input = join(directory, `object-predicate-${name}.mjs`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `object-predicate-${name}-O${opt}`, output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const kind of ['red', 'blue', 'other', 'absent']) {
        const {events, result} = await observe(source, kind, 0);
        assert.equal(JSON.parse(result).flag, (kind === 'red' || kind === 'blue') !== negated);
        assert.equal(events.includes('B'), kind !== 'red');
        assert.equal(events.at(-1), 'show');
        for (let failAt = 0; failAt <= events.length; ++failAt) {
          assert.deepEqual(await observe(recovered, kind, failAt), await observe(source, kind, failAt),
            `${label}/${kind}/${failAt}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} object field predicate operand comparisons`);
}

async function checkRealmArgumentPrefixes() {
  const cases = [
    ['unit', 'globalThis?.mainWindow'],
    ['keyed', 'globalThis?.[key]'],
    ['nested', 'globalThis?.mainWindow?.id ?? 17'],
    ['dynamic', 'HostWindow?.mainWindow'],
  ];
  async function observe(source, state, failAt = 0) {
    const events = [];
    const marker = {};
    const step = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw marker;
      return value;
    };
    let replaced = false;
    const window = {get id() { return step('window id', 12); }};
    const mainWindow = () => {
      replaced = true;
      return step('mainWindow', state === 'missing-window' ? undefined : window);
    };
    const widget = {};
    const thenable = {get then() { return step('then lookup', function(resolve, reject) {
      assert.equal(this, thenable);
      try {
        step('then call');
      } catch (error) { reject(error); return; }
      if (state === 'rejected') reject(marker);
      else resolve('completed');
    }); }};
    Object.defineProperty(widget, 'hide', {get() {
      const name = step('method lookup', replaced ? 'replacement call' : 'method call');
      return function(value) {
        assert.equal(this, widget);
        step(name);
        events.push(value === window ? 'window' : value);
        return thenable;
      };
    }});
    const sandbox = {};
    Object.defineProperty(sandbox, 'mainWindow', {get: mainWindow});
    if (state !== 'missing-global') Object.defineProperty(sandbox, 'HostWindow', {
      get() { return step('HostWindow', state === 'null-base' ? null : {get mainWindow() { return mainWindow(); }}); },
    });
    const context = vm.createContext(sandbox);
    const dep = new vm.SyntheticModule(['WindowUtil'], function() {
      this.setExport('WindowUtil', state === 'missing-receiver' ? null : widget);
    }, {context});
    const entry = new vm.SourceTextModule(source, {context});
    await entry.link(specifier => {
      assert.equal(specifier, './window-dep.mjs');
      return dep;
    });
    await entry.evaluate();
    const key = {[Symbol.toPrimitive]() { return step('key', 'mainWindow'); }};
    const outcome = await entry.namespace.run(error => {
      events.push(['catch', error === marker ? 'original' : error.name]);
      return 'caught';
    }, key);
    return {events, outcome};
  }
  let comparisons = 0;
  for (const [name, operand] of cases) {
    const source = `import { WindowUtil } from './window-dep.mjs';
      export async function run(report, key) {
        try { return await WindowUtil.hide(${operand}); } catch (error) { return report(error); }
      }`;
    const input = join(directory, `realm-${name}.mjs`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `realm-${name}-O${opt}`, out = join(directory, label), abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(out, record.source), 'utf8');
      const states = ['present', 'missing-window', 'missing-receiver', 'rejected'];
      if (name === 'dynamic') states.push('missing-global', 'null-base');
      for (const state of states) {
        const expected = await observe(source, state);
        assert(!expected.events.includes('replacement call'));
        if (state === 'missing-global') assert.deepEqual(expected.events,
          ['method lookup', ['catch', 'ReferenceError']]);
        if (state === 'missing-receiver') assert.deepEqual(expected.events, [['catch', 'TypeError']]);
        for (let failAt = 0; failAt <= expected.events.length; ++failAt) {
          assert.deepEqual(await observe(recovered, state, failAt), await observe(source, state, failAt),
            `${label}/${state}/${failAt}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} realm argument prefix comparisons`);
}

// Reading a live import again after evaluating an argument would call the replacement.
async function checkRetainedCallee() {
  async function trace(source, missing, fault) {
    const events = [];
    const context = vm.createContext({events});
    const main = new vm.SourceTextModule(source, {context});
    const dep = new vm.SourceTextModule(`
      export let pick = (...args) => { events.push('original', ...args); return 7; };
      export function replace() { pick = () => { events.push('replacement'); return 9; }; }
      export const fallback = 2, tail = 3;`, {context});
    await main.link(() => dep);
    await main.evaluate();
    const target = {set result(value) { events.push('write', value); }};
    const input = {get next() {
      events.push('read');
      dep.namespace.replace();
      if (fault) throw 'failure';
      return missing ? null : {item: 1, inner: {item: 1}};
    }};
    events.push(main.namespace.run(target, input, missing ? null : 0));
    return events;
  }
  for (const [name, first, second] of [
    ['short', 'input?.next?.item', 'fallback'],
    ['deep', 'input?.next?.inner?.item', '4'],
    ['direct', 'input.next', 'fallback'],
  ]) {
    const source = `import {pick, fallback, tail} from './dep.mjs';
      export function run(target, input, value) {
        try { target.result = pick(${first} ?? -1, value ?? ${second}, tail); }
        catch (error) { return error; }
      }`;
    const input = join(directory, name + '.mjs');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, name + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, name + opt + JSON.stringify(record?.source_failure));
      const emitted = readFileSync(join(output, record.source), 'utf8');
      for (const missing of [false, true]) for (const fault of [false, true]) {
        const expected = await trace(source, missing, fault);
        assert.ok(expected.includes(fault ? 'failure' : 'original'));
        assert.deepEqual(await trace(emitted, missing, fault), expected, name + opt);
      }
    }
  }
}

try {
  await checkRetainedCallee();
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `${moduleImport}\n${body}`;
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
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
  await checkObjectPredicateOperands();
  await checkRealmArgumentPrefixes();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
