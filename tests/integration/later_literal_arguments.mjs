// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-later-literal-'));
const choice = 'model.select ? model.left : model.right';
const nested = '[["key", value]]';
const cases = [
  {name: 'optional', args: `route, model.item?.read(), ${nested}`},
  {name: 'coalesce', args: `route, model.read() ?? "", ${nested}`},
  {name: 'constructor', args: `route, ${choice}, new model.Ctor(${nested})`},
  {name: 'object', args: `route, ${choice}, {entry:{key:value}, more:model.late()}`, caught: true},
  {name: 'conditional-field-after', args: `model.read() ?? "", {key: value, mode: ${choice}}`, caught: true},
  {name: 'conditional-field-before', args: `{key: value, mode: ${choice}}, model.read() ?? ""`, caught: true},
  {name: 'conditional-field-middle',
    args: 'model.read() ?? "", {key: value, mode: model.select ? model.late() : model.right}, model.end', caught: true},
  {name: 'spread', args: `route, ${choice}, [["key", value], ...model.later]`},
  {name: 'siblings', args: `route, ${choice}, [value, model.late()], [model.end]`},
  {name: 'earlier', args: `[value, model.late()], ${choice}, route`},
  {name: 'earlier-map', args: "{stub() {return value;}}, new Map([['key', value]]), model.route || model.late()", caught: true},
  {name: 'earlier-constructor', args: "{stub() {return value;}}, new model.Ctor([[model.end]], {extra: [model.width]}), model.route || model.late()", caught: true},
  {name: 'earlier-constructor-spread', args: "{stub() {return value;}}, new model.Ctor([[value], ...model.later]), model.route || model.late()", caught: true},
  {name: 'earlier-invocation', args: "{stub() {return value;}}, model.collect([[model.end]]), model.route || model.late()", caught: true},
  {name: 'optional-coalesce', args: `route, model.item?.read() ?? "", new Map(${nested})`, levels: [1, 2]},
  {name: 'later-selection', args: 'model.first?.width, model.second?.height == 0'},
  {name: 'later-selection-caught', args: 'model.first?.width, model.second?.height == 0', caught: true},
  {name: 'later-selection-siblings', args: 'model.first?.width, model.second?.height + model.third?.width'},
  {name: 'later-selection-siblings-caught', args: 'model.first?.width, model.second?.height + model.third?.width', caught: true},
  {name: 'later-selection-nested-coalesce', caught: true, targets: [24],
    args: 'route, model.first?.width ?? "", "" + (model.second?.height ?? "") + "" + value + ""'},
  {name: 'later-selection-nested-computed', caught: true, targets: [24],
    args: 'route, model.first?.width ?? "", "" + (model.second?.[model.key] ?? "") + "" + value + ""'},
  {name: 'optional-reference-siblings',
    args: 'model.first?.collect(model.second?.width, model.third?.height + model.first?.width), model.end', caught: true},
  {name: 'later-selections-computed', args: 'model.first?.width, model.second?.[model.key] == 0, model.third?.width !== value, model.end'},
  {name: 'later-member', args: 'model.route ?? model.late(), model.lookup.collect(model.input ?? {}), model.end'},
  {name: 'later-member-siblings', args: 'model.route ?? model.late(), model.lookup.collect(model.input ?? {}), model.combine(model.measure ?? {}), model.end'},
  {name: 'later-member-nested', args: 'model.route ?? model.late(), model.lookup.collect(model.input ?? {}, model.combine(model.measure ?? {})), model.end'},
  {name: 'later-member-caught', args: 'model.route ?? model.late(), model.lookup.collect(model.input ?? {}), model.end', caught: true},
  {name: 'forwarded-selection', args: "route, model.route ?? model.optional()?.collect(value) ?? 'fallback'", levels: [1, 2]},
  {name: 'forwarded-selection-nested', args: "route, model.route ?? model.optional()?.collect(model.input ?? {}) ?? 'fallback'",
    async: false},
  {name: 'tested-optional-caught', args: "route, model.first?.width === model.expected ? 'one' : 'other'", caught: true},
  {name: 'tested-optional-retained', args: "route, model.first?.width === expected ? 'one' : 'other'",
    before: 'const expected = model.expected;', caught: true},
];

async function observe(run, present, select, fault) {
  const marker = new Error('original');
  const events = [];
  const step = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const api = {};
  Object.defineProperty(api, 'nav', {configurable: true, get() {
    step('callee');
    return function (...args) {
      assert.equal(this, api);
      step('call');
      return {then(resolve, reject) {
        events.push('await');
        if (fault === 'reject') reject(marker);
        else resolve(args.map(value => {
          if (value instanceof Map) return [...value];
          if (typeof value?.stub === 'function') return value.stub();
          return value;
        }));
      }};
    };
  }});
  const read = function () {
    assert.equal(this, model);
    step('read');
    return select ? null : 'read value';
  };
  const model = {
    get item() { step('item'); return present ? model : undefined; },
    get first() { step('first base'); return present ? model : undefined; },
    get second() {
      step('second base');
      if (fault === 'replace') Object.defineProperty(api, 'nav', {value() { step('replacement'); }});
      return select ? model : undefined;
    },
    get third() { step('third base'); return present || select ? model : undefined; },
    get key() { step('key'); return 'height'; },
    get width() { step('width'); return 17; },
    get height() {
      step('height');
      return {[Symbol.toPrimitive]() { step('coerce'); return 0; }};
    },
    read,
    get select() { step('select'); return select; },
    get left() { step('left'); return 'left value'; },
    get right() { step('right'); return 'right value'; },
    get Ctor() {
      step('get ctor');
      return class { constructor(rows) { step('construct'); this.rows = rows; } };
    },
    late() {
      step('later');
      if (fault === 'replace') Object.defineProperty(api, 'nav', {value() { step('replacement'); }});
      return 'later value';
    },
    get later() {
      step('spread source');
      return {[Symbol.iterator]() { step('iterator'); return [3, 4][Symbol.iterator](); }};
    },
    get end() { step('end'); return 'last value'; },
    get route() { step('route'); return select ? 0 : null; },
    get expected() {
      step('expected');
      if (fault === 'replace') Object.defineProperty(api, 'nav', {value() { step('replacement nav'); }});
      return select ? 17 : 13;
    },
    optional() { assert.equal(this, model); step('optional base'); return present ? this : null; },
    get lookup() { step('lookup'); return this; },
    get input() {
      step('input');
      if (fault === 'replace') {
        Object.defineProperty(api, 'nav', {value() { step('replacement nav'); }});
        Object.defineProperty(model, 'collect', {value() { step('replacement collect'); }});
      }
      return present ? {width: 17} : null;
    },
    get measure() { step('measure'); return select ? {width: 29} : undefined; },
    get collect() {
      step('get collect');
      return function (item, extra) {
        assert.equal(this, model);
        step('collect');
        return [item.width, extra];
      };
    },
    get combine() {
      step('get combine');
      return function (item) {
        assert.equal(this, model);
        step('combine');
        return item.width;
      };
    },
    report(error) { step('catch'); return error === marker ? 'caught original' : error.name; },
  };
  try {
    const result = await run(api, model, 'route value', 17);
    return {events, result: JSON.stringify(result)};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, error: 'original'};
  }
}

