// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-mixed-literal-construction-'));
const variants = {
  array: '[mark(0)]',
  object: '{own: mark(0)}',
  nested: '[{own: mark(0)}, [mark(1)]]',
  called: 'service.wrap([mark(0), mark(1)])',
};
const checkedVariants = {
  checkedArgument: 'return sink.send({items: [{label: choose ? left() : right(), details: service.wrap([mark(0), mark(1)])}]});',
  checkedReturn: 'return [{label: choose ? left() : right(), details: service.wrap([mark(0)])}];',
  selectedFields: `return sink.send({
    size: input.size ?? choose,
    spacing: input.spacing ?? 0,
    style: service.wrap(input.style ?? ''),
    weight: service.wrap(input.weight ?? ''),
    family: input.family ?? '',
    marker: mark
  });`,
};
const selectedCaption = 'input.missing || input.leading ? "@" + input.name + ":" + input.data?.title : input.data?.title';
const childFields = 'font: { size: 12 }, own: input.brand ? "right" : input.secondary, align: input.align';
const independentObject = `{ caption: ${selectedCaption}, actor: mark(0), button: { enabled: true }, style: { ${childFields} } }`;
const independentVariants = {
  independentReturn: `return ${independentObject};`,
  independentConstructor: `return new sink.View(choose, ${independentObject});`,
};
const selectedCall = 'service.wrap(input.base + input.data?.title)';
const armCalls = `choose ? {first: ${selectedCall}, second: ${selectedCall}} : undefined`;
const suffixCall = 'service.wrap({own: mark(0), items: []}).own';
const armSuffix = `choose ? input.base + ${suffixCall} : input.data?.title + ${suffixCall}`;
const conditionalCallVariants = {
  conditionalFields: `return sink.send({items: ${armCalls}});`,
  conditionalSiblings: `return sink.send({
    header: {enabled: true, title: input.brand ? left() : right()},
    items: ${armCalls},
    tail: mark(1)
  });`,
  conditionalFieldSuffix: `return sink.send({title: ${armSuffix}, tail: mark(1)});`,
  conditionalArgumentSuffix: `return sink.send(${armSuffix});`,
};

