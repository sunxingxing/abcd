// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'initialized-literal-arms-'));
const declaration = 'let payload = 5; export function change(value) { payload = value; }';
const args = '(target, a, b, flag = false, fallback)';
const options = 'flag ? {mode: 10, payload} : {mode: 20, payload}';
const body = (expression, prefix = '') =>
  `{ try { return ${prefix}target.emit(a, b, ${expression}); } catch (error) { return fallback(error); } }`;
const cases = [
  {name: 'async_class', source: `${declaration} export class Handler { async prepare${args} ${body(options, 'await ')} }`},
  {name: 'sync_class', source: `${declaration} export class Handler { prepare${args} ${body(options)} }`},
  {name: 'async_function', source: `${declaration} export async function prepare${args} ${body(
    options.replace('mode: 20, payload', 'mode: 20, payload: alt'), 'await ')} const alt = 6;`},
  {name: 'closure_class', source: `export function make(seed) { let payload = seed();
    return class Handler { async prepare${args} ${body(options, 'await ')} }; }`},
  {name: 'captured_local', source: `export async function prepare${args} { let payload = b;
    const read = () => payload; try { return await target.emit(a, b, ${options}).then(read); }
    catch (error) { return fallback(error); } }`},
  {name: 'uninitialized', source: `export function make(sink, seed) {
    class Handler { async prepare${args} ${body(options, 'await ')} }
    sink(Handler); let payload = seed(); return Handler;
  }`, escapes: true},
  {name: 'foreign_effect', source: `${declaration} export async function prepare${args}
    ${body(options.replace('mode: 10', 'mode: (a(), 10)'), 'await ')}`, rejected: true},
];
const load = async source =>
  import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);

async function observe(module, flag, fault, escapes) {
  const trace = [];
  const marker = new Error('injected error');
  const first = () => trace.push('independent operand effect');
  const second = 41;
  if (module.change) module.change(5);
  const target = {
    get emit() {
      trace.push('read member');
      if (fault === 'read') throw marker;
      if (module.change) module.change(19);
      Object.defineProperty(target, 'emit', {value() {
        throw new Error('member read twice');
      }});
      return function (a, b, options) {
        trace.push(['invoke', this === target, a === first, b === second, options]);
        if (fault === 'call') throw marker;
        if (fault === 'await') return Promise.reject(marker);
        return options.mode;
      };
    },
  };
  const fallback = error => {
    trace.push(['fallback', error === marker ? 'marker' : error.name]);
    return 'caught';
  };
  let prepare = module.prepare;
  if (module.Handler) prepare = new module.Handler().prepare;
  if (module.make) {
    if (escapes) {
      let pending;
      module.make(Handler => { pending = new Handler().prepare(target, first, second, flag, fallback); },
        () => second);
      return {trace, result: await pending};
    }
    prepare = new (module.make(() => second))().prepare;
  }
  try {
    return {trace, result: await prepare(target, first, second, flag, fallback)};
  } catch (error) {
    return {trace, thrown: error === marker ? 'marker' : error.name};
  }
}

const formatted = 'parseInt(source.mark) <= limit.max ? format.name(context(state), parseInt(source.mark))';
const label = `${formatted} : source.label`;
const optionalLabel = `${formatted} : source?.label`;
const resource = value => `{id: 1, type: 2, params: [${value}], bundle: "b", module: "m"}`;
const referenceArm = `source?.cloud ? (${label}) + "," +
  target.send(context(state), ${resource('source?.count')}, source?.count) :
  target.emit(context(state), ${resource(optionalLabel)}, ${optionalLabel})`;