function observeNested(run, bind, bindCode, present, fault) {
  const events = [];
  const marker = new Error('marker');
  const step = event => { events.push(event); if (event === fault) throw marker; };
  const outer = {}, encoder = {};
  function member(owner, name, call) {
    Object.defineProperty(owner, name, {configurable: true, get() {
      step(`get ${name}`);
      return function (...args) {
        assert.equal(this, owner);
        step(name);
        return call(...args);
      };
    }});
  }
  member(outer, 'send', value => value);
  member(outer, 'wrap', value => ({wrapped: value}));
  member(encoder, 'map', value => value ?? 'empty');
  member(encoder, 'encode', (...args) => args);
  bind(outer, {
    get initial() { step('initial'); return 13; },
    get key() { step('key'); return 'send'; },
  }, encoder);
  bindCode({get kind() { step('code'); return 7; }});
  const input = {
    get first() {
      step('first');
      if (fault === 'replace') {
        Object.defineProperty(outer, 'send', {value() { step('replacement send'); }});
        Object.defineProperty(encoder, 'encode', {value() { step('replacement encode'); }});
      }
      return present ? {get leaf() { step('leaf'); return 'leaf'; }} : null;
    },
    get second() {
      step('second');
      return present ? {get kind() {
        step('kind');
        return {[Symbol.toPrimitive]() { step('coerce'); return 7; }};
      }} : undefined;
    },
  };
  try { return {events, result: JSON.stringify(run(input))}; }
  catch (error) { if (error !== marker) throw error; return {events, error: 'marker'}; }
}

async function checkNestedReferences() {
  const dependency = 'export let outer, defaults, encoder; export function bind(o, d, e) { outer = o; defaults = d; encoder = e; }';
  const codes = 'export let code; export function bindCode(value) { code = value; }';
  const compile = (source, binary, api, level) => execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
    `--target-api-version=${api}`, ...(api === 12 ? ['--target-api-sub-version=beta3'] : []),
    `--opt-level=${level}`, `--output=${binary}`, source]);
  async function evaluate(text, file) {
    const dep = join(dirname(file), 'nested-dependency.mjs');
    const code = join(dirname(file), 'nested-codes.mjs');
    writeFileSync(dep, dependency);
    writeFileSync(code, codes);
    // Node validates Reference and argument semantics. The SDK roundtrip
    // below checks the original lazy import surface independently.
    writeFileSync(file, text.replaceAll('import lazy ', 'import '));
    const {bind} = await import(pathToFileURL(dep));
    const {bindCode} = await import(pathToFileURL(code));
    const {run} = await import(pathToFileURL(file));
    return (present, fault) => observeNested(run, bind, bindCode, present, fault);
  }
  const value = `encoder.encode(encoder.map(state.first?.leaf), 'type', state.second?.kind == code.kind)`;
  const variants = [
    ['lazy', true, `outer.send({initial: defaults.initial, value: ${value}})`],
    ['eager', false, `outer.send({initial: defaults.initial, value: ${value}})`],
    ['computed', true, `outer[defaults.key]({initial: defaults.initial, value: ${value}})`],
    ['three', true, `outer.wrap({wrapped: outer.send({initial: defaults.initial, value: ${value}})})`],
    ['array', true, `outer.send([defaults.initial, ${value}])`],
  ];
  for (const [name, lazy, expression] of variants) {
    const source = join(root, `nested-${name}.ts`);
    const original = `import ${lazy ? 'lazy ' : ''}{outer, defaults, encoder} from './nested-dependency.mjs';
import {code} from './nested-codes.mjs';
export function run(state) { return ${expression}; }`;
    writeFileSync(source, original);
    const expected = await evaluate(original, join(root, `nested-${name}.mjs`));
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `nested-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      compile(source, abc, api, level);
      execFileSync(structure, [abc, output, '--value-source']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const text = readFileSync(join(output, record.source), 'utf8');
      assert.equal(text.includes('import lazy '), lazy);
      const actual = await evaluate(text, join(output, 'execution.mjs'));
      const recovered = join(output, 'recompile.ts');
      writeFileSync(recovered, text.replace(/\bas "run"(?=\s*})/g, 'as run'));
      compile(recovered, `${output}-again.abc`, api, level);
      for (const present of [false, true])
        for (const fault of [undefined, 'key', 'get send', 'initial', 'get encode', 'get map', 'first', 'leaf',
          'map', 'second', 'kind', 'code', 'coerce', 'encode', 'send', 'wrap', 'replace'])
          assert.deepEqual(actual(present, fault), expected(present, fault), `${label} ${present} ${fault}`);
    }
  }
}

function observeOptionalConstruction(run, bind, selected, fault) {
  const events = [];
  const marker = new Error('original');
  function step(name, value) {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  }
  const pending = [];
  const slot = {};
  Object.defineProperty(slot, 'append', {configurable: true, get() {
    return step('method', function (value) {
      assert.equal(this, slot);
      step('append');
      pending.push(value);
    });
  }});
  const lookup = {get get() {
    return step('lookup getter', function () {
      assert.equal(this, lookup);
      step('lookup');
      if (fault === 'replace') Object.defineProperty(slot, 'append', {value(value) {
        step('replacement');
        pending.push(value);
      }});
      return selected === 'callable' ? function (callback) {
        assert.equal(this, undefined);
        return step('selected call', callback);
      } : {null: null, undefined, noncallable: 0}[selected];
    });
  }};
  const Wrapper = class {
    constructor(...values) { this.values = step('construct', values); }
  };
  bind(Wrapper, lookup, {get kind() { return step('kind', 'type'); }});
  const item = (name) => ({get name() { return step(`name ${name}`, name); }});
  const state = {
    items: {array: [item('first'), item(''), item('last')]},
    view: {get slot() { return step('base', slot); }},
    get method() { return step('key', 'append'); },
  };
  try {
    run(state);
    const rows = pending.map(({values}) => {
      const [name, kind, flag, capture, vacant, optional] = values;
      return [name, kind, flag, capture().name, vacant, optional?.()];
    });
    return {events, rows};
  } catch (error) {
    if (selected === 'noncallable' && error instanceof TypeError) return {events, error: 'TypeError'};
    assert.equal(error, marker);
    return {events, error: 'original'};
  }
}

async function checkOptionalConstruction() {
  const dependency = `export let Wrapper, lookup, info;
export function bind(w, l, i) { Wrapper = w; lookup = l; info = i; }`;
  async function load(directory, text, name) {
    const dep = join(directory, 'optional-construction-dependency.mjs');
    const module = join(directory, `optional-construction-${name}.mjs`);
    writeFileSync(dep, dependency);
    writeFileSync(module, text);
    const {bind} = await import(pathToFileURL(dep));
    const {run} = await import(pathToFileURL(module));
    return (selected, fault) => observeOptionalConstruction(run, bind, selected, fault);
  }
  for (const [name, reference] of [['named', '.append'], ['computed', '[state.method]']]) {
    const text = `import {Wrapper, lookup, info} from './optional-construction-dependency.mjs';
export function run(state) {
  for (let i = 0; i < state.items.array.length; ++i) {
    const item = state.items.array[i];
    if (item.name) state.view.slot${reference}(new Wrapper(item.name, info.kind, true,
        () => item, undefined, lookup.get()?.(() => item.name)));
  }
}`;
    const source = join(root, `optional-construction-${name}.ts`);
    writeFileSync(source, text);
    const expected = await load(root, text, name);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `optional-construction-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(output, readFileSync(join(output, record.source), 'utf8'), name);
      for (const selected of ['null', 'undefined', 'callable', 'noncallable'])
        for (const fault of [undefined, 'method', 'base', 'key', 'name first', 'kind', 'lookup getter',
          'lookup', 'selected call', 'construct', 'append', 'replace'])
          assert.deepEqual(actual(selected, fault), expected(selected, fault), `${label} ${selected} ${fault}`);
    }
  }
}

