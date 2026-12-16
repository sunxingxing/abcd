// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-conditional-argument-keep-edges-'));
const arm = (name, convert) => `(state.${name}?.title || "") + ` +
  (convert ? `String(state.${name}?.index || 0)` : `(state.${name}?.index || 0)`);
const condition = convert => `state.first ? ${arm('first', convert)} : ${arm('second', convert)}`;
const fixtures = {
  direct: `Text.create(${condition(true)});`,
  captured: `return mode => { Text.create(${condition(true)}); if (mode) Text.width(10); };`,
  withoutConversion: `Text.create(${condition(false)});`,
};

function observe(run, captured, selected, mode, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  let replacement = false;
  const text = {
    get create() {
      event('lookup');
      const name = replacement ? 'replacement' : 'create';
      return function (value) { assert.equal(this, text); event(name); events.push(value); };
    },
    width(size) { assert.equal(this, text); event('width'); events.push(size); },
  };
  const object = {
    get title() { return event('title', mode === 'empty' ? '' : `${selected}:`); },
    get index() {
      return event('index', mode === 'empty' ? 0 : {
        [Symbol.toPrimitive](hint) { return event(`coerce ${hint}`, 7); },
      });
    },
  };
  const reads = {first: 0, second: 0};
  const read = name => {
    replacement = true;
    const count = ++reads[name];
    const available = name === selected && (mode !== 'changes' || count !== 2);
    return event(`${name} ${count}`, available ? object : null);
  };
  const state = {get first() { return read('first'); }, get second() { return read('second'); }};
  const previous = Object.getOwnPropertyDescriptor(globalThis, 'Text');
  Object.defineProperty(globalThis, 'Text', {value: text, configurable: true});
  try {
    const result = run(state);
    if (captured) result(mode !== 'empty');
    return {events};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  } finally {
    if (previous) Object.defineProperty(globalThis, 'Text', previous);
    else delete globalThis.Text;
  }
}

const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

async function checkComputedSnapshotOperands() {
  const bases = {
    conditional: '(flag ? data.left : data.right)',
    fallback: '(data.left || data.right)',
  };
  function observeCall(run, flag, shape, failAt) {
    const events = [];
    const failure = new Error('original operation');
    const event = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw failure;
      return value;
    };
    const sink = {get log() {
      return event('lookup', function (label, result) {
        assert.equal(this, sink);
        assert.equal(label, 'tag');
        return event('call', result);
      });
    }};
    const row = {get kind() { return event('kind', shape === 'other' ? 1 : 2); }};
    const table = {get entry() { return event('index', shape === 'empty' ? null : row); }};
    const base = (name, value) => {
      Object.defineProperty(sink, 'log', {value() { assert.fail('repeated callee lookup'); }});
      return event(name, value);
    };
    const key = name => event(name, {
      [Symbol.toPrimitive](hint) {
        assert.equal(hint, 'string');
        return event('key conversion', 'entry');
      },
    });
    const data = {
      get left() { return base('left table', shape === 'fallback' ? null : table); },
      get right() { return base('right table', table); },
      get first() { return key('first key'); },
      get second() { return key('second key'); },
    };
    const mode = {get target() { return event('target', 2); }};
    try {
      return {events, value: run(sink, data, mode, flag)};
    } catch (error) {
      assert.equal(error, failure);
      return {events, thrown: true};
    }
  }

  let count = 0;
  for (const [name, base] of Object.entries(bases)) {
    const text = `export function run(sink, data, mode, flag = false) {
      return sink.log('tag', ${base}[flag ? data.first : data.second]?.kind === mode.target);
    }`;
    const before = await load(text);
    const input = join(directory, `snapshot-${name}.js`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const label = `snapshot-${name}-O${opt}`, output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const after = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const flag of [undefined, true, false]) {
        for (const shape of name === 'fallback' ? ['match', 'other', 'empty', 'fallback'] : ['match', 'other', 'empty']) {
          const {events, value} = observeCall(before, flag, shape, 0);
          assert.equal(value, shape === 'match' || shape === 'fallback');
          assert.equal(events.includes('kind'), shape !== 'empty');
          for (let failAt = 0; failAt <= events.length; ++failAt) {
            assert.deepEqual(observeCall(after, flag, shape, failAt), observeCall(before, flag, shape, failAt),
              `${label}/${flag}/${shape}/${failAt}`);
            ++count;
          }
        }
      }
    }
  }
  console.log(`${count} computed snapshot operand comparisons`);
}