async function checkSendableClassReads() {
  const source = `"use shared";
export class Probe {
  static get x() { return 4; }
  static get y() { return 9; }
  constructor() { "use sendable"; }
  array() { return [Probe.x, Probe.y, Probe.x, Probe.y, Probe.x]; }
  object() { return {x: Probe.x, y: Probe.y}; }
}`;
  const input = join(root, 'sendable-class-reads.ts');
  writeFileSync(input, source);
  const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).Probe;
  const expected = await load(source);
  const observe = (Probe, method, failAt) => {
    const events = [];
    const marker = {};
    for (const key of ['x', 'y']) Object.defineProperty(Probe, key, {configurable: true, get() {
      assert.equal(this, Probe);
      events.push(key);
      if (events.length === failAt) throw marker;
      return events.length;
    }});
    try {
      const result = new Probe()[method]();
      return {events, keys: Reflect.ownKeys(result), descriptors: Object.getOwnPropertyDescriptors(result)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, threw: true};
    }
  };
  let cases = 0;
  for (const optimization of [0, 1, 2]) {
    const output = join(root, `sendable-class-reads-O${optimization}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--value-source']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
    const actual = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const [method, calls] of [['array', 5], ['object', 2]]) for (let fault = 0; fault <= calls; ++fault) {
      assert.deepEqual(observe(actual, method, fault), observe(expected, method, fault));
      ++cases;
    }
  }
  return cases;
}

async function traceSpreadFields(run, fault) {
  const events = [];
  const sentinel = {};
  const note = (event, value) => {
    events.push(event);
    if (event === fault) throw sentinel;
    return value;
  };
  const items = {
    [Symbol.iterator]() {
      note('iterator');
      let done = false;
      return {next() {
        note('next');
        if (done) return {done};
        done = true;
        return {get value() { return note('value', 7); }};
      }};
    },
  };
  const data = {
    get key() { return note('key', { [Symbol.toPrimitive]() { return note('coerce key', 'label'); } }); },
    get label() { return note('label', 11); },
    get tail() { return note('tail', 13); },
    get props() { return note('props', {get field() { return note('field', 19); }}); },
    make() { assert.equal(this, data); return Promise.resolve().then(() => note('resume', 17)); },
  };
  try {
    const result = await run(items, data);
    return {events, result: result === sentinel ? 'caught' : result};
  } catch (error) {
    return {events, thrown: error === sentinel ? 'sentinel' : error.name};
  }
}

async function checkSpreadFields() {
  const bodies = {
    afterSpread: 'return [...items, {label: data.label}, data.tail];',
    beforeSpread: 'return [{label: data.label}, ...items, data.tail];',
    insideObject: 'return [...items, {child: {label: data.label}}, data.tail];',
    insideTry: 'try { return [...items, {label: data.label}, data.tail]; } catch (error) { return error; }',
    computedField: 'return [...items, {[data.key]: data.label}, data.tail];',
    spreadField: 'return [...items, {...data.props, child: {label: data.label}}, data.tail];',
    siblings: 'return [{label: data.label}, ...items, {tail: data.tail}, {label: data.label}];',
    suspendedField: 'return [...items, {label: await data.make()}, data.tail];',
    caughtObservation: `let entry; try { return [...items, (entry = {label: data.label}), data.tail]; }
      catch (error) { return [error, entry]; }`,
  };
  let cases = 0;
  for (const [name, body] of Object.entries(bodies)) {
    const source = `export ${name === 'suspendedField' ? 'async ' : ''}function run(items, data) { ${body} }`;
    const input = join(root, `${name}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const optimization of [0, 1, 2]) {
      const output = join(root, `${name}-API18-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      if (name === 'caughtObservation') {
        // A catch read is a separate observation of the allocation identity.
        assert.equal(record?.source_status, 3);
        assert.ok(record.source_failure?.causes.some(cause =>
          cause.domain === 'abcd::source::ArrayInitializationError' && cause.value === 11));  // kSharedOperand
        cases++;
        continue;
      }
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const emitted = readFileSync(join(output, record.source), 'utf8');
      const actual = (await import('data:text/javascript,' + encodeURIComponent(emitted))).run;
      for (const fault of [null, 'iterator', 'next', 'value', 'key', 'coerce key', 'label', 'tail', 'props', 'field', 'resume']) {
        assert.deepEqual(await traceSpreadFields(actual, fault), await traceSpreadFields(expected, fault), `${output}/${fault}`);
        cases++;
      }
    }
  }
  return cases;
}

function observeFallthrough(run, kind, fault) {
  const events = [];
  const marker = new Error('marker');
  let reads = 0;
  const note = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const value = { [Symbol.toPrimitive]() { note(`convert ${reads + 1}`); return 7; } };
  const env = {
    get one() { note(`one ${++reads}`); return reads; },
    get two() { note(`two ${reads}`); return reads * 2; },
  };
  const sink = {set result(item) { note('store'); events.push(item); }};
  try {
    run(kind, value, env, sink);
  } catch (error) {
    assert.equal(error, marker);
    events.push('thrown');
  }
  return events;
}

async function checkFallthrough() {
  let cases = 0;
  for (const [count, fallthrough] of [[3, 1], [6, 3]]) {
    const assign = i => `value = {width: -input, names: [${i}, ${i + 1}], one: env.one, two: env.two};`;
    const ordinary = Array.from({length: count - 1}, (_, i) => `case ${i}: ${assign(i)} break;`).join('\n');
    const chain = Array.from({length: fallthrough}, (_, i) => `case ${count + i}: ${assign(count + i)}`).join('\n');
    const source = `export function run(kind, input, env, sink) {
      let value;
      switch (kind) {
        ${ordinary}
        ${chain}
        default: ${assign(count + fallthrough)}
      }
      sink.result = value;
    }`;
    const input = join(root, `fallthrough-${count}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `fallthrough-${count}-API${api}-O${level}`;
      const output = join(root, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      const faults = [null, 'store'];
      for (let i = 1; i <= fallthrough + 1; ++i) faults.push(`convert ${i}`, `one ${i}`, `two ${i}`);
      for (const kind of [0, count - 2, count, count + fallthrough - 1, -1])
        for (const fault of faults) {
          assert.deepEqual(observeFallthrough(actual, kind, fault), observeFallthrough(expected, kind, fault),
            `${label}/${kind}/${fault}`);
          ++cases;
        }
    }
  }
  return cases;
}

function trace(run, choose, fault, early, caption) {
  const events = [];
  const sentinel = new RangeError('sentinel');
  const first = {};
  const second = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw sentinel;
    return value;
  };
  const mark = index => event('mark ' + index, index === 0 ? first : second);
  function describe(value) {
    if (value === first) return 'first identity';
    if (value === second) return 'second identity';
    if (value === mark) return 'mark identity';
    if (value === null || typeof value !== 'object') return value;
    return [Array.isArray(value), Reflect.ownKeys(value).map(key => {
      const {value: property, writable, enumerable, configurable} = Object.getOwnPropertyDescriptor(value, key);
      return [key, describe(property), writable, enumerable, configurable];
    })];
  }
  const service = {
    get wrap() { return event('get wrap', function (value) {
      events.push(['wrap receiver', this === service]);
      return event('wrap', value);
    }); },
  };
  const input = {
    get size() { return event('get size', choose ? null : first); },
    get spacing() { return event('get spacing', choose ? second : undefined); },
    get style() { return event('get style', choose ? first : null); },
    get weight() { return event('get weight', choose ? '' : second); },
    get family() { return event('get family', choose ? undefined : false); },
    get missing() { return event('get missing', caption === 'short'); },
    get leading() { return event('get leading', choose); },
    get name() { return event('get name', 'author'); },
    get data() { return event('get data', caption === 'absent' ? undefined : {
      get title() { return event('get title', 'quote'); },
    }); },
    get base() {
      if (caption === 'replace') {
        Object.defineProperty(service, 'wrap', {configurable: true, value(value) {
          events.push(['replacement receiver', this === service]);
          return event('replacement', value);
        }});
      }
      return event('get base', {[Symbol.toPrimitive]() { return event('coerce base', 1); }});
    },
    get brand() { return event('get brand', !choose); },
    get secondary() { return event('get secondary', second); },
    get align() { return event('get align', first); },
    consume(read) { events.push(['consume', read()]); },
  };
  const sink = {
    get send() { return event('get send', function (value) {
      events.push(['send receiver', this === sink]);
      return event('send', value);
    }); },
    get View() { return event('get View', function View(parent, props) {
      assert.equal(new.target, View);
      assert.equal(parent, choose);
      return event('construct View', props);
    }); },
    fail(error) { events.push(['catch', this === sink, error === sentinel, error.name]); return error; },
  };
  const previous = Object.getOwnPropertyDescriptor(Object.prototype, 'own');
  Object.defineProperty(Object.prototype, 'own', {configurable: true, set() { events.push('inherited setter'); }});
  try {
    const left = () => event('left', first);
    const right = () => event('right', second);
    let result;
    if (early === undefined) {
      result = run(sink, service, choose, left, right, mark, input);
    } else {
      const after = run(before => {
        if (early) result = before(sink, choose, left, right, mark, input);
      }, service);
      if (!early) result = after(sink, choose, left, right, mark, input);
    }
    events.push(['result', result === sentinel ? 'sentinel' : result instanceof Error ? result.name : describe(result)]);
  } catch (error) {
    events.push(['throw', error.name, error === sentinel]);
  } finally {
    if (previous) Object.defineProperty(Object.prototype, 'own', previous);
    else delete Object.prototype.own;
  }
  return events;
}