async function checkOptionalFieldContinuations() {
  const dependencyName = 'field-continuation-dependency.mjs';
  const dependency = `export const tag = 'view';
export let emit;
export function bind(next) { emit = next; }`;
  const child = `emit(tag, {
    before: state.style,
    label: 'take token'.replace(getData()?.left, '-').replace(getData()?.right)
  })`;
  const children = `[emit(tag, {before: state.marker}), ${child}]`;
  const variants = {
    list: `state.flag ? ${children} : []`,
    parent: `emit(tag, {children: state.flag ? ${children} : null})`,
    direct: children,
  };
  async function load(directory, name, text) {
    const file = join(directory, `field-continuation-${name}.mjs`);
    const dep = join(directory, dependencyName);
    writeFileSync(dep, dependency);
    writeFileSync(file, text);
    return {...await import(pathToFileURL(file)), ...await import(pathToFileURL(dep))};
  }
  const observe = ({run, bind}, flag, present, fault) => {
    const events = [], thrown = {};
    const event = (name, value) => {
      events.push(name);
      if (fault === name) throw thrown;
      return value;
    };
    const intermediate = {get replace() { return event('lookup', function (key) {
      assert.equal(this, intermediate);
      return event('second', key);
    }); }};
    const input = {
      get left() { return event('left', {[Symbol.replace](text, replacement) {
        assert.equal(text, 'take token');
        assert.equal(replacement, '-');
        return event('first', intermediate);
      }}); },
      get right() { return event('right', 'selected'); },
    };
    const state = {
      get input() { return event('input', present ? input : null); },
      get flag() { return event('flag', flag); },
      get marker() { return event('marker', 11); },
      get style() { return event('style', 19); },
    };
    bind(function (tag, value) {
      assert.equal(this, undefined);
      return event('emit', [tag, value]);
    });
    try { return {events, result: run(state)}; }
    catch (error) { assert.equal(error, thrown); return {events, thrown: true}; }
  };
  for (const [name, expression] of Object.entries(variants)) {
    const text = `import {emit, tag} from './${dependencyName}';
export function run(state) {
  const input = state.input;
  const getData = () => input;
  return ${expression};
}`;
    const source = join(root, `field-continuation-${name}.js`);
    writeFileSync(source, text);
    const original = await load(root, name, text);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `field-continuation-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(output, name, readFileSync(join(output, record.source), 'utf8'));
      for (const flag of [false, true]) for (const present of [false, true])
        for (const fault of [undefined, 'input', 'flag', 'marker', 'style', 'left', 'first', 'lookup', 'right', 'second', 'emit'])
          assert.deepEqual(observe(recovered, flag, present, fault), observe(original, flag, present, fault),
            `${label} ${flag} ${present} ${fault}`);
    }
  }
}

async function checkConstructedFallbackArms() {
  const dependencyName = 'fallback-arm-dependency.mjs';
  const dependency = 'export let service; export function bind(next) { service = next; }';
  const head = "deep?.part?.words?.filter(Boolean).join(',')";
  const tail = "[pair?.left, pair?.right].filter(Boolean).join(',')";
  const call = `service.emit({list: ${head} || ${tail}});`;
  const variants = {
    full: `return ${call}`,
    saved: `const first = ${head}; return service.emit({list: first || ${tail}});`,
    captured: `return () => { ${call} };`,
    imported: `return () => { ${call} };`,
    array: `return service.emit({list: ${tail}});`,
    scalar: `return service.emit({list: ${head} || 'missing'});`,
  };
  async function load(directory, name, text) {
    const module = join(directory, `fallback-arm-${name}.mjs`);
    writeFileSync(module, text);
    if (name !== 'imported') return import(pathToFileURL(module));
    const dep = join(directory, dependencyName);
    writeFileSync(dep, dependency);
    return {...await import(pathToFileURL(module)), ...await import(pathToFileURL(dep))};
  }
  function observe({run, bind}, route, fault) {
    const events = [];
    const marker = {};
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const service = {get emit() {
      return event('emit lookup', function (value) {
        assert.equal(this, service);
        return event('emit call', value);
      });
    }};
    const filtered = {get join() { return event('join lookup', function (separator) {
      assert.equal(this, filtered);
      assert.equal(separator, ',');
      return event('join call', route === 'keep' ? 'selected' : '');
    }); }};
    const words = {filter(input) {
      assert.equal(this, words);
      assert.equal(input, Boolean);
      return event('filter call', filtered);
    }};
    const deep = route === 'null' ? null : {get part() {
      return event('part', route === 'missing' ? null : {get words() { return event('words', words); }});
    }};
    const pair = {
      get left() { return event('left', {[Symbol.toPrimitive]() { return event('coerce', 'left'); }}); },
      get right() { return event('right', 'right'); },
    };
    bind?.(service);
    try {
      const result = run(deep, pair, service);
      return {events, result: typeof result === 'function' ? result() : result};
    } catch (error) {
      assert.equal(error, marker);
      return {events, thrown: true};
    }
  }
  for (const [name, body] of Object.entries(variants)) {
    const imported = name === 'imported';
    const prelude = imported ? `import {service} from './${dependencyName}';\n` : '';
    const original = `${prelude}export function run(deep, pair${imported ? '' : ', service'}) { ${body} }`;
    const input = join(root, `fallback-arm-${name}.js`);
    writeFileSync(input, original);
    const expected = await load(root, name, original);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `fallback-arm-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(output, name, readFileSync(join(output, record.source), 'utf8'));
      for (const route of ['null', 'missing', 'keep', 'fallback'])
        for (const fault of [undefined, 'emit lookup', 'part', 'words', 'filter call',
          'join lookup', 'join call', 'left', 'right', 'coerce', 'emit call'])
          assert.deepEqual(observe(actual, route, fault), observe(expected, route, fault), `${label} ${route} ${fault}`);
    }
  }
}