async function checkStagedObjectSnapshots() {
  const calls = {
    ternary: 'target.apply({left: input.side, right: input.side, value: ' +
      '(input.first ? 170 : 114) + (input.second ? 0 : 30) + input.end});',
    shortCircuit: 'this.state?.push({index: value, first: (this.end || 0) - (this.start || 0), ' +
      'second: (this.right || 0) - (this.left || 0)});',
  };
  function observe(Sample, [first, second, present], fault) {
    const events = [];
    const failure = {};
    const at = (name, value) => {
      events.push(name);
      if (name === fault) throw failure;
      return value;
    };
    let revision = 0;
    const target = {};
    for (const name of ['apply', 'push']) Object.defineProperty(target, name, {get() {
      const seen = revision;
      return at(name, function (argument) {
        assert.equal(this, target);
        at('invoke');
        events.push([seen, argument]);
      });
    }});
    const sample = new Sample();
    Object.defineProperties(sample, {
      state: {get() { return at('state', present ? target : undefined); }},
      end: {get() { ++revision; return at('end', first ? 10 : 0); }},
      start: {get() { return at('start', 4); }},
      right: {get() { return at('right', second ? 18 : undefined); }},
      left: {get() { return at('left', 2); }},
    });
    const input = {
      get side() { return at('side', ++revision); },
      get first() { return at('first', first); },
      get second() { return at('second', second); },
      get end() { return at('end', 3); },
    };
    try {
      sample.run(target, input, 6);
      return {events};
    } catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  }
  let count = 0;
  for (const [name, call] of Object.entries(calls)) {
    const text = `export class Sample { run(target, input, value) { ${call} } }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(text)}`)).Sample;
    const input = join(directory, `staged-object-${name}.js`);
    writeFileSync(input, text);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `staged-object-${name}-API${api}-O${opt}`;
      const output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await import(`data:text/javascript,${encodeURIComponent(
        readFileSync(join(output, record.source), 'utf8'))}`)).Sample;
      for (const first of [false, true]) for (const second of [false, true]) for (const present of [false, true]) {
        const flags = [first, second, present];
        for (const fault of ['', 'apply', 'push', 'side', 'first', 'second', 'state', 'end', 'start', 'right', 'left', 'invoke']) {
          assert.deepEqual(observe(recovered, flags, fault), observe(original, flags, fault), `${label}/${flags}/${fault}`);
          ++count;
        }
      }
    }
  }
  console.log(`${count} staged object snapshot comparisons`);
}