try {
  let cases = await checkSpreadFields() + await checkFallthrough();
  const fixtures = new Map(Object.entries(variants).map(([name, details]) =>
    [name, `export function run(sink, service, choose, left, right, mark) {
      try {
        return sink.send({items: [{label: choose ? left() : right(), details: ${details}}]});
      } catch (error) {
        return sink.fail(error);
      }
    }`]));
  for (const [name, body] of Object.entries(checkedVariants)) {
    fixtures.set(name, `export function run(probe, initial) {
      const action = (sink, choose, left, right, mark, input) => {
        try { ${body} } catch (error) { return sink.fail(error); }
      };
      probe(action);
      let service = initial;
      return action;
    }`);
  }
  fixtures.set('initializedField', `export function run(sink, service, choose, left, right, mark, input) {
    const family = input.family ?? 'fallback';
    try {
      input.consume(() => family);
      return sink.send({
        size: input.size,
        style: service.wrap(input.style ?? ''),
        weight: service.wrap(input.weight ?? ''),
        family
      });
    } catch (error) { return sink.fail(error); }
  }`);
  for (const [name, body] of Object.entries({...independentVariants, ...conditionalCallVariants})) {
    fixtures.set(name, `export function run(sink, service, choose, left, right, mark, input) { ${body} }`);
  }
  for (const [name, source] of fixtures) {
    const checked = Object.hasOwn(checkedVariants, name);
    const independent = Object.hasOwn(independentVariants, name);
    const conditionalCall = Object.hasOwn(conditionalCallVariants, name);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    const apis = independent || conditionalCall ? [18] : checked || name === 'initializedField' ? [12, 24] : [12];
    for (const api of apis) for (const optimization of [0, 1, 2]) {
      const output = join(root, `${name}-API${api}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/API${api}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      const faults = conditionalCall ? [null, 'get send', 'get brand', 'get wrap', 'get base', 'get data',
        'get title', 'coerce base', 'wrap', 'replacement', 'mark 0', 'mark 1', 'send'] :
        independent ? [null, 'get View', 'get missing', 'get leading', 'get name', 'get data',
        'get title', 'mark 0', 'get brand', 'get secondary', 'get align', 'construct View'] :
        name === 'selectedFields' || name === 'initializedField' ?
        [null, 'get send', 'get size', 'get spacing', 'get style', 'get weight', 'get family', 'get wrap', 'wrap', 'send'] :
        [null, 'get send', 'left', 'right', 'mark 0', 'mark 1', 'get wrap', 'wrap', 'send'];
      const captions = conditionalCall ? ['absent', 'present', 'replace'] :
        independent ? ['absent', 'present', 'short'] : [undefined];
      for (const early of checked ? [false, true] : [undefined]) for (const choose of [false, true])
        for (const caption of captions)
        for (const fault of faults) {
          assert.deepEqual(trace(actual, choose, fault, early, caption), trace(expected, choose, fault, early, caption),
            `${name}/API${api}/O${optimization}/${early}/${choose}/${caption}/${fault}`);
          cases++;
        }
    }
  }
  cases += await checkSendableClassReads();
  console.log(JSON.stringify({cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