function observeAssignment(run, present, choose, fault, previous) {
  const events = [];
  const error = new Error(fault);
  function event(name, value) {
    events.push(name);
    if (fault === name) throw error;
    return value;
  }
  const api = {};
  Object.defineProperty(api, 'send', {configurable: true, get() {
    return event('callee', function (...args) {
      assert.equal(this, api);
      return event('call', args);
    });
  }});
  let created;
  const state = {
    get method() { return event('method', 'send'); },
    get key() { return event('key', {[Symbol.toPrimitive]() { return event('convert key', 'value'); }}); },
    get model() {
      return event('model', present ? {
        get a() { return event('a', 2); },
        get b() { return event('b', 3); },
      } : undefined);
    },
    get test() {
      return event('test getter', function (...args) {
        assert.equal(this, state);
        events.push(args);
        return event('test', choose);
      });
    },
    get head() { return event('head', 13); },
    get last() { return event('last', 7); },
    get factory() {
      return event('factory', function (...args) {
        assert.ok(new.target);
        created = {args};
        return event('construct', created);
      });
    },
    keep(value) {
      assert.equal(this, state);
      return event('keep', [value === previous ? 'initial' : value === created ? 'constructed' : 'chosen', value]);
    },
    set value(value) {
      events.push(value);
      event('set');
      if (fault === 'replace') Object.defineProperty(api, 'send', {value(...args) {
        return event('replacement', args);
      }});
    },
  };
  try { return [events, run(api, state, previous)]; }
  catch (thrown) { assert.equal(thrown, error); return [events, 'thrown']; }
}