async function checkNestedPhasedKeepEdges() {
  const variants = [
    'flag ? (box()?.get() ?? spare) : (box()?.value ?? 3)',
    'flag ? (box()?.value ?? spare) : (box()?.other ?? 3)',
    'flag ? (config.box?.get() ?? spare) : (config.box?.value ?? 3)',
  ];
  async function trace(run, flag, value, failAt) {
    const events = [];
    const failure = new Error('original exception');
    const event = (name, result) => {
      events.push(name);
      if (events.length === failAt) throw failure;
      return result;
    };
    const target = {
      get emit() {
        return event('lookup', function (...args) {
          assert.equal(this, target);
          return event('invoke', args);
        });
      },
      before() { return event('before await'); },
      fail(error) { assert.equal(error, failure); return event('handler'); },
    };
    const record = {
      get first() { return event('first', value); },
      get positive() { return event('positive', value); },
      get negative() { return event('negative', value); },
      get value() { return event('read value', value); },
      get other() { return event('read other', value); },
      get get() {
        return event('lookup inner', function () {
          assert.equal(this, record);
          return event('invoke inner', value);
        });
      },
    };
    const box = () => {
      Object.defineProperty(target, 'emit', {
        configurable: true,
        value() { assert.fail('member lookup moved after an argument'); },
      });
      return event('box', value === 'absent' ? undefined : record);
    };
    try {
      return {events, result: await run(target, {get box() { return box(); }}, box, flag, 'spare', 'tail')};
    } catch (error) {
      assert.equal(error, failure);
      return {events, rejected: true};
    }
  }
  let count = 0;
  for (const optimization of [1, 2]) for (const [index, operand] of variants.entries()) {
    const call = `return target.emit(box()?.first ?? spare,
      flag ? (box()?.positive ?? -1) : (box()?.negative ?? -1), ${operand}, flag, marker);`;
    for (const [route, body] of [
      ['try', `try { ${call} } catch (error) { return target.fail(error); }`],
      ['async', call],
      ['await', `await target.before(); ${call}`],
    ]) {
      const name = `nested-keep-${index}-${route}`;
      const text = `export ${route === 'try' ? '' : 'async '}function run(target, config, box, flag, spare, marker) { ${body} }`;
      const input = join(directory, `${name}.js`), abc = `${input}.abc`, output = join(directory, name + '-O' + optimization);
      writeFileSync(input, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
      const original = await load(text);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const flag of [false, true]) for (const value of ['absent', undefined, null, 0, 'present']) {
        const outcome = await trace(original, flag, value, 0);
        for (let failAt = 0; failAt <= outcome.events.length; ++failAt) {
          assert.deepEqual(await trace(recovered, flag, value, failAt), await trace(original, flag, value, failAt),
            `${name}/${flag}/${value}/${failAt}`);
          ++count;
        }
      }
    }
  }
  console.log(`${count} nested phased keep-edge comparisons`);
}

async function checkSharedFallbackArguments() {
  async function observe(run, enabled, mode, missing, failAt, suspends) {
    const events = [];
    const marker = new Error('original exception');
    const event = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw marker;
      return value;
    };
    const target = {
      get emit() {
        return event('lookup', function (name, value, callback) {
          assert.equal(this, target);
          return event('invoke', [name, value, callback() === item]);
        });
      },
    };
    let contextRead = 0, modeRead = 0;
    const context = {
      get name() { return event('name', 'label'); },
      get mode() { return event('fallback mode', mode); },
    };
    const item = missing === 'item' ? null : {
      get ctx() {
        Object.defineProperty(target, 'emit', {
          value() { assert.fail('callee was read after the first argument'); },
        });
        return event('context', ++contextRead === 1 || missing !== 'context' ? context : null);
      },
      get mode() { return event('mode', ++modeRead === 1 ? mode : 'fresh'); },
    };
    const options = {get defaultMode() { return event('default mode', 'default'); }};
    const decision = suspends ? {then(resolve) { resolve(event('await choice', enabled)); }} : enabled;
    const result = await run(target, item, decision, options, error => {
      assert.equal(error, marker);
      events.push('handled');
      return 'caught';
    });
    return {result, events};
  }

  const fallback = '(item?.ctx?.mode ?? options.defaultMode)';
  const variants = [
    ['nested', 2, false, fallback],
    ['nested-async', 2, true, fallback],
    ['direct', 0, false, 'options.defaultMode'],
    ['direct', 2, false, 'options.defaultMode'],
  ];
  let count = 0;
  for (const [shape, opt, suspends, otherwise] of variants) {
    const name = `shared-fallback-${shape}-O${opt}`;
    const text = `export ${suspends ? 'async ' : ''}function run(target, item, enabled, options, fail) {
      try {
        ${suspends ? 'enabled = await enabled;' : ''}
        return target.emit(item?.ctx?.name ?? "empty",
          enabled && item?.mode ? item?.mode : ${otherwise}, () => item);
      } catch (error) { return fail(error); }
    }`;
    const input = join(directory, `${name}.js`), abc = `${input}.abc`, output = join(directory, name);
    writeFileSync(input, text);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const original = await load(text);
    const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const enabled of [false, true])
      for (const mode of [undefined, null, 0, 'present'])
        for (const missing of ['none', 'item', 'context']) {
          const expected = await observe(original, enabled, mode, missing, 0, suspends);
          for (let failAt = 0; failAt <= expected.events.length; ++failAt) {
            assert.deepEqual(await observe(recovered, enabled, mode, missing, failAt, suspends),
              await observe(original, enabled, mode, missing, failAt, suspends),
              `${name}/${enabled}/${mode}/${missing}/${failAt}`);
            ++count;
          }
        }
  }
  console.log(`${count} shared fallback argument comparisons`);
}

