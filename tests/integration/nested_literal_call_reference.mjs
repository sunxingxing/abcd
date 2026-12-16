// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {basename, dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build = tmpdir(), mode] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-nested-call-reference-'));
const inner = 'nested: {mode: cfg.kind === mode ? cfg.mode : cfg.fallback, tail: cfg.tail}';
const fieldTests = 'cfg.is(mode, null) || cfg.is(mode, (cfg.discard, undefined))';
const guardedField = `mode: (${fieldTests})
  ? cfg.mode : cfg.fallback`;
const argumentsByShape = {
  nested: `{url: cfg.url, ${inner}, final: cfg.end}`,
  siblings: `{url: cfg.url, ${inner}, second: {size: cfg.vertical ? cfg.big : cfg.small}, final: cfg.end}`,
  callbacks: `{
    url: cfg.url,
    nested: {mode: cfg.kind === mode ? cfg.mode : cfg.fallback, assets: saved,
      hit: x => cfg.hit(x), tail: cfg.tail}
  }`,
  nativeChild: `{
    url: cfg.url, nested: {mode: cfg.kind, data: [2, 3]},
    final: cfg.optional()?.(value => cfg.hit(value))
  }`,
  direct: '{url: cfg.url, mode: cfg.kind === mode ? cfg.mode : cfg.fallback, tail: cfg.tail}',
  discardedPredicate: `{url: cfg.url, ${guardedField}, tail: cfg.tail}`,
  discardedComputed: `{url: cfg.url, ${guardedField}, tail: cfg.tail}, cfg.trailing()`,
  discardedArm: `{url: cfg.url, mode: (${fieldTests} || cfg.is(mode, (cfg.discard, false)))
    ? (cfg.discard, undefined) : cfg.fallback, tail: cfg.tail}`,
};

async function observe(run, mode, fault) {
  const events = [];
  const marker = new Error(fault);
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const target = {
    get load() {
      return event('lookup', function (options) {
        assert.equal(this, target);
        event('invoke');
        const result = {...options};
        if (options.nested?.hit) result.nested = {...options.nested, hit: options.nested.hit(5)};
        return fault === 'reject' ? Promise.reject(marker) : Promise.resolve(result);
      });
    },
    error(error) {
      assert.equal(this, target);
      events.push(['catch', error === marker]);
      return error;
    },
  };
  const cfg = {
    get url() {
      Object.defineProperty(target, 'load', {value() { throw new Error('looked up twice'); }});
      return event('url', 'value');
    },
    get kind() { return event('kind', 1); },
    get mode() { return event('mode', 'resolved'); },
    get fallback() { return event('fallback', 'fallback'); },
    get tail() { return event('tail', 2); },
    get vertical() { return event('vertical', mode === 1); },
    get big() { return event('big', 3); },
    get small() { return event('small', 4); },
    get end() { return event('end', 9); },
    get request() { return event('request', 'load'); },
    get discard() { return event('discard'); },
    key(value) { assert.equal(this, cfg); return event('key', value); },
    is(value, hint) {
      assert.equal(this, cfg);
      if (hint === false) return event('third predicate', value === 2);
      return event(hint === null ? 'first predicate' : 'second predicate',
        hint === null ? value === 0 : value === 1);
    },
    trailing() { assert.equal(this, cfg); return event('trailing', false); },
    get optional() {
      return event('optional', () => mode === 1 ? callback => event('register', callback(6)) : undefined);
    },
    prepare() { assert.equal(this, cfg); return event('prepare', 'assets'); },
    hit(value) { assert.equal(this, cfg); return event('hit', value + 10); },
  };
  try {
    const value = await run(target, cfg, mode);
    return {events, value: value === marker ? 'original error' : value};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: 'original error'};
  }
}

function observeConstruction(run, [left, right], fault) {
  const events = [];
  const marker = new Error(fault);
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const target = {
    get finish() {
      return event('lookup', function (result) {
        assert.equal(this, target);
        return event('invoke', result.fields);
      });
    },
    error(error) {
      assert.equal(this, target);
      assert.equal(error, marker);
      return event('caught', fault);
    },
  };
  const args = {
    get left() {
      return event('left', left === 0 ? null : {get header() { return event('header', left); }});
    },
    get right() {
      return event('right', right === 0 ? undefined : {get timing() { return event('timing', right); }});
    },
    get header() { return event('header', left || null); },
    get timing() { return event('timing', right || undefined); },
    read() {
      const value = left || right ? {
        get head() { return event('header', left); },
        get tail() { return event('timing', right); },
      } : null;
      return event('read', value);
    },
    get wrap() {
      return event('inner lookup', function (value) {
        assert.equal(this, args);
        return event('inner invoke', value);
      });
    },
    key() { return event('key', 'wrap'); },
    get suffix() { return event('suffix', '!'); },
    get between() {
      Object.defineProperty(target, 'finish', {value() { throw new Error('looked up twice'); }});
      return event('between', 'middle');
    },
    empty(side) { assert.equal(this, args); return event(`${side} fallback`, -1); },
  };
  function Result(...fields) {
    assert.equal(new.target, Result);
    this.fields = event('construct', fields);
  }
  return {value: run(target, args, Result), events};
}