async function checkAssignmentReferences() {
  const selected = 'state.test(state.model?.a, state.model?.b) ? 0 : 31';
  const coalesced = 'previous ??= new state.factory(state.last)';
  const fixtures = [
    ['named', `return api.send(state.value = ${selected});`],
    ['computed', `return api[state.method](state[state.key] = ${selected});`],
    ['sibling', `return api.send(state.value = ${selected}, state.model?.a, state.last);`],
    ['conditional', 'return api.send(state.value = state.model?.a ? 31 : state.last);'],
    ['retained', `const value = ${selected}; state.value = value; return api.send(value, value);`],
    ['saved-constructor', `if (api.send(${coalesced})) return state.keep(previous);`, true],
    ['saved-computed', `if (api[state.method](state.last, ${coalesced}, previous)) return state.keep(previous);`, true],
    ['saved-nested', 'if (api.send(previous ??= state.model?.a)) return state.keep(previous);', true],
    ['saved-conditional', 'if (api.send(previous ??= state.test() ? state.last : state.head)) return state.keep(previous);', true],
    ['distinct-phis', `let other;
      if (state.test()) { previous = state.last; other = state.head; }
      else { previous = state.head; other = state.last; }
      return api.send(previous, other);`],
  ];
  for (const [name, body, nullable] of fixtures) {
    const input = join(root, `assignment-${name}.ts`);
    const text = `export function run(api, state, previous) { ${body} }`;
    writeFileSync(input, text);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `assignment-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      const initial = nullable ? [undefined, null, false, 0, '', {}] : [undefined];
      const faults = nullable ? [undefined, 'callee', 'method', 'factory', 'construct', 'keep', 'last',
        'head', 'model', 'a', 'test getter', 'test', 'call'] : [undefined, 'callee', 'method', 'key',
        'convert key', 'model', 'a', 'b', 'test getter', 'test', 'set', 'head', 'last', 'call', 'replace'];
      for (const present of [false, true]) for (const choice of [false, true])
        for (const previous of initial) for (const fault of faults)
          assert.deepEqual(observeAssignment(run, present, choice, fault, previous),
            observeAssignment(original, present, choice, fault, previous), `${label} ${present} ${choice} ${fault}`);
    }
  }
}

function observeLinearLiteral(run, initial, fault) {
  const marker = new Error('linear literal');
  const events = [], argumentsSeen = [];
  const step = event => {
    events.push(event);
    if (fault === event) throw marker;
  };
  let getters = 0, reads = 0;
  const fs = {};
  Object.defineProperty(fs, 'writeSync', {configurable: true, get() {
    step(`callee ${++getters}`);
    if (fault === 'noncallable' && getters === 2) return 0;
    return function (fd, tag, options) {
      assert.equal(this, fs);
      step(`call ${tag}`);
      argumentsSeen.push({fd, tag, options});
    };
  }});
  const file = {
    get fd() {
      step(`fd ${++reads}`);
      if (fault === 'replace' && reads === 2) Object.defineProperty(fs, 'writeSync', {value(fd, tag, options) {
        assert.equal(this, fs);
        step(`replacement ${tag}`);
        argumentsSeen.push({fd, tag, options});
      }});
      return reads;
    },
    get key() { step('key'); return 'offset'; },
    observe(options) { step('observe'); events.push(options.offset); },
  };
  const offset = initial ?? {[Symbol.toPrimitive]() { step('coerce'); return 21; }};
  let result, failed;
  try { result = run(fs, file, offset); }
  catch (error) {
    if (error === marker) failed = 'marker';
    else if (fault === 'noncallable' && error instanceof TypeError) failed = error.name;
    else throw error;
  }
  const same = argumentsSeen.length >= 2 && argumentsSeen[0].options === argumentsSeen[1].options;
  return {events, result, failed, same, argumentsSeen};
}

async function checkLinearLiteralReferences() {
  const prefix = `fs.writeSync(file.fd, 'RIFF', {offset: off});`;
  const fixtures = [
    ['saved-field', `${prefix} fs.writeSync(file.fd, 'WAVE', {offset: off += 8});`],
    ['saved-siblings', `${prefix} fs.writeSync(file.fd, 'WAVE', {offset: off += 8});
      fs.writeSync(file.fd, 'fmt ', {offset: off += 4});`],
    ['saved-computed-field', `${prefix} fs.writeSync(file.fd, 'WAVE', {[file.key]: off += 8});`],
    ['indexed', `fs.writeSync(file.fd, 'RIFF', [off]); fs.writeSync(file.fd, 'WAVE', [off += 8]);`],
    ['published', `const options = {offset: off}; fs.writeSync(file.fd, 'RIFF', options);
      file.observe(options); options.offset = off += 8; fs.writeSync(file.fd, 'WAVE', options);`],
  ];
  for (const [name, body] of fixtures) {
    const input = join(root, `linear-${name}.js`);
    const text = `export function run(fs, file, off) { ${body} return off; }`;
    writeFileSync(input, text);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `linear-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      const {run} = await import('data:text/javascript,' + encodeURIComponent(recovered));
      for (const initial of [undefined, -11, 7])
        for (const fault of [undefined, 'callee 1', 'callee 2', 'callee 3', 'fd 1', 'fd 2', 'fd 3',
          'key', 'coerce', 'observe', 'call RIFF', 'call WAVE', 'call fmt ', 'replace', 'noncallable']) {
          const actual = observeLinearLiteral(run, initial, fault);
          const expected = observeLinearLiteral(original, initial, fault);
          assert.deepEqual(JSON.stringify(actual), JSON.stringify(expected), `${label} ${initial} ${fault}`);
        }
    }
  }
}