async function checkConstructionPrefixes() {
  const bottom = '(state.needBottom ? (state.navigation?.rect.height ?? 0) : 0) + "px"';
  const fields = `{top: state.fold ? 0 : (state.system?.rect.height || scale(state.status)) + "px",
    bottom: ${bottom}, left: (state.system?.rect.width ?? 0) + "px",
    right: (state.system?.rect.width ?? 0) + "px"}`;
  const choose = value => `state.show && !state.ignore ? undefined : !state.pc ? ${value} : undefined`;
  const variants = {
    single: `return api.padding(${choose(`{bottom: ${bottom}}`)});`,
    fields: `return api.padding(${choose(fields)});`,
    captured: `return () => api.padding(${choose(fields)});`,
    folded: `return api.padding(!(state.show && !state.ignore) && !state.pc ? ${fields} : undefined);`,
    retained: `const saved = ${choose(fields)}; return api.padding(saved);`,
  };
  const source = body => `export function run(api, state, scale) { ${body} }`;
  function observe(run, captured, flags, value, fault) {
    const events = [];
    const failure = {};
    const step = (event, result) => {
      events.push(event);
      if (events.length === fault) throw failure;
      return result;
    };
    const api = {get padding() {
      return step('read padding', function (argument) {
        assert.equal(this, api);
        return step('call padding', argument);
      });
    }};
    const rect = {
      get height() { return step('read height', value === 'value' ? {
        [Symbol.toPrimitive]() { return step('coerce height', 5); },
      } : value); },
      get width() { return step('read width', 2); },
    };
    const area = {get rect() { return step('read rect', rect); }};
    const state = {
      get show() {
        Object.defineProperty(api, 'padding', {value() { return step('replacement'); }});
        return step('show', flags[0]);
      },
      get ignore() { return step('ignore', flags[1]); },
      get pc() { return step('pc', flags[2]); },
      get needBottom() { return step('need bottom', flags[3]); },
      get fold() { return step('fold', flags[4]); },
      get navigation() { return step('navigation', value === 'absent' ? undefined : area); },
      get system() { return step('system', value === 'absent' ? null : area); },
      get status() { return step('status', 3); },
    };
    try {
      const result = run(api, state, input => step('scale', input * 2));
      return {events, value: captured ? result() : result};
    } catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  }
  let checked = 0;
  for (const [name, body] of Object.entries(variants)) {
    const input = join(directory, `construction-prefix-${name}.js`);
    const text = source(body);
    writeFileSync(input, text);
    const original = await load(text);
    for (const opt of [0, 1, 2]) {
      const label = `construction-prefix-${name}-O${opt}`;
      const output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const flags of [[true, false, false, true, false], [true, true, true, true, false],
        [true, true, false, true, false], [false, false, false, true, true],
        [false, false, false, false, false]]) {
        for (const value of ['absent', undefined, null, 0, 'value']) {
          const {events} = observe(original, name === 'captured', flags, value, 0);
          if (name === 'retained') assert.ok(events.includes('replacement'));
          else assert.equal(events[0], 'read padding');
          for (let fault = 0; fault <= events.length; ++fault) {
            assert.deepEqual(observe(recovered, name === 'captured', flags, value, fault),
              observe(original, name === 'captured', flags, value, fault), `${label}/${flags}/${value}/${fault}`);
            ++checked;
          }
        }
      }
    }
  }
  console.log(`${checked} construction prefix comparisons`);
}