async function compareConstruction() {
  let comparisons = 0;
  const cases = [
    ['optional', 'args.left?.header', 'args.right?.timing', [0, 1, 2]],
    ['nullish', 'args.header ?? args.empty("left")', 'args.timing ?? args.empty("right")', [0, 1, 2]],
    ['nested-test', 'args.left?.header ?? args.empty("left")', 'args.right?.timing ?? args.empty("right")', [1, 2]],
  ];
  for (const [name, left, right, levels] of cases) {
    const source = `export function run(target, args, Result) {
      try { return target.finish(new Result(${left}, args.between, ${right})); }
      catch (error) { return target.error(error); }
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of levels) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const a of [0, 1]) for (const b of [0, 2]) for (const fault of ['', 'lookup', 'left', 'header',
        'left fallback', 'between', 'right', 'timing', 'right fallback', 'construct', 'invoke']) {
        assert.deepEqual(observeConstruction(recovered, [a, b], fault), observeConstruction(original, [a, b], fault),
          `${label} ${a} ${b} ${fault}`);
        comparisons++;
      }
    }
  }
  return comparisons;
}

async function compareNestedConstructionOperands() {
  const operands = [
    ['plain', 'String(value?.tail)'],
    ['member', 'args.wrap(value?.tail)'],
    ['computed', 'args[args.key()](value?.tail)'],
    ['eager-parent', 'String(value?.tail) + args.suffix'],
  ];
  let comparisons = 0;
  for (const [name, argument] of operands) {
    const source = `export async function run(target, args, Result) {
      try {
        const value = await args.read();
        return target.finish(new Result(value?.head, ${argument}));
      } catch (error) { return target.error(error); }
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `nested-construction-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `nested-construction-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      const complete = async ({value, events}) => ({value: await value, events});
      for (const fields of [[0, 0], [0, 2], [1, 0], [1, 2]]) {
        for (const fault of ['', 'read', 'lookup', 'header', 'inner lookup', 'key', 'timing',
          'inner invoke', 'suffix', 'construct', 'invoke']) {
          assert.deepEqual(await complete(observeConstruction(recovered, fields, fault)),
            await complete(observeConstruction(original, fields, fault)), `${label}/${fields}/${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

async function compareStagedCopyArms() {
  const shapes = [
    ['retained', 'value.code'],
    ['two-destinations', '(state = value.code, state)'],
    ['different-catch-state', '(state = next, value.code)'],
    ['two-getters', '(head = value.code, tail = value.followup, state = head, other = tail, head)', {paired: true}],
    ['early-write', '(state = value.code, other = value.followup, state)', {paired: true}],
  ];
  const observe = async (run, missing, fault) => {
    const events = [];
    const marker = new Error(fault);
    const at = (event, result) => {
      events.push(event);
      if (event === fault) throw marker;
      return result;
    };
    const target = {get finish() {
      return at('lookup', function (value) {
        assert.equal(this, target);
        return at('invoke', value);
      });
    }};
    const input = {
      initial: 'initial', prior: 'prior', next: 'next', other: 'initial other',
      read() {
        return at('read', missing ? null : {
          get code() { return at('getter', 'code'); },
          get followup() { return at('second getter', 'followup'); },
        });
      },
      observe(value, state, other) { return at('observe', [value, state, other]); },
      caught(error, state, other) { return at('caught', [error === marker, state, other]); },
    };
    return {value: await run(target, input), events};
  };
  let comparisons = 0;
  for (const [name, alternate, {paired = false} = {}] of shapes) {
    const extra = paired ? ', other' : '';
    const nullArm = paired ? '(state = prior, other = next, undefined)' : '(state = prior, undefined)';
    const source = `export async function run(target, input) {
      let state = input.initial;
      ${paired ? 'let other = input.other, head, tail;' : ''}
      const prior = input.prior, next = input.next;
      try {
        const value = await input.read();
        const result = target.finish(value == null ? ${nullArm} : ${alternate});
        return input.observe(result, state${extra});
      } catch (error) {
        return input.caught(error, state${extra});
      }
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `staged-copy-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `staged-copy-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      const faults = ['', 'read', 'lookup', 'getter', 'invoke', 'observe'];
      if (paired) faults.push('second getter');
      for (const missing of [false, true]) for (const fault of faults) {
        assert.deepEqual(await observe(recovered, missing, fault), await observe(original, missing, fault),
          `${label}/${missing}/${fault}`);
        comparisons++;
      }
    }
  }
  return comparisons;
}

async function compareNestedStages() {
  const selection = 'value == null ? (state = prior, undefined) : value.code';
  const selectedCall = `inner.consume(${selection})`;
  const earlier = `"status: " + value?.statusCode + "" + (" error: " + JSON.stringify(value?.responseError) + "")`;
  const suffix = `(" result: " + ${selectedCall} + "")`;
  const shapes = [
    {name: 'direct', call: `outer.finish(${selectedCall})`},
    {name: 'comparison', call: `outer.finish(${selectedCall} == 2)`, coercion: true},
    {name: 'earlier-operand', call: `outer.finish(input.tag, "result: " + ${selectedCall})`, coercion: true},
    {name: 'nested', call: `outer.finish(inner.wrap(${selectedCall}))`},
    {name: 'earlier-sibling', call: `outer.finish(input.tag, input.tag + ${suffix})`, coercion: true},
    {name: 'earlier-selected-sibling', call: `outer.finish(input.tag, ${earlier} + ${suffix})`, coercion: true},
    {name: 'earlier-selected-argument', call: `outer.finish(input.tag, ${earlier}, ${selectedCall})`},
    {name: 'different-prefix', call: `outer.finish((state = next, ${selectedCall}))`, savedCall: true},
    {name: 'different-suffix', call: `outer.finish(${selectedCall}, state = next)`, savedCall: true},
  ];
  const observe = async (run, missing, fault, coercion) => {
    const events = [];
    const failure = new Error(fault);
    const at = (event, result) => {
      events.push(event);
      if (event === fault) throw failure;
      return result;
    };
    let finish = function (...values) {
      assert.equal(this, outer);
      return at('outer invoke', values);
    };
    const outer = {get finish() { return at('outer lookup', finish); }};
    const inner = {
      get wrap() {
        return at('middle lookup', function (value) {
          assert.equal(this, inner);
          return at('middle invoke', value);
        });
      },
      get consume() {
        return at('inner lookup', function (value) {
          assert.equal(this, inner);
          return at('inner invoke', coercion ? {valueOf() { return at('coerce', value); }} : value);
        });
      },
    };
    const input = {
      initial: 'initial', prior: 'prior', next: 'next',
      get tag() { return at('earlier operand', 'tag'); },
      read() {
        return at('read', missing ? null : {
          get code() { return at('property', 2); },
          get statusCode() {
            return at('status', {[Symbol.toPrimitive]() { return at('status coercion', 400); }});
          },
          get responseError() {
            finish = function () { return at('replaced outer invoke'); };
            return at('response error', {toJSON() { return at('serialize response error', 'failure'); }});
          },
        });
      },
      observe(result, state) { return at('observe', [result, state]); },
      caught(error, state) { return at('caught', [error === failure, state]); },
    };
    return {value: await run(outer, inner, input), events};
  };
  let comparisons = 0;
  for (const {name, call, savedCall, coercion} of shapes) {
    const source = `export async function run(outer, inner, input) {
      let state = input.initial;
      const prior = input.prior, next = input.next;
      try {
        const value = await input.read();
        const result = ${call};
        return input.observe(result, state);
      } catch (error) {
        return input.caught(error, state);
      }
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `nested-stage-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `nested-stage-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row.source_status, savedCall ? 5 : 0, label);
      const path = join(output, row.source ?? row.approximate_source);
      if (savedCall) assert.match(readFileSync(path, 'utf8'), /APPROXIMATE.*Reflect\.apply/);
      const recovered = (await import(pathToFileURL(path))).run;
      const faults = ['', 'read', 'outer lookup', 'earlier operand', 'middle lookup', 'inner lookup', 'property',
        'inner invoke', 'coerce', 'middle invoke', 'outer invoke', 'observe', 'status', 'status coercion',
        'response error', 'serialize response error'];
      for (const missing of [false, true]) for (const fault of faults) {
        assert.deepEqual(await observe(recovered, missing, fault, coercion),
          await observe(original, missing, fault, coercion), `${label}/${missing}/${fault}`);
        comparisons++;
      }
    }
  }
  return comparisons;
}

async function loadModulePredicate(file) {
  const dependency = join(dirname(file), 'dependency.mjs');
  writeFileSync(dependency, `import {run} from ${JSON.stringify('./' + basename(file))};
    function beforeInitialization(flag) {
      const events = [];
      const target = {get call() {
        events.push('lookup');
        return value => { events.push('invoke'); return value; };
      }};
      const probes = {get flag() { events.push('flag'); return flag; }, right() { return []; }};
      try { return {value: run(target, probes), events}; }
      catch (error) { return {tdz: error instanceof ReferenceError, events}; }
    }
    export const preInit = [beforeInitialization(false), beforeInitialization(true)];
    export let device;
    export function install(value) { device = value; }
  `);
  // Import the dependency first so run is installed in the cycle while the
  // dependency's own let binding is still in its temporal dead zone.
  const {install, preInit} = await import(pathToFileURL(dependency));
  const {run} = await import(pathToFileURL(file));
  return {run, install, preInit};
}

function observeModulePredicate({run, install}, flag, value, fault) {
  const events = [];
  const failure = new Error('sentinel');
  const at = (event, result) => {
    events.push(event);
    if (event === fault) throw failure;
    return result;
  };
  const target = {get call() {
    return at('lookup', function (argument) {
      assert.equal(this, target);
      return at('invoke', argument);
    });
  }};
  const probes = {
    get flag() { return at('flag', flag); },
    get fallback() { return at('fallback', {mode: 'on'}); },
    left() { return at('left', ['left']); },
    right() { return at('right', ['right']); },
  };
  install(value == null ? value : {get mode() { return at('mode', value); }});
  try { return {value: run(target, probes), events}; }
  catch (error) { return {fault: error === failure, events}; }
}

async function compareModulePredicateSnapshots() {
  const variants = [
    ['optional', 'device?.mode === "on"', '{kind: 1, params: []}', '{kind: 2, params: []}'],
    ['nullish', '(device ?? probes.fallback).mode === "on"', '1', '2'],
    ['effectful', 'device?.mode === "on"', '{params: probes.left()}', '{params: probes.right()}'],
  ];
  let comparisons = 0;
  for (const [name, predicate, left, right] of variants) {
    const folder = join(directory, 'module-predicate-' + name);
    mkdirSync(folder);
    const fixture = join(folder, 'reader.mjs');
    writeFileSync(fixture, `import {device} from "./dependency.mjs";
      export function run(target, probes) {
        return target.call(probes.flag && ${predicate} ? ${left} : ${right});
      }`);
    const original = await loadModulePredicate(fixture);
    assert.deepEqual(original.preInit[0].events, ['lookup', 'flag', 'invoke']);
    assert.deepEqual(original.preInit[1], {tdz: true, events: ['lookup', 'flag']});
    for (const level of [0, 1, 2]) {
      const output = join(folder, 'O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      const label = `${name}/O${level}`;
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = await loadModulePredicate(join(output, row.source));
      assert.deepEqual(recovered.preInit, original.preInit, `${label}/TDZ`);
      for (const flag of [false, true]) for (const value of [null, undefined, 'on', 'off']) {
        for (const fault of ['', 'lookup', 'flag', 'mode', 'fallback', 'left', 'right', 'invoke']) {
          assert.deepEqual(observeModulePredicate(recovered, flag, value, fault),
            observeModulePredicate(original, flag, value, fault), `${label}/${flag}/${value}/${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

async function compareInheritedLiteralPredicates() {
  const resource = '{id: 7, type: 1, params: [], bundleName: "app", moduleName: "entry"}.id';
  const lookup = `registry.context.resourceManager.getStringSync(${resource})`;
  const choice = `self.state.type === Types.QUICK_PLAY &&
      (self.state.text === ${lookup} || !StringUtils.isEmpty(self.state.subText))
    ? (self.colorModeDark && self.state.text !== ${lookup} ? "dark" : "light")
    : Color.Transparent`;
  const cases = [
    ['inherited', `return Row.backgroundColor(${choice});`],
    ['captured', `return self.observe(() => Row.backgroundColor(${choice}), Row);`],
    ['without-literal', `return Row.backgroundColor(${choice.replaceAll(resource, '7')});`],
    ['earlier-value', `const value = ${choice}; return Row.backgroundColor(value);`],
  ];
  const dependency = 'export let registry, Types, StringUtils;\n' +
    'export function set(r, t, s) { registry = r; Types = t; StringUtils = s; }';
  async function load(file) {
    const dependencyPath = join(dirname(file), 'color-dependency.mjs');
    writeFileSync(dependencyPath, dependency);
    const {set} = await import(pathToFileURL(dependencyPath));
    const {run} = await import(pathToFileURL(file));
    return {run, set};
  }
  function observe({run, set}, quick, match, empty, dark, stop, replace) {
    const events = [], fault = {};
    const at = (event, value) => {
      events.push(event);
      if (events.length === stop) throw fault;
      return value;
    };
    const row = {get backgroundColor() {
      return at('lookup color', function (value) {
        assert.equal(this, row);
        return at('invoke color', value);
      });
    }};
    const manager = {getStringSync(id) {
      assert.equal(this, manager);
      assert.equal(id, 7);
      if (replace) Object.defineProperty(row, 'backgroundColor', {value() {
        assert.equal(this, row);
        return at('invoke replacement', 'replacement');
      }});
      return at('resource', 'match');
    }};
    const state = {
      get type() { return at('type', quick ? 1 : 0); },
      get text() { return at('text', match ? 'match' : 'different'); },
      get subText() { return at('subText', empty ? '' : 'content'); },
    };
    const self = {
      get state() { return at('state', state); },
      get colorModeDark() { return at('dark mode', dark); },
      observe(callback, owner) { assert.equal(owner, row); return callback(); },
    };
    set({context: {resourceManager: manager}}, {QUICK_PLAY: 1},
      {isEmpty(value) { return at('empty', value === ''); }});
    Object.assign(globalThis, {Row: row, Color: {Transparent: 'clear'}});
    try { return {events, value: run(self)}; }
    catch (error) { assert.equal(error, fault); return {events, failed: true}; }
    finally { delete globalThis.Row; delete globalThis.Color; }
  }
  let comparisons = 0, inline, earlier;
  for (const [name, body] of cases) {
    const input = join(directory, `inherited-predicate-${name}.mjs`);
    writeFileSync(input, `import {registry, Types, StringUtils} from "./color-dependency.mjs";
      export function run(self) { ${body} }`);
    const original = await load(input);
    if (name === 'inherited') inline = observe(original, true, true, false, true, 0, true);
    if (name === 'earlier-value') earlier = observe(original, true, true, false, true, 0, true);
    for (const level of [0, 1, 2]) {
      const label = `inherited-predicate-${name}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(join(output, record.source));
      for (const quick of [false, true]) for (const match of [false, true])
      for (const empty of [false, true]) for (const dark of [false, true]) {
        const inputs = [quick, match, empty, dark];
        const expected = observe(original, ...inputs, 0, false);
        for (let stop = 0; stop <= expected.events.length; ++stop) {
          assert.deepEqual(observe(recovered, ...inputs, stop, false), observe(original, ...inputs, stop, false),
            `${label}/${inputs}/${stop}`);
          ++comparisons;
        }
        assert.deepEqual(observe(recovered, ...inputs, 0, true), observe(original, ...inputs, 0, true),
          `${label}/${inputs}/replaced`);
        ++comparisons;
      }
    }
  }
  assert.ok(inline.events.includes('invoke color') && earlier.events.includes('invoke replacement'));
  return comparisons;
}

async function compareInlineReferencePrefixes() {
  const cases = [
    ['nullish', 'log.write', 'support.get(input.key ?? "fallback")', '??'],
    ['truthy', 'log[input.logKey]', 'support.get(input.key || "fallback")', '||'],
    ['siblings', 'log.write', 'support.get(input.key ?? "fallback") + support.get(input.extra ?? "other")', '??'],
  ];
  const observe = (run, key, fault) => {
    const events = [];
    const marker = new Error(fault);
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw marker;
      return value;
    };
    const log = {get write() {
      return at('outer lookup', fault === 'noncallable' ? 5 : function (tag, value) {
        assert.equal(this, log);
        return at('outer invoke', [tag, value]);
      });
    }};
    const support = {get get() {
      return at('inner lookup', function (value) {
        assert.equal(this, support);
        return at('inner invoke', {[Symbol.toPrimitive]() { return at('coerce', String(value)); }});
      });
    }};
    const input = {
      preflight() { at('preflight'); },
      handle(error) { at('catch', error === marker); },
      get tag() { return at('tag', 'tag'); },
      get logKey() { return at('outer key', 'write'); },
      get key() {
        if (fault === 'replace') Object.defineProperty(log, 'write', {value() { return at('replacement'); }});
        return at('key', key);
      },
      get extra() { return at('extra', undefined); },
      get tail() { return at('tail', ':tail'); },
    };
    try { return {value: run(log, support, input), events}; }
    catch (error) { return {error: error === marker ? 'original' : error.name, events}; }
  };
  let comparisons = 0;
  for (const [name, callee, call, selection] of cases) {
    const source = `export function run(log, support, input) {
      try { input.preflight(); } catch (error) { input.handle(error); }
      return ${callee}(input.tag, ("start:" + ${call} + ":" + input.tail) ${selection} "missing");
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `inline-reference-prefix-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `inline-reference-prefix-${name}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const key of [undefined, null, '', 'key']) for (const fault of ['', 'preflight', 'outer key', 'outer lookup',
        'tag', 'inner lookup', 'inner invoke', 'key', 'extra', 'tail', 'coerce', 'outer invoke', 'noncallable', 'replace']) {
        assert.deepEqual(observe(recovered, key, fault), observe(original, key, fault), `${label}/${key}/${fault}`);
        comparisons++;
      }
    }
  }
  return comparisons;
}

async function loadArm(file, guarded) {
  let beforeInitialization;
  if (guarded) {
    const dependency = join(dirname(file), 'arm-names.mjs');
    writeFileSync(dependency, `import {run} from ${JSON.stringify('./' + basename(file))};
      const output = {set(key, value) { return value; }};
      const context = {resolver: {read(data) { return data; }}};
      const report = error => error instanceof ReferenceError ? 'TDZ' : error.name;
      export const beforeInitialization = [
        run(null, {context}, report, () => 4),
        run(output, {context: null}, report, () => 4),
        run(output, {context}, report, () => 4)
      ];
      export const left = 'left', right = 'right';
    `);
    ({beforeInitialization} = await import(pathToFileURL(dependency)));
  }
  const {run} = await import(pathToFileURL(file));
  return {run, beforeInitialization};
}

function observeArm(run, outputPresent, contextPresent, faults) {
  const events = [];
  const failures = new Map(faults.map(name => [name, new Error(name)]));
  const event = (name, result) => {
    events.push(name);
    if (failures.has(name)) throw failures.get(name);
    return result;
  };
  const resolver = {
    get read() {
      return event('read lookup', function (options) {
        assert.equal(this, resolver);
        event('read call');
        return {options, aliases: options.payload?.first === options.payload?.last};
      });
    },
  };
  const context = {get resolver() { return event('resolver', resolver); }};
  const host = {get context() { return event('context', contextPresent ? context : null); }};
  const target = {
    get set() {
      return event('set lookup', function (key, options) {
        assert.equal(this, target);
        return event('set call', {key, options});
      });
    },
  };
  const report = error => {
    assert.equal(error, failures.get(error.message));
    return event('report ' + error.message, 'caught');
  };
  const supplier = () => event('supplier', 4);
  try { return {value: run(outputPresent ? target : null, host, report, supplier), events}; }
  catch (error) {
    assert.equal(error, failures.get(error.message));
    return {thrown: error.message, events};
  }
}

async function compareLiteralArms() {
  const cases = [
    ['empty-array', '[]', false, false],
    ['array-operand', '[supplier()]', true, false],
    ['nested-object', '{inner: supplier()}', true, false],
    ['retained-allocation', '{first: retained, last: retained}', false, true],
  ];
  let comparisons = 0;
  for (const [name, payload, guarded, retain] of cases) {
    const folder = join(directory, 'literal-arm-' + name);
    mkdirSync(folder);
    const source = join(folder, 'entry.mjs');
    writeFileSync(source, `${guarded ? 'import {left, right} from "./arm-names.mjs";' : ''}
      export function run(output, host, report, supplier) {
        ${retain ? 'const retained = [];' : ''}
        try {
          return output?.set("caption", host.context?.resolver.read({
            tag: 20, kind: 100, payload: ${payload},
            left: ${guarded ? 'left' : '1'}, right: ${guarded ? 'right' : '2'}
          }));
        } catch (error) { return report(error); }
      }`);
    const original = await loadArm(source, guarded);
    if (guarded) assert.deepEqual(original.beforeInitialization, [undefined, undefined, 'TDZ']);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const output = join(folder, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        '--target-api-sub-version=beta3', `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = await loadArm(join(output, row.source), guarded);
      assert.deepEqual(recovered.beforeInitialization, original.beforeInitialization, `${label}/TDZ`);
      for (const outputPresent of [false, true]) for (const contextPresent of [false, true]) {
        for (const faults of [[], ['set lookup'], ['context'], ['resolver'], ['read lookup'],
          ['supplier'], ['read call'], ['set call'], ['read call', 'report read call']]) {
          assert.deepEqual(observeArm(recovered.run, outputPresent, contextPresent, faults),
            observeArm(original.run, outputPresent, contextPresent, faults), `${label}/${faults}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

async function compareForwardedPredicateInputs() {
  let comparisons = 0;
  for (const optimization of [1, 2]) for (const [name, selection] of [
    ['one-read', "data?.value"],
    ['nested-read', "data?.detail?.value"],
  ]) {
    const source = `export async function run(provider, data, choose, token, payload) {
      return await provider.update(token, false, payload, "", choose ? ${selection} || "" : "");
    }`;
    const input = join(directory, 'forwarded-predicate-' + name + '.js');
    writeFileSync(input, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const api of [12, 18, 24]) {
      const label = 'forwarded-predicate-' + name + '-API' + api;
      const output = join(directory, label + '-O' + optimization), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      const token = {}, payload = {}, failure = {};
      const hostile = {[Symbol.toPrimitive]() { assert.fail('unexpected conversion'); }};
      const observe = async (run, choose, base, value, fault) => {
        const log = [];
        const event = action => {
          log.push(action);
          if (action === fault) throw failure;
        };
        const provider = {
          get update() {
            event('member lookup');
            return function (actualToken, flag, actualPayload, empty, argument) {
              assert.equal(this, provider);
              assert.equal(actualToken, token);
              assert.equal(actualPayload, payload);
              assert.equal(flag, false);
              assert.equal(empty, '');
              event('invoke');
              return fault === 'reject' ? Promise.reject(failure) : Promise.resolve(argument);
            };
          },
        };
        const leaf = {
          get value() {
            event('value');
            Object.defineProperty(provider, 'update', {value() { assert.fail('member was looked up again'); }});
            return value;
          },
        };
        const data = base === 'absent' ? null : name === 'one-read' ? leaf : {
          get detail() {
            event('detail');
            return base === 'missing-detail' ? undefined : leaf;
          },
        };
        try { return [await run(provider, data, choose, token, payload), log]; }
        catch (error) { assert.equal(error, failure); return [error, log]; }
      };
      for (const choose of [false, true]) for (const base of ['absent', 'missing-detail', 'present']) {
        for (const value of [undefined, null, false, 0, -0, NaN, '', 'ready', hostile]) {
          for (const fault of ['', 'member lookup', 'detail', 'value', 'invoke', 'reject']) {
            assert.deepEqual(await observe(recovered, choose, base, value, fault),
              await observe(original, choose, base, value, fault), `${label}/${base}/${fault}`);
            comparisons++;
          }
        }
      }
    }
  }
  return comparisons;
}

async function compareNestedPhiProducerArms() {
  const expressions = {
    and: 'data?.code === 4 && data?.name === "ready"',
    or: 'data?.code === 4 || data?.name === "ready"',
    nested: 'data?.info?.code === 4 && data?.info?.name === "ready"',
    ternary: 'data?.code === 4 ? data?.name === "ready" : false',
    coercing: 'data?.code == 4 && data?.name != ""',
  };
  let comparisons = 0;
  for (const [name, expression] of Object.entries(expressions)) {
    const source = `export async function run(provider, data, token, payload) {
      return await provider.update(token, data?.short, ${expression}, payload);
    }`;
    const input = join(directory, 'nested-phi-' + name + '.js');
    writeFileSync(input, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const api of [12, 18, 24]) for (const level of [0, 1, 2]) {
      const label = `nested-phi-${name}-API${api}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      const token = {}, payload = {}, failure = {};
      async function observe(run, base, code, status, fault) {
        const events = [];
        const event = key => {
          events.push(key);
          if (key === fault) throw failure;
        };
        const provider = {
          get update() {
            event('lookup');
            return function (actualToken, short, value, actualPayload) {
              assert.equal(this, provider);
              assert.equal(actualToken, token);
              assert.equal(actualPayload, payload);
              event('call');
              return fault === 'reject' ? Promise.reject(failure) : Promise.resolve([short, value]);
            };
          },
        };
        const leaf = {
          get code() {
            event('code');
            return code === 'object' ? {[Symbol.toPrimitive]() { event('coerce'); return 4; }} : code;
          },
          get name() { event('name'); return status; },
        };
        const data = base === 'absent' ? null : {
          get short() {
            event('short');
            Object.defineProperty(provider, 'update', {value() { assert.fail('member was looked up again'); }});
            return 'short';
          },
          get code() { return leaf.code; },
          get name() { return leaf.name; },
          get info() { event('info'); return base === 'absent-info' ? null : leaf; },
        };
        try { return [await run(provider, data, token, payload), events]; }
        catch (error) { assert.equal(error, failure); return [error, events]; }
      }
      for (const base of ['absent', 'absent-info', 'present']) for (const code of [undefined, 3, 4, 'object']) {
        for (const status of [undefined, '', 'ready']) {
          for (const fault of ['', 'lookup', 'short', 'info', 'code', 'name', 'coerce', 'call', 'reject']) {
            assert.deepEqual(await observe(recovered, base, code, status, fault),
              await observe(original, base, code, status, fault), `${label}/${base}/${fault}`);
            comparisons++;
          }
        }
      }
    }
  }
  return comparisons;
}

async function compareProjectedLiteralPhiArms() {
  const calls = {
    optional: 'service.notify(this.agent()?.transform(this.target, {key: this.tag}));',
    conditional: 'service.notify(flag ? this.agent().transform(this.target, {key: this.tag}) : undefined);',
    later: 'service.notify(this.agent()?.transform(this.target, {key: this.tag}), this.tail);',
    optionalOuter: 'service?.notify(this.agent()?.transform(this.target, {key: this.tag}));',
  };
  let comparisons = 0;
  for (const [name, call] of Object.entries(calls)) {
    const source = `export function configure(base) {
      return class Worker extends base {
        constructor(...args) {
          super(...args);
          this.run = (service, flag) => {
            try { if (service !== null && service !== undefined) { ${call} } }
            catch (error) { return this.fail(error); }
          };
        }
      };
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).configure;
    const input = join(directory, `projected-literal-${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 18, 24]) for (const opt of [0, 1, 2]) {
      const label = `projected-literal-${name}-api${api}-O${opt}`;
      const output = join(directory, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, record.source)))).configure;
      const failure = {};
      function observe(configure, receiver, present, flag, fault) {
        const events = [];
        const event = key => {
          events.push(key);
          if (fault === key) throw failure;
        };
        const target = {};
        let instance;
        const service = {
          get notify() {
            event('lookup');
            return function (...args) {
              assert.equal(this, service);
              event('notify');
              events.push(args);
            };
          },
        };
        const inner = {
          get transform() {
            event('transform lookup');
            return function (actualTarget, config) {
              assert.equal(this, inner);
              assert.equal(actualTarget, target);
              event('transform');
              return config;
            };
          },
        };
        class Base {
          agent() {
            assert.equal(this, instance);
            event('agent');
            Object.defineProperty(service, 'notify', {value() { assert.fail('member looked up again'); }});
            return present ? inner : null;
          }
          get target() { assert.equal(this, instance); event('target'); return target; }
          get tag() { assert.equal(this, instance); event('tag'); return 'tag'; }
          get tail() { assert.equal(this, instance); event('tail'); return 'tail'; }
          fail(error) {
            assert.equal(this, instance);
            // A conditional non-optional call can throw its own TypeError.
            if (error !== failure) assert.ok(!present && flag && name === 'conditional' && error instanceof TypeError);
            events.push(error === failure ? 'caught original' : 'caught TypeError');
            return 'caught';
          }
        }
        instance = new (configure(Base))();
        const input = receiver === 'object' ? service : receiver === 'null' ? null : undefined;
        return [instance.run(input, flag), events];
      }
      for (const receiver of ['object', 'null', 'undefined']) for (const present of [false, true]) {
        for (const flag of [false, true]) for (const fault of ['', 'lookup', 'agent', 'transform lookup',
          'target', 'tag', 'transform', 'tail', 'notify']) {
          assert.deepEqual(observe(recovered, receiver, present, flag, fault),
            observe(original, receiver, present, flag, fault), `${label}/${receiver}/${present}/${flag}/${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

async function compareNestedReferencePrefixes() {
  function observe(run, selected, mask, fault) {
    const events = [];
    const marker = {};
    const at = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const target = {get finish() {
      return at('outer getter', function (value) {
        assert.equal(this, target);
        return at('outer call', value);
      });
    }};
    let flag = 0, base = 0;
    const input = {
      get selected() {
        Object.defineProperty(target, 'finish', {value: () => at('late reference', null)});
        return at('selected', selected);
      },
      get flag() { return at('flag ' + flag, Boolean(mask & (1 << flag++))); },
      get fallback() { return at('fallback', -1); },
      get curve() { return at('curve', 'linear'); },
    };
    const effect = {get animate() {
      return at('animate getter', function (fields) {
        assert.equal(this, effect);
        return at('animate call', [Object.keys(fields), Object.values(fields)]);
      });
    }};
    const nested = {
      get effect() { return at('effect ' + base++, effect); },
      get combine() {
        return at('combine getter', function (left, right) {
          assert.equal(this, nested);
          assert.equal(left, effect);
          return at('combine call', right);
        });
      },
    };
    try {
      return {events, value: run(target, input, nested)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, thrown: fault};
    }
  }

  let comparisons = 0;
  for (const count of [1, 2, 3]) {
    const fields = Array.from({length: count}, (_, i) => `key${i}: input.flag ? ${i + 1} : ${i + 5}`);
    fields.push('curve: input.curve');
    const source = `export function run(target, input, nested) {
      return target.finish(input.selected ? nested.combine(nested.effect,
        nested.effect.animate({${fields.join(', ')}})) : input.fallback);
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `scoped-reference-fields-${count}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `scoped-reference-fields-${count}-O${opt}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const selected of [false, true]) for (let mask = 0; mask < 1 << count; ++mask) {
        const trace = observe(original, selected, mask, '');
        for (const fault of ['', ...trace.events]) {
          assert.deepEqual(observe(recovered, selected, mask, fault), observe(original, selected, mask, fault),
            `${label}/${selected}/${mask}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareCompletedLiteralArguments() {
  const later = '{scale: style.scale, group: style.group, shade: style.shade, item: inner.apply({summary: value?.nested?.name})}';
  const cases = [
    ['saved-call', 'const previous = {item: inner.apply({summary: value ? value.nested.name : 0})};',
      'previous', false],
    ['saved-siblings', 'const previous = {mark: style.mark, item: inner.apply({summary: value ? value.nested.name : 0}), tail: style.shade};',
      'style.group, previous', false],
    ['shared-call', 'const previous = {item: inner.apply({summary: value ? value.nested.name : 0})};',
      'previous, previous', false],
    ['completed', 'const previous = {origin: value?.first};', `${later}, previous`, false],
    ['completed-nested', 'const previous = {origin: {item: value?.first}, mark: style.mark};', `${later}, previous`, false],
    ['completed-siblings', 'const previous = {origin: value?.first}; const other = {item: value?.nested?.name};',
      `${later}, previous, other`, false],
    ['unfinished', 'const previous = value?.first;', `{origin: previous, mark: style.mark}, ${later}`, true],
  ];
  const observe = (run, present, failure) => {
    const events = [];
    const marker = Symbol('original failure');
    const at = (name, result) => {
      events.push(name);
      if (events.length === failure) throw marker;
      return result;
    };
    const replaced = () => assert.fail('the member was read after its argument effects');
    const outer = {get open() {
      return at('outer lookup', function (...values) {
        assert.equal(this, outer);
        if (values.length === 2) events.push(values[0] === values[1] ? 'same object' : 'distinct values');
        return at('outer invoke', values);
      });
    }};
    const inner = {get apply() {
      return at('inner lookup', function (item) {
        assert.equal(this, inner);
        return at('inner invoke', item.summary);
      });
    }};
    const style = {
      get scale() {
        Object.defineProperty(outer, 'open', {value: replaced});
        return at('scale', 1);
      },
      get group() { return at('group', 2); },
      get shade() { return at('shade', 3); },
      get mark() { return at('mark', 4); },
    };
    let nestedReads = 0;
    const value = present ? {
      get first() { return at('first', 'earlier'); },
      get nested() {
        // In the siblings case the first read belongs to the earlier literal.
        const afterLookup = events.includes('inner lookup');
        return at('nested', {get name() {
          if (afterLookup) Object.defineProperty(inner, 'apply', {value: replaced});
          return at('name', ++nestedReads);
        }});
      },
    } : null;
    try { return {events, result: run(outer, inner, style, value)}; }
    catch (error) { assert.equal(error, marker); return {events, threw: true}; }
  };
  let comparisons = 0;
  for (const [name, setup, args, delayed] of cases) {
    const source = `export function run(outer, inner, style, value) {
      ${setup}
      return outer.open(${args});
    }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const present of [false, true]) {
        const {events} = observe(original, present, 0);
        if (events.includes('mark')) assert.equal(events.indexOf('mark') > events.indexOf('outer lookup'), delayed);
        for (let failure = 0; failure <= events.length; ++failure) {
          assert.deepEqual(observe(recovered, present, failure), observe(original, present, failure), label);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function comparePhasedLiteralChildren() {
  const payload = `{kind: "result", items: [{tag: "box", data: {
    options: {template: cfg.mode, upload: cfg.upload(cfg.source.mode), file: value?.id,
      theme: cfg.theme(), layers: [[1, 2]]},
    empty: [], notes: [{kind: "note", code: value?.code}]
  }}]}`;
  const observe = async (run, present, failure, reject) => {
    const events = [];
    const marker = Symbol('event failed');
    const at = (name, result) => {
      events.push(name);
      if (events.length === failure) throw marker;
      return result;
    };
    const replaced = () => assert.fail('Callee was reevaluated');
    const service = {get send() {
      return at('send lookup', function (argument, mode) {
        assert.equal(this, service);
        assert.equal(mode, 'done');
        return at('send', argument);
      });
    }};
    const api = {
      async service() {
        assert.equal(this, api);
        at('load service');
        if (reject) throw marker;
        return service;
      },
      handle(error) { assert.equal(error, marker); events.push('catch'); return 'caught'; },
    };
    const cfg = {
      prepare() { assert.equal(this, cfg); return at('prepare'); },
      get mode() {
        Object.defineProperty(service, 'send', {value: replaced});
        return at('mode', 'template');
      },
      get upload() {
        return at('upload lookup', function (value) {
          assert.equal(this, cfg);
          return at('upload', value);
        });
      },
      get source() {
        Object.defineProperty(cfg, 'upload', {value: replaced});
        return at('source', {get mode() { return at('source mode', 3); }});
      },
      theme() { assert.equal(this, cfg); return at('theme', 'dark'); },
    };
    const value = present ? {get id() { return at('id', 7); }, get code() { return at('code', 8); }} : null;
    return {events, result: await run(api, cfg, value)};
  };
  let comparisons = 0;
  for (const [name, setup] of [['nested-children', ''], ['later-construction', 'cfg.prepare();']]) {
    const source = `export async function run(api, cfg, value) {
      try {
        const service = await api.service();
        ${setup}
        return service.send(${payload}, "done");
      } catch (error) { return api.handle(error); }
    }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const present of [false, true]) {
        const {events} = await observe(original, present, 0, false);
        if (setup) assert.ok(events.indexOf('prepare') < events.indexOf('send lookup'));
        for (let failure = 0; failure <= events.length; ++failure) {
          assert.deepEqual(await observe(recovered, present, failure, false),
            await observe(original, present, failure, false), label);
          ++comparisons;
        }
        assert.deepEqual(await observe(recovered, present, 0, true), await observe(original, present, 0, true), label);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

async function compareNestedAccessorArguments() {
  const item = `{
    get resource() { return input.get(this.payload); },
    set resource(value) { input.set(this.payload, value); },
    payload: input.payload,
  }`;
  const cases = [
    ['array', '', `{enabled: input.enabled && input.active, items: [${item}]}`],
    ['nested', '', `{box: {enabled: input.enabled && input.active, items: [{item: ${item}}]}}`],
    ['with-method', '', `{enabled: input.enabled && input.active, items: [{
      get resource() { return input.get(this.payload); },
      action(value) { return input.set(this.payload, value); },
      payload: input.payload,
    }]}`],
    ['retained', `const items = [${item}];`, '{enabled: input.enabled && input.active, items}'],
  ];
  const observe = (run, enabled, active, fail) => {
    const events = [];
    const failure = Symbol('injected');
    const event = (name, value) => {
      events.push(name);
      if (name === fail) throw failure;
      return value;
    };
    const target = {get finish() {
      return event('lookup', function (id, options) {
        assert.equal(this, target);
        assert.equal(id, 17);
        event('call');
        const box = options.box ?? options;
        const child = box.items[0].item ?? box.items[0];
        const shape = Object.getOwnPropertyDescriptor(child, 'resource');
        assert.ok(shape.get && shape.enumerable && shape.configurable);
        const read = child.resource;
        const write = shape.set ? (child.resource = 11) : child.action(11);
        return [box.enabled, read, write, !!shape.set, Object.keys(child)];
      });
    }};
    const input = {
      get enabled() { return event('enabled', enabled); },
      get active() { return event('active', active); },
      get payload() {
        Object.defineProperty(target, 'finish', {
          get() { return event('replacement lookup', () => event('replacement')); },
          configurable: true,
        });
        return event('payload', 5);
      },
      get(value) { assert.equal(this, input); return event('getter body', value + 23); },
      set(current, value) { assert.equal(this, input); return event('setter body', current + value); },
    };
    try { return {events, result: run(target, input, 17)}; }
    catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  };
  let comparisons = 0;
  for (const [name, setup, argument] of cases) {
    const source = `export function run(target, input, id) {
      ${setup}
      return target.finish(id, ${argument});
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `nested-accessors-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `nested-accessors-${name}-O${opt}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const enabled of [false, true]) for (const active of [false, true]) {
        const {events} = observe(original, enabled, active);
        if (name === 'retained') {
          assert.deepEqual(events.slice(0, 2), ['payload', 'replacement lookup']);
        } else {
          assert.equal(events[0], 'lookup');
          assert.ok(events.indexOf('call') < events.indexOf('getter body'));
          assert.equal(events.includes('active'), enabled);
          assert.equal(events.includes('replacement'), false);
        }
        for (const fail of [undefined, ...events]) {
          assert.deepEqual(observe(recovered, enabled, active, fail), observe(original, enabled, active, fail),
            `${label}/${enabled}/${active}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareConditionalMemberArms() {
  const getter = 'get resource() { return input.read(this.payload); }';
  const methods = [
    ['getter', getter],
    ['accessor', getter + ', set resource(value) { input.write(this.payload, value); }'],
    ['method', getter + ', action(value) { return input.write(this.payload, value); }'],
  ];
  const observe = (run, plain, missing, fail) => {
    const events = [];
    const failure = new Error('injected');
    const event = (name, value) => {
      events.push(name);
      if (name === fail) throw failure;
      return value;
    };
    const target = {get consume() {
      return event('lookup', function (value) {
        assert.equal(this, target);
        event('invoke');
        if (typeof value === 'string') return value;
        const descriptor = Object.getOwnPropertyDescriptor(value, 'resource');
        assert.ok(descriptor.get && descriptor.enumerable && descriptor.configurable);
        const result = value.resource;
        if (descriptor.set) value.resource = 11;
        else if (value.action) value.action(11);
        return [result, value.payload, Object.keys(value)];
      });
    }};
    const input = {
      get plain() {
        Object.defineProperty(target, 'consume', {
          get() { return event('replacement lookup', () => event('replacement call')); },
        });
        return event('select', plain);
      },
      get text() { return event('text', 'text'); },
      get parameters() {
        return event('parameters', missing ? null : {get 0() { return event('index', 3); }});
      },
      get fallback() { return event('fallback', 5); },
      read(payload) { assert.equal(this, input); return event('getter body', payload[1]); },
      write(payload, value) {
        assert.equal(this, input);
        assert.deepEqual(payload, ['text', missing ? 5 : 3]);
        return event('write body', value);
      },
    };
    const call = (callback, receiver) => {
      assert.equal(receiver, target);
      return callback();
    };
    try { return {events, value: run(target, input, call)}; }
    catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  };
  let comparisons = 0;
  for (const [name, members] of methods) {
    const source = `export function run(target, input, observe) {
      return observe(() => target.consume(input.plain ? input.text : {
        ${members}, payload: null, note: 'value',
        payload: [input.text, input.parameters?.[0] || input.fallback],
      }), target);
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `conditional-member-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `conditional-member-${name}-O${opt}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const plain of [true, false]) for (const missing of [false, true]) {
        const {events} = observe(original, plain, missing);
        assert.deepEqual(events.slice(0, 2), ['lookup', 'select']);
        assert.equal(events.includes('replacement lookup'), false);
        assert.equal(events.includes('parameters'), !plain);
        if (!plain) assert.ok(events.indexOf('invoke') < events.indexOf('getter body'));
        for (const failure of [undefined, ...events]) {
          assert.deepEqual(observe(recovered, plain, missing, failure), observe(original, plain, missing, failure),
            `${label}/${plain}/${missing}/${failure}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareRetainedNullishInputs() {
  const cases = [
    ['array', 'let a,b; if (choice) { a=report.left(); b=report.middle(); }',
      'target.add([factory.make(id, a ?? "A", b ?? "B")])'],
    ['object', `let a,b,c;
      if (choice === 1) { a=report.left(); b=report.middle(); c=report.right(); }
      else if (choice === 2) { a=report.right(); b=report.left(); c=report.middle(); }`,
      'target.box.add({arg: factory.make(id, a ?? "A", b ?? "B", c ?? "C")})'],
    ['inline', '',
      'target.box.add({arg: factory.make(id, (choice ? report.left() : report.right()) ?? report.emptyA(), (choice ? report.middle() : report.left()) ?? report.emptyB())})'],
    ['mixed', 'let a; if (choice) a=report.left();',
      'target.add([factory.make(id, a ?? report.emptyA(), (choice ? report.middle() : report.right()) ?? report.emptyB())])'],
  ];
  const observe = (run, choice, input, interrupt) => {
    const events = [];
    const injected = new Error('injected');
    let revision = 0;
    const event = (name, value, ...args) => {
      events.push([name, ...args]);
      if (events.length === interrupt) throw injected;
      return value;
    };
    const makeOuter = surface => function (value) {
      assert.equal(this, surface);
      return event('outer invoke', value, value);
    };
    const getOuter = surface => {
      const saved = revision;
      return event('outer lookup', function (value) {
        event('outer revision', undefined, saved);
        return Reflect.apply(makeOuter(surface), this, [value]);
      }, saved);
    };
    const box = {get add() { return getOuter(box); }};
    const target = {
      get add() { return getOuter(target); },
      get box() { return event('box', box); },
    };
    const factory = {get make() {
      const saved = revision;
      return event('factory lookup', function (id, ...args) {
        assert.equal(this, factory);
        ++revision;
        return event('factory invoke', [id, ...args], saved);
      }, saved);
    }};
    const report = Object.fromEntries(
      ['left', 'middle', 'right', 'emptyA', 'emptyB'].map((name, i) =>
        [name, function () {
          assert.equal(this, report);
          return event(name, i < 3 ? input[i] : name, ++revision);
        }]));
    try { return {events, value: run(target, factory, 5, choice, report)}; }
    catch (error) {
      assert.equal(error, injected);
      return {events, threw: true};
    }
  };
  let comparisons = 0;
  for (const [name, prefix, call] of cases) {
    const source = `export function run(target, factory, id, choice, report) {
      ${prefix}
      return ${call};
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `retained-nullish-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `retained-nullish-${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${output} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const choice of [0, 1, 2]) for (const values of [[null, undefined, ''], [false, 0, 8]]) {
        const expected = observe(original, choice, values);
        if (choice === 1 && name !== 'mixed') {
          const operations = expected.events.map(([event]) => event);
          assert.equal(operations.indexOf('left') < operations.indexOf('outer lookup'), name !== 'inline');
        }
        for (let interrupt = 0; interrupt <= expected.events.length; ++interrupt) {
          assert.deepEqual(observe(recovered, choice, values, interrupt),
            observe(original, choice, values, interrupt), `${name}/O${opt}/${choice}/${interrupt}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareReplayedFieldReferences() {
  const title = 'constants.title(state?.status, state?.type)';
  const allowed = 'state.on === 1 || state.on === 2 && target.code === constants.local && state.service?.active';
  const normal = '!target.stock && target.mode !== constants.air && !constants.loading(target.mode) && !target.enabled && !target.spinner';
  const fallback = 'target.enabled && state.id !== target.enabled && constants.using(target.mode) && !target.spinner';
  const variants = [
    {name: 'inline', prefix: '', value: title, no: '{id: 5, params: []}'},
    {name: 'scalar', prefix: '', value: title, no: '0'},
    {name: 'earlier', prefix: `const saved = ${title};`, value: 'saved', no: '{id: 5, params: []}'},
  ];
  function observe(run, {on = 1, service = true, stock = false, air = false,
    enabled = 0, spinner = false, id = 1, loading = false, using = true}, failAt = 0) {
    const events = [];
    const fault = {};
    const step = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw fault;
      return value;
    };
    let changed = false;
    const target = {
      get call() {
        const name = step('target lookup', changed ? 'replacement invoke' : 'target invoke');
        return function (row, options) {
          assert.equal(this, target);
          assert.equal(row, 10);
          return step(name, JSON.stringify(options));
        };
      },
      get code() { return step('code', 10); },
      get stock() { return step('stock', stock); },
      get mode() { return step('mode', air ? 'air' : 'on'); },
      get enabled() { return step('enabled', enabled); },
      get spinner() { return step('spinner', spinner); },
      get update() { return step('update', true); },
    };
    const state = {
      get status() {
        Object.defineProperty(constants, 'title', {value() { assert.fail('repeated title lookup'); }});
        return step('status', 'open');
      },
      get type() { return step('type', 'local'); },
      get on() { return step('on', on); },
      get service() { return step('service', service ? {get active() { return step('active', true); }} : null); },
      get id() { return step('id', id); },
    };
    const constants = {
      normal: 'normal', local: 10, air: 'air',
      get title() {
        return step('title lookup', function(status, type) {
          assert.equal(this, constants);
          changed = true;
          return step('title invoke', status + type);
        });
      },
      loading() { assert.equal(this, constants); return step('loading', loading); },
      using() { assert.equal(this, constants); return step('using', using); },
    };
    try { return {events, result: run(target, state, 10, constants)}; }
    catch (error) { assert.equal(error, fault); return {events, threw: true}; }
  }
  let comparisons = 0;
  for (const {name, prefix, value, no} of variants) {
    const source = `export function run(target, state, row, constants) {
      ${prefix}
      return target.call(row, {title: ${value}, type: constants.normal,
        opacity: (${allowed}) && ((${normal}) || (${fallback})) ? 1 : ${no},
        bg: {id: 8, params: []}, update: target.update});
    }`;
    const input = join(directory, `replayed-field-${name}.mjs`);
    writeFileSync(input, source);
    const {run: original} = await import(pathToFileURL(input));
    for (const opt of [0, 1, 2]) {
      const label = `replayed-field-${name}-O${opt}`;
      const output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label}: ${JSON.stringify(row?.source_failure)}`);
      const {run: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const scenario of [
        {}, {on: 0}, {on: 2}, {on: 2, service: false}, {stock: true}, {air: true, enabled: 2},
        {enabled: 2, id: 2}, {loading: true}, {spinner: true}, {enabled: 2, using: false},
      ]) {
        const expected = observe(original, scenario);
        assert.equal(expected.events.at(-1), name === 'earlier' ? 'replacement invoke' : 'target invoke');
        for (let failAt = 0; failAt <= expected.events.length; ++failAt) {
          assert.deepEqual(observe(recovered, scenario, failAt), observe(original, scenario, failAt),
            `${label}/${JSON.stringify(scenario)}/${failAt}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareLiteralWriteback() {
  const variants = {
    named: 'input.item ?? (input.item = false)',
    computed: 'input[key] ?? (input[key] = false)',
    dynamic: 'input.item ?? (input.item = produce())',
    sequence: 'input.item ?? (input.item = false, input.tail = false, false)',
    assignSelected: 'input.item = (input.item ?? false)',
    assignComputed: 'input[key] = (input[key] ?? false)',
  };
  function observe(run, initial, fault) {
    const trace = [];
    const marker = {};
    const event = (name, value) => {
      trace.push([name, value]);
      if (name === fault) throw marker;
      return value;
    };
    let stored = initial;
    let tail = 'tail';
    const target = {
      get send() {
        event('lookup');
        return function (row) {
          assert.equal(this, target);
          return event('invoke', row);
        };
      },
    };
    const input = {
      get first() {
        Object.defineProperty(target, 'send', {value: () => assert.fail('method read was repeated')});
        return event('first');
      },
      get item() { return event('read', stored); },
      set item(value) { event('write', value); stored = 'setter result'; },
      get tail() { return event('tail', tail); },
      set tail(value) { event('write tail', value); tail = value; },
    };
    const key = {[Symbol.toPrimitive]() { return event('key', 'item'); }};
    let result;
    try { result = run(target, input, key, () => event('produce', 17)); }
    catch (error) { assert.equal(error, marker); result = 'threw'; }
    return {trace, result, stored, tail};
  }
  let comparisons = 0;
  for (const [name, expression] of Object.entries(variants)) {
    const source = `export function run(target, input, key, produce) {
      return target.send({ fixed: 'tag', first: input.first ?? 'fallback',
        item: ${expression}, tail: input.tail ?? 'empty' });
    }`;
    const {run: original} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const input = join(directory, `writeback-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `writeback-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, row.source)));
      for (const initial of [undefined, null, 0, 'present'])
        for (const fault of ['', 'lookup', 'first', 'key', 'read', 'produce', 'write', 'write tail', 'tail', 'invoke']) {
          assert.deepEqual(observe(run, initial, fault), observe(original, initial, fault), `${label}/${initial}/${fault}`);
          ++comparisons;
        }
    }
  }
  return comparisons;
}

try {
  if (mode === 'completed-literals') {
    console.log(`Completed literal arguments: ${await compareCompletedLiteralArguments()} behavior comparisons passed`);
    console.log(`Nested accessor arguments: ${await compareNestedAccessorArguments()} behavior comparisons passed`);
    console.log(`Conditional member arms: ${await compareConditionalMemberArms()} behavior comparisons passed`);
    console.log(`Retained nullish inputs: ${await compareRetainedNullishInputs()} behavior comparisons passed`);
    console.log(`Literal writeback: ${await compareLiteralWriteback()} behavior comparisons passed`);
  } else if (mode === 'phased-children') {
    console.log(`Phased literal children: ${await comparePhasedLiteralChildren()} behavior comparisons passed`);
  } else await compareNestedLiteralReferences();
} finally {
  rmSync(directory, {recursive: true, force: true});
}

async function compareNestedLiteralReferences() {
  const replayedFields = await compareReplayedFieldReferences();
  const nestedPrefixes = await compareNestedReferencePrefixes();
  const projectedLiteralArms = await compareProjectedLiteralPhiArms();
  const nestedPhiArms = await compareNestedPhiProducerArms();
  const forwardedPredicates = await compareForwardedPredicateInputs();
  const literalArms = await compareLiteralArms();
  const inlineReferences = await compareInlineReferencePrefixes();
  const stagedCopies = await compareStagedCopyArms();
  const nestedStages = await compareNestedStages();
  const nestedConstruction = await compareNestedConstructionOperands();
  const modulePredicates = await compareModulePredicateSnapshots();
  const inheritedPredicates = await compareInheritedLiteralPredicates();
  let comparisons = await compareConstruction();
  for (const [name, argument] of Object.entries(argumentsByShape)) {
    const awaited = name !== 'nativeChild';
    const discarded = name.startsWith('discarded');
    const member = name === 'discardedComputed' ? 'target[cfg.key(cfg.request)]' : 'target.load';
    const source = `export ${awaited ? 'async ' : ''}function run(target, cfg, mode) {
      try {
        ${name === 'callbacks' ? 'const saved = cfg.prepare();' : ''}
        return ${awaited ? 'await ' : ''}${member}(${argument});
      } catch (error) { return target.error(error); }
    }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      const faults = discarded
        ? ['', 'request', 'key', 'lookup', 'url', 'first predicate', 'discard',
          'second predicate', 'third predicate', 'mode', 'fallback', 'tail', 'trailing', 'invoke', 'reject']
        : ['', 'lookup', 'url', 'kind', 'mode', 'fallback', 'tail', 'vertical', 'big',
          'small', 'end', 'prepare', 'optional', 'register', 'hit', 'invoke', 'reject'];
      for (const mode of discarded ? [0, 1, 2, 3] : [0, 1]) for (const fault of faults) {
        assert.deepEqual(await observe(recovered, mode, fault), await observe(original, mode, fault),
          `${label} ${mode} ${fault}`);
        comparisons++;
      }
    }
  }
  console.log(`Projected literal Phi arms: ${projectedLiteralArms} behavior comparisons passed`);
  console.log(`Nested Phi producer arms: ${nestedPhiArms} behavior comparisons passed`);
  console.log(`Forwarded predicate inputs: ${forwardedPredicates} behavior comparisons passed`);
  console.log(`Native literal arm ownership: ${literalArms} behavior comparisons passed`);
  console.log(`Nested literal call reference: ${comparisons} behavior comparisons passed`);
  console.log(`Nested reference prefixes: ${nestedPrefixes} behavior comparisons passed`);
  console.log(`Nested construction operands: ${nestedConstruction} behavior comparisons passed`);
  console.log(`Staged copy arms: ${stagedCopies} behavior comparisons passed`);
  console.log(`Nested stage references: ${nestedStages} behavior comparisons passed`);
  console.log(`Inline reference prefixes: ${inlineReferences} behavior comparisons passed`);
  console.log(`Guarded module predicates: ${modulePredicates} behavior comparisons passed`);
  console.log(`Inherited literal predicates: ${inheritedPredicates} behavior comparisons passed`);
  console.log(`Replayed field references: ${replayedFields} behavior comparisons passed`);
}