async function checkIndependentSelectionBeforeFields() {
  const prepare = `const rule = ctx.css?.getRule('.item', false);
    const w = abcdWrapNumber(Number(rule?.width()));
    const h = abcdWrapNumber(Number(rule?.height()));`;
  const literal = `{image: ctx.resize(ctx.data?.image, w, h, void 0, ctx.enabled),
    width: rule?.width(), height: rule?.height(), tail: rule?.find('key')?.text(), flag: ctx.enabled}`;
  const fixtures = {
    returned: `${prepare} return ${literal};`,
    assigned: `if (ctx.enabled) { ${prepare} ctx.output = ${literal}; } return ctx.output;`,
  };
  const observe = (run, present, enabled, stop) => {
    const events = [], marker = new Error('selected field');
    const step = (name, result) => {
      events.push(name);
      if (events.length === stop) throw marker;
      return result;
    };
    const dimension = name => ({[Symbol.toPrimitive]() { return step(`coerce ${name}`, 4); }});
    const width = dimension('width'), height = dimension('height');
    const text = {text() { assert.equal(this, text); return step('text', 'end'); }};
    const rule = {
      width() { assert.equal(this, rule); return step('width', width); },
      height() { assert.equal(this, rule); return step('height', height); },
      find(key) { assert.equal(this, rule); return step(`find ${key}`, text); },
    };
    const css = {getRule(key, flag) {
      assert.equal(this, css);
      return step(`getRule ${key} ${flag}`, rule);
    }};
    let output = null;
    const ctx = {
      get css() { return step('css', present ? css : null); },
      get data() { return step('data', present ? {image: 9} : null); },
      get enabled() { return step('enabled', enabled); },
      get output() { return step('get output', output); },
      set output(value) { output = step('set output', value); },
      get resize() {
        return step('read resize', function (...args) {
          assert.equal(this, ctx);
          return step('resize', args);
        });
      },
    };
    Object.defineProperty(globalThis, 'abcdWrapNumber', {configurable: true, get() {
      return step('read wrapper', function (value) {
        assert.equal(this, undefined);
        return step('wrap', Number.isNaN(value) ? null : 2 * value);
      });
    }});
    let result;
    try { result = run(ctx); }
    catch (error) { assert.equal(error, marker); return {events, thrown: true}; }
    finally { delete globalThis.abcdWrapNumber; }
    if (result && present) {
      assert.equal(result.width, width);
      assert.equal(result.height, height);
      result = {...result, width: 'width', height: 'height'};
    }
    return {events, result};
  };
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  let comparisons = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(ctx) { ${body} }\n`;
    const input = join(root, `independent-field-${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `independent-field-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const present of [false, true]) for (const enabled of [false, true]) {
        const expected = observe(original, present, enabled, 0);
        for (let stop = 0; stop <= expected.events.length; ++stop) {
          assert.deepEqual(observe(recovered, present, enabled, stop),
            observe(original, present, enabled, stop), `${label} ${present} ${enabled} ${stop}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} independent selection and literal behavior comparisons`);
}

async function checkNestedLaterFieldArguments() {
  const originalJSON = globalThis.JSON;
  async function observe(run, flag, field, fault, replace) {
    const events = [];
    const marker = new Error('operand failure');
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const owner = {}, encoder = {};
    Object.defineProperty(owner, 'send', {configurable: true, get() {
      return event('lookup send', function(...args) {
        assert.equal(this, owner);
        return event('send', {then(resolve, reject) {
          events.push('await');
          if (fault === 'await') reject(marker);
          else resolve(args);
        }});
      });
    }});
    Object.defineProperty(encoder, 'stringify', {configurable: true, get() {
      return event('lookup stringify', function(value) {
        assert.equal(this, encoder);
        return event('stringify', originalJSON.stringify(value));
      });
    }});
    const options = Object.fromEntries(['first', 'second'].map(name => [name, {get detail() {
      if (replace) Object.defineProperty(owner, 'send', {value: () => event('new send')});
      return event(name, name);
    }}]));
    const data = {
      get id() {
        if (replace) Object.defineProperty(encoder, 'stringify', {value: () => event('new stringify')});
        return event('id', 13);
      },
      get value() { return event('value', 21); },
      get flag() { return event('field choice', field); },
      get kind() { return event('kind', 'linear'); },
    };
    const caught = error => {
      assert.equal(error, marker);
      return event('catch', 'caught');
    };
    globalThis.JSON = encoder;
    try {
      return {events, value: await run(owner, flag, options, encoder, data, caught)};
    } finally {
      globalThis.JSON = originalJSON;
    }
  }
  let comparisons = 0;
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  const choice = '{id: data.id, value: data.value, kind: data.flag ? "on" : "off"}';
  const linear = '{id: data.id, value: data.value, kind: data.kind}';
  for (const [name, argument] of [
    ['global', `JSON.stringify(${choice})`],
    ['parameter', `json.stringify(${choice})`],
    ['direct', choice],
    ['linear', `json.stringify(${linear})`],
  ]) {
    const text = `export async function run(owner, flag, options, json, data, caught) {
      try {
        return await owner.send(flag ? options.first.detail : options.second.detail, ${argument});
      } catch (error) {
        return caught(error);
      }
    }`;
    const input = join(root, `nested-later-field-${name}.js`);
    writeFileSync(input, text);
    const original = await load(text);
    for (const level of [0, 1, 2]) {
      const output = join(root, `nested-later-field-${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const take of [false, true]) for (const field of [false, true]) {
        for (const fault of [undefined, 'lookup send', 'first', 'second', 'lookup stringify',
          'id', 'value', 'field choice', 'kind', 'stringify', 'send', 'await']) {
          for (const replace of [false, true]) {
            const expected = await observe(original, take, field, fault, replace);
            assert.ok(!expected.events.includes('new send') && !expected.events.includes('new stringify'));
            assert.deepEqual(await observe(recovered, take, field, fault, replace), expected,
              `${output}/${take}/${field}/${fault}/${replace}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} nested later field behavior comparisons`);
}

async function checkEarlierComposedArguments() {
  const argument = 'new Type(event, {action: input?.action, name: input?.name})';
  const expression = `target.report(${argument}, input?.id, input?.info)`;
  const prefix = 'if (!await check()) return;';
  const fixtures = [
    ['await', 'async ', `${prefix} return ${expression};`],
    ['catch', '', `try { return ${expression}; } catch (error) { return check(error); }`],
    ['single-field', 'async ', `${prefix} return ${expression.replace(', name: input?.name', '')};`],
    ['earlier-statement', 'async ',
      `${prefix} const saved = ${argument}; return ${expression.replace(argument, 'saved')};`],
  ];
  async function observe(run, present, permitted, fault) {
    const events = [], marker = {};
    const step = (name, value) => {
      events.push(name);
      if (fault === name) throw marker;
      return value;
    };
    const target = {};
    Object.defineProperty(target, 'report', {configurable: true, get() {
      return step('lookup', function (...args) {
        assert.equal(this, target);
        return step('call', args);
      });
    }});
    const input = present ? {
      get action() {
        Object.defineProperty(target, 'report', {value() {
          return step('replacement');
        }});
        return step('action', 'tap');
      },
      get name() { return step('name', 'card'); },
      get id() { return step('id', 7); },
      get info() { return step('info', 'payload'); },
    } : null;
    function Type(event, fields) { step('construct'); Object.assign(this, {event, ...fields}); }
    const check = (...args) => {
      if (!args.length) return step('check', permitted);
      assert.equal(args[0], marker);
      return step('catch', 'caught');
    };
    try {
      const result = await run(target, Type, 'event', input, check);
      return {events, result: JSON.stringify(result)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, error: 'marker'};
    }
  }
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  let comparisons = 0;
  let inline, separate;
  for (const [name, modifier, body] of fixtures) {
    const source = `export ${modifier}function run(target, Type, event, input, check) { ${body} }`;
    const input = join(root, `earlier-composed-${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    if (name === 'await') inline = await observe(original, true, true);
    if (name === 'earlier-statement') separate = await observe(original, true, true);
    for (const level of [0, 1, 2]) {
      const label = `earlier-composed-${name}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const present of [false, true]) for (const permitted of [false, true]) {
        const expected = await observe(original, present, permitted);
        for (const fault of [undefined, ...expected.events]) {
          assert.deepEqual(await observe(recovered, present, permitted, fault),
            await observe(original, present, permitted, fault), `${label} ${present} ${permitted} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  assert.ok(inline.events.includes('call') && separate.events.includes('replacement'));
  assert.notDeepEqual(inline, separate);
  console.log(`${comparisons} earlier composed argument behavior comparisons`);
}

async function checkNestedPredicateSnapshot() {
  const first = 'site.nps.observe({entrance: id, scene: self.pick?.(), timeout: time, report: void 0})';
  const call = `return Promise.all([${first}, self.next()]);`;
  const optional = call.replace('site.nps.observe', 'site.nps?.observe');
  const array = optional.replace('{entrance: id, scene: self.pick?.(), timeout: time, report: void 0}',
    '[id, self.pick?.(), time, void 0]');
  const cases = [
    ['catch', '', `try { ${call} } catch (error) { return self.catch(error); }`],
    ['await', 'async ', `await self.before; ${call}`],
    ['retained', '', `const saved = ${first}; ${call.replace(first, 'saved')}`],
    ['optional-catch', '', `try { ${optional} } catch (error) { return self.catch(error); }`],
    ['optional-await', 'async ', `await self.before; ${optional}`],
    ['array-catch', '', `try { ${array} } catch (error) { return self.catch(error); }`],
    ['array-await', 'async ', `await self.before; ${array}`],
  ];
  async function observe(run, present, stop, replace, receiver = true) {
    const trace = [], fault = {};
    const at = (event, value) => {
      trace.push(event);
      if (trace.length === stop) throw fault;
      return value;
    };
    const all = {get all() {
      return at('all lookup', function (values) {
        assert.equal(this, all);
        return at('all', values);
      });
    }};
    const nps = {get observe() {
      return at('observe lookup', function (option) {
        assert.equal(this, nps);
        if (Array.isArray(option)) return at('observe', option);
        const {entrance, scene, timeout, report} = option;
        return at('observe', [entrance, scene, timeout, report]);
      });
    }};
    const self = {
      get before() { return at('await', undefined); },
      get pick() { return at('pick lookup', present ? function () {
        assert.equal(this, self);
        if (replace) {
          Object.defineProperty(all, 'all', {value() { assert.equal(this, all); return at('replacement all', []); }});
          Object.defineProperty(nps, 'observe', {value() { return at('replacement observe'); }});
        }
        return at('pick', 'selected');
      } : undefined); },
      next() { assert.equal(this, self); return at('next', 'side'); },
      catch(error) { assert.equal(error, fault); return at('catch', 'caught'); },
    };
    const originalPromise = globalThis.Promise;
    globalThis.Promise = all;
    try {
      return {trace, value: await run({get nps() { return at('nps', receiver ? nps : null); }}, self, 'event', 7)};
    } catch (error) {
      assert.equal(error, fault);
      return {trace, threw: true};
    } finally { globalThis.Promise = originalPromise; }
  }
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  let comparisons = 0, inline, retained;
  for (const [name, modifier, body] of cases) {
    const source = `export ${modifier}function run(site, self, id, time) { ${body} }`;
    const input = join(root, `nested-predicate-snapshot-${name}.mjs`);
    writeFileSync(input, source);
    const original = await load(source);
    if (name === 'catch') inline = await observe(original, true, 0, true);
    if (name === 'retained') retained = await observe(original, true, 0, true);
    for (const level of [0, 1, 2]) {
      const output = join(root, `nested-predicate-snapshot-${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      const receivers = name.startsWith('optional-') || name.startsWith('array-') ? [false, true] : [true];
      for (const receiver of receivers) for (const present of [false, true]) {
        const baseline = await observe(original, present, 0, false, receiver);
        if (!receiver) assert.ok(!baseline.trace.includes('pick lookup') && !baseline.trace.includes('observe lookup'));
        for (let stop = 0; stop <= baseline.trace.length; ++stop) {
          assert.deepEqual(await observe(recovered, present, stop, false, receiver),
            await observe(original, present, stop, false, receiver), `${output}/${receiver}/${present}/${stop}`);
          ++comparisons;
        }
        assert.deepEqual(await observe(recovered, present, 0, true, receiver),
          await observe(original, present, 0, true, receiver));
        ++comparisons;
      }
    }
  }
  assert.ok(inline.trace.includes('all') && retained.trace.includes('replacement all'));
  console.log(`${comparisons} nested predicate snapshot behavior comparisons`);
}

async function checkComposedPredicateReferences() {
  const key = '"" + value?.syncState + "|" + value?.errorType + ""';
  const lookup = `map.get(${key})`;
  const cases = [
    {name: 'try', expression: `output.set(name, ${lookup} ?? error.OTHER_ERROR)`, caught: true},
    {name: 'await', expression: `output.set(name, ${lookup} ?? error.OTHER_ERROR)`, async: true},
    {name: 'await-try', expression: `output.set(name, ${lookup} ?? error.OTHER_ERROR)`, async: true, caught: true},
    {name: 'truth-test', expression: `output.set(name, ${lookup} || error.OTHER_ERROR)`, caught: true},
    {name: 'retained', expression: 'output.set(name, saved ?? error.OTHER_ERROR)', prefix: `const saved = ${lookup};`, caught: true},
  ];
  async function observe(run, present, result, fault, replace) {
    const trace = [], failure = {};
    const at = (event, value) => {
      trace.push(event);
      if (trace.length === fault) throw failure;
      return value;
    };
    const output = {get set() {
      return at('set read', function (...values) {
        assert.equal(this, output);
        return at('set', values);
      });
    }};
    const map = {get get() {
      return at('get read', function (key) {
        assert.equal(this, map);
        assert.equal(key, present ? 'active|network' : 'undefined|undefined');
        return at('get', result);
      });
    }};
    const value = present ? {
      get syncState() {
        if (replace) {
          Object.defineProperty(map, 'get', {value() { return at('new get', result); }});
          Object.defineProperty(output, 'set', {value() { return at('new set', 'changed'); }});
        }
        return at('state', {[Symbol.toPrimitive]() { return at('coerce state', 'active'); }});
      },
      get errorType() { return at('error type', 'network'); },
    } : null;
    const error = {get OTHER_ERROR() { return at('fallback', 'unknown'); }};
    const task = {
      fetch(name) { assert.equal(name, 'app'); return at('fetch', value); },
      fail(caught) { assert.equal(caught, failure); return at('catch', 'caught'); },
    };
    try {
      return {trace, value: await run(output, map, error, task, 'app', value)};
    } catch (caught) {
      assert.equal(caught, failure);
      return {trace, threw: true};
    }
  }
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  let comparisons = 0;
  for (const {name, expression, prefix = '', async = false, caught = false} of cases) {
    const modifier = async ? 'async ' : '';
    const parameters = 'output, map, error, task, name' + (async ? '' : ', value');
    const body = `${async ? 'const value = await task.fetch(name);' : ''} ${prefix} return ${expression};`;
    const text = `export ${modifier}function run(${parameters}) { ${caught ? `try { ${body} } catch(e) { return task.fail(e); }` : body} }`;
    const source = join(root, 'composed-predicate-' + name + '.mjs');
    writeFileSync(source, text);
    const original = await load(text);
    for (const level of [0, 1, 2]) {
      const output = join(root, 'composed-predicate-' + name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const present of [false, true]) for (const result of [undefined, null, false, 0, '', 'value']) {
        const expected = await observe(original, present, result, 0, false);
        for (let fault = 0; fault <= expected.trace.length; ++fault) {
          assert.deepEqual(await observe(recovered, present, result, fault, false),
            await observe(original, present, result, fault, false), `${output}/${present}/${result}/${fault}`);
          ++comparisons;
        }
        const replaced = await observe(original, present, result, 0, true);
        assert.equal(replaced.trace.includes('new set'), present && name === 'retained');
        assert.ok(!replaced.trace.includes('new get'));
        assert.deepEqual(await observe(recovered, present, result, 0, true), replaced);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} composed predicate Reference behavior comparisons`);
}

async function checkStagedLiteralPrefix() {
  const cases = [
    {name: 'caught', caught: true},
    {name: 'await', awaited: true},
    {name: 'await-caught', awaited: true, caught: true},
    {name: 'two-fields', caught: true, extra: ', tag: this.tag'},
    {name: 'shared', caught: true, shared: true},
    {name: 'direct-tail', caught: true, direct: true},
    {name: 'direct-tail-await', awaited: true, caught: true, direct: true},
    {name: 'direct-tail-two-objects', caught: true, direct: true, twoObjects: true},
  ];
  async function observe(Dest, select, glass, fault) {
    const events = [], marker = {};
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw marker;
      return value;
    };
    let remembered;
    const target = {get openMenu() {
      return at('member', function (...args) {
        assert.equal(this, target);
        return at('call', [...args, remembered === args[1]]);
      });
    }};
    const nav = {isSupportGlass() { return at('glass', glass); }};
    const mat = {
      get Material() {
        return at('constructor lookup', class { constructor(payload) {
          this.payload = at('construct', payload);
        }});
      },
      types: {get ADAPTIVE() { return at('type', 1); }},
      scenes: {THICK: 2}, levels: {ADAPTIVE: 3}, modes: {ADAPTIVE: 4},
    };
    const task = {
      async begin() { at('await'); },
      remember(value) { remembered = at('remember', value); },
      fail(error) { assert.equal(error, marker); return at('catch', 'caught'); },
    };
    const dest = new Dest(target, nav, mat, task, 'first');
    Object.defineProperties(dest, {
      menuTargetId: {get() {
        if (fault === 'replace') Object.defineProperty(target, 'openMenu', {
          value() { return at('replacement', 'changed'); },
        });
        return at('id', 'target');
      }},
      tag: {get() { return at('tag', 'extra'); }},
      isNewMaterialSupported: {get() { return at('selection', select); }},
      glassMaterialOptionWithSpatial: {value() {
        assert.equal(this, dest);
        return at('spatial', 'spatial material');
      }},
    });
    try {
      const value = await dest.run();
      return {events, value: JSON.stringify(value)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, threw: true};
    }
  }
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).Dest;
  let comparisons = 0;
  for (const {name, awaited, caught, extra = '', shared, direct, twoObjects} of cases) {
    const options = `{id: this.menuTargetId${extra}}`;
    const material = direct
      ? 'this.isNewMaterialSupported ? this.glassMaterialOptionWithSpatial() : void 0'
      : 'this.isNewMaterialSupported ? {systemMaterial: nav.isSupportGlass() ? ' +
        'new mat.Material({backgroundMaterial: {type: mat.types.ADAPTIVE, scenario: mat.scenes.THICK, ' +
        'level: mat.levels.ADAPTIVE, darkMode: mat.modes.ADAPTIVE}}) : void 0} : void 0';
    const body = `${awaited ? 'await task.begin();' : ''} ` +
      `${shared ? `const saved = ${options}; task.remember(saved);` : ''} ` +
      `return target.openMenu(content, ${shared ? 'saved' : options}, ` +
      `${twoObjects ? '{tag: this.tag}, ' : ''}${material});`;
    const fixture = `class Base {} export class Dest extends Base {
      constructor(target, nav, mat, task, content) {
        super();
        this.run = ${awaited ? 'async ' : ''}() => {
          ${caught ? `try { ${body} } catch (error) { return task.fail(error); }` : body}
        };
      }
    }`;
    const input = join(root, 'staged-prefix-' + name + '.mjs');
    writeFileSync(input, fixture);
    const original = await load(fixture);
    for (const level of [0, 1, 2]) {
      const output = join(root, 'staged-prefix-' + name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const select of [false, true]) for (const glass of [false, true])
        for (const fault of [undefined, 'await', 'member', 'id', 'tag', 'remember', 'selection', 'glass',
          'constructor lookup', 'type', 'construct', 'spatial', 'call', 'replace']) {
          const expected = await observe(original, select, glass, fault);
          if (fault === 'replace') assert.equal(expected.events.includes('replacement'), Boolean(shared));
          assert.deepEqual(await observe(recovered, select, glass, fault), expected,
            `${output}/${select}/${glass}/${fault}`);
          ++comparisons;
        }
    }
  }
  console.log(`${comparisons} staged literal prefix behavior comparisons`);
}

try {
  await checkNestedLaterFieldArguments();
  await checkStagedLiteralPrefix();
  await checkEarlierComposedArguments();
  await checkNestedPredicateSnapshot();
  await checkComposedPredicateReferences();
  await checkIndependentSelectionBeforeFields();
  await checkLinearLiteralReferences();
  await checkOptionalConstruction();
  await checkOptionalFieldContinuations();
  await checkConstructedFallbackArms();
  await checkNestedReferences();
  await checkAssignmentReferences();
  for (const {name, args, before = '', caught, async = true, levels = [0, 1, 2], targets = [12, 18]} of cases) {
    const input = join(root, `${name}.js`);
    const body = `${before} return ${async ? 'await ' : ''}api.nav(${args});`;
    const code = `export ${async ? 'async ' : ''}function run(api, model, route, value) {
      ${caught ? `try { ${body} } catch (error) { return model.report(error); }` : body}
    }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of targets) for (const level of levels) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const present of [false, true]) for (const select of [false, true])
        for (const fault of [undefined, 'callee', 'item', 'read', 'select', 'left', 'right', 'get ctor',
          'construct', 'later', 'replace', 'spread source', 'iterator', 'end', 'call', 'reject',
          'first base', 'second base', 'third base', 'key', 'width', 'height', 'coerce',
          'route', 'expected', 'optional base', 'lookup', 'input', 'measure', 'get collect', 'collect', 'get combine', 'combine'])
          assert.deepEqual(await observe(run, present, select, fault),
            await observe(original, present, select, fault), `${label} ${present} ${select} ${fault}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