async function checkOptionalReferencesInNullishArguments() {
  const lookup = 'state.map?.get(state.main?.id?.toString())?.lastDate';
  const push = 'out.push(' + lookup + ' ?? 0);';
  const variants = {
    suspended: `export async function run(state, prepare, out) {
      await prepare();
      if (state.main) { out.push(state.main?.id ?? 0); ${push} }
      return out;
    }`,
    caught: `export function run(state, report, out) {
      if (state.main) {
        out.push(state.main?.id ?? 0);
        try { ${push} } catch (error) { report(error); }
      }
      return out;
    }`,
  };
  const observe = async (run, shape, failAt) => {
    const events = [], answers = [];
    const fault = new Error('original');
    const step = (name, value) => {
      events.push(name);
      if (events.length === failAt) throw fault;
      return value;
    };
    let changedPush = false;
    const out = {get push() {
      const name = step('lookup push', changedPush ? 'replacement push' : 'push');
      return function(value) {
        assert.equal(this, out);
        step(name);
        answers.push(value === id ? 'id' : value);
      };
    }};
    const row = {get lastDate() { return step('date', shape === 'zero' ? 0 : shape === 'false' ? false : shape === 'null-date' ? null : 7); }};
    const map = {get get() {
      return step('lookup get', function(key) {
        assert.equal(this, map);
        assert.equal(key, shape === 'null-id' ? undefined : 'key');
        return step('get', shape === 'missing-row' ? undefined : row);
      });
    }};
    const id = {get toString() {
      Object.defineProperty(map, 'get', {value() { assert.fail('repeated lookup of get'); }});
      return step('lookup toString', function() {
        assert.equal(this, id);
        return step('toString', 'key');
      });
    }};
    const medal = {get id() { return step('id', shape === 'null-id' ? null : id); }};
    const state = {
      get main() { return step('main', shape === 'no-medal' ? null : medal); },
      get map() { changedPush = true; return step('map', shape === 'null-map' ? null : map); },
    };
    const callback = (...args) => {
      if (args.length) {
        assert.equal(args[0], fault);
        events.push('catch');
      } else step('await');
    };
    try {
      assert.equal(await run(state, callback, out), out);
      return {events, answers};
    } catch (error) {
      assert.equal(error, fault);
      return {events, answers, failed: true};
    }
  };
  let comparisons = 0;
  for (const [name, source] of Object.entries(variants)) {
    const input = join(directory, `lookup-${name}.mjs`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const label = `lookup-${name}-O${opt}`, out = join(directory, label), abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_status, 0, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const shape of ['present', 'zero', 'false', 'null-date', 'no-medal', 'null-map', 'null-id', 'missing-row']) {
        const {events} = await observe(original, shape, 0);
        if (shape === 'null-map') assert(!events.includes('lookup get') && !events.includes('toString'));
        assert(!events.includes('replacement push'));
        for (let failAt = 0; failAt <= events.length; ++failAt) {
          assert.deepEqual(await observe(recovered, shape, failAt), await observe(original, shape, failAt),
            `${label}/${shape}/${failAt}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} optional Reference tests in nullish arguments`);
}

try {
  await checkConstructionPrefixes();
  for (const [name, body] of Object.entries(fixtures)) {
    const text = `export function run(state) { ${body} }`;
    const before = await load(text);
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`, output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const after = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const selected of ['first', 'second']) for (const mode of ['full', 'empty', 'changes']) {
        for (const fault of ['', 'lookup', 'first 1', 'second 1', 'title', 'index',
          'coerce string', 'coerce default', 'create', 'width']) {
          assert.deepEqual(observe(after, name === 'captured', selected, mode, fault),
            observe(before, name === 'captured', selected, mode, fault), `${label}/${selected}/${mode}/${fault}`);
        }
      }
    }
  }
  await checkComputedSnapshotOperands();
  await checkStagedObjectSnapshots();
  await checkNestedPhasedKeepEdges();
  await checkSharedFallbackArguments();
  await checkOptionalReferencesInNullishArguments();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