function observeReferenceArm(run, cloud, mark, fault) {
  const trace = [];
  const marker = new Error('original error');
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw marker;
    return value;
  };
  let escaped, selected;
  let count = 0;
  const member = kind => {
    selected = kind;
    return event(`${kind} getter`, function (receiver, options, param) {
      assert.equal(this, target);
      assert.equal(receiver, state);
      assert.ok(!escaped || escaped === options);
      trace.push([Object.keys(options), options.params, param]);
      return event('inner call', `${kind}:${param}`);
    });
  };
  const target = {get send() { return member('send'); }, get emit() { return member('emit'); }};
  const outer = {
    get done() {
      return event('outer getter', function (value) {
        assert.equal(this, outer);
        return event('outer call', value);
      });
    },
  };
  const source = {
    get cloud() { return event('cloud', cloud); },
    get mark() { return event('mark', mark); },
    get label() { return event('label', 'marked'); },
    get count() { return event('count', ++count); },
    get kind() { return event('kind', 'kind'); },
  };
  const format = {name(receiver, value) { assert.equal(this, format); assert.equal(receiver, state);
    return event('format', `#${value}`); }};
  const state = {head(value) { assert.equal(this, state); return event('earlier', value); }};
  const context = receiver => {
    if (selected) Object.defineProperty(target, selected, {value() { throw new Error('member read twice'); }});
    return event('context', receiver);
  };
  try {
    const result = run(outer, target, source, format, {max: 1}, context, state,
      value => { escaped = event('escape', value); }, callback => event('callback', callback()));
    return {trace, result};
  } catch (error) {
    assert.equal(error, marker);
    return {trace, thrown: true};
  }
}

async function compareReferenceArms() {
  const cases = {
    reference_arm: `return outer.done(${referenceArm});`,
    captured_reference_arm: `return callback(() => outer.done(state.head(source.kind) + "," + (${referenceArm})));`,
    reordered_reference_fields: `return outer.done(${referenceArm.replaceAll(
      /id: 1, type: 2, params: (\[[^\]]*\])/g, 'params: $1, type: 2, id: 1')});`,
    escaped_reference_object: `const data = ${resource('source?.count')}; effect(data);
      return outer.done(source?.cloud ? target.send(context(state), data, source?.count) :
        target.emit(context(state), data, source?.label));`,
  };
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(outer, target, source, format, limit, context, state, effect, callback) { ${body} }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}-O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source)));
      for (const cloud of [true, false]) for (const mark of [0, 2]) {
        for (const fault of ['', 'outer getter', 'kind', 'earlier', 'cloud', 'mark', 'context', 'format',
          'label', 'send getter', 'emit getter', 'count', 'inner call', 'outer call', 'escape']) {
          assert.deepEqual(observeReferenceArm(recovered.run, cloud, mark, fault),
            observeReferenceArm(original.run, cloud, mark, fault), `${name}-O${opt}/${cloud}/${mark}/${fault}`);
        }
      }
    }
  }
}

try {
  for (const {name, source, escapes, rejected} of cases) {
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const executable = records.filter(row => row.source_status !== 2);
      assert.equal(executable.length, 1, `${name}-O${opt}`);
      const [record] = executable;
      assert.equal(record.source_status, rejected ? 3 : 0,
        `${name}-O${opt} ${JSON.stringify(record.source_failure)}`);
      if (rejected) {
        assert.equal(record.source_failure.call_reference.temporary, 4);
        const {trace} = await observe(original, true);
        assert.deepEqual(trace.slice(0, 2), ['read member', 'independent operand effect']);
        continue;
      }
      const recovered = await load(readFileSync(join(output, record.source)));
      for (const flag of [true, false, undefined]) {
        for (const fault of ['', 'read', 'call', ...(name === 'sync_class' ? [] : ['await'])]) {
          assert.deepEqual(await observe(recovered, flag, fault, escapes),
            await observe(original, flag, fault, escapes), `${name}-O${opt} ${flag} ${fault}`);
        }
      }
      if (escapes) assert.deepEqual((await observe(recovered, true, '', true)).trace,
        ['read member', ['fallback', 'ReferenceError']]);
    }
  }
  await compareReferenceArms();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
