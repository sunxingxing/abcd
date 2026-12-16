// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const provider = 'export let codec; export function install(value) { codec = value; }';
const source = `import {codec} from './codec.mjs';
export function nested(input, recover) {
  try {
    const saved = input.flag();
    input.between();
    return [{kind: 1, code: input.code, value: saved ? codec.left(input) : codec.right(input)}];
  } catch (error) { return recover(error); }
}
export function outside(input, recover) {
  const saved = input.flag();
  try {
    return {code: input.code, value: saved ? codec.left(input) : codec.right(input)};
  } catch (error) { return recover(error); }
}
export async function suspended(input, recover) {
  try {
    const saved = await input.flag();
    if (input.allowed) {
      return [{kind: 1, code: input.code, value: saved ? codec.left(input) : codec.right(input)}];
    }
    return [];
  } catch (error) { return recover(error); }
}`;

async function observe(run, install, name, value, allowed, fault) {
  const trace = [];
  const sentinel = Symbol('failure');
  const event = (site, result) => {
    trace.push(site);
    if (site === fault) throw sentinel;
    return result;
  };
  const phase = side => function (argument) {
    assert.equal(this, codec);
    assert.equal(argument, input);
    return event(side, side);
  };
  const codec = {
    get left() { return event('get left', phase('left')); },
    get right() { return event('get right', phase('right')); },
  };
  const input = {
    flag() {
      assert.equal(this, input);
      return event('flag', name === 'suspended' ? {then(resolve, reject) {
        trace.push('resume');
        if (fault === 'resume') reject(sentinel);
        else resolve(value);
      }} : value);
    },
    between() { assert.equal(this, input); event('between'); },
    get allowed() { return event('allowed', allowed); },
    get code() { return event('code', 42); },
  };
  install(codec);
  try {
    const result = await run(input, error => {
      assert.equal(error, sentinel);
      return event('catch', 'caught');
    });
    const object = Array.isArray(result) ? result[0] : result;
    const fields = object && typeof object === 'object'
      ? Object.getOwnPropertyDescriptors(object) : undefined;
    return {trace, result, fields};
  } catch (error) {
    assert.equal(error, sentinel);
    return {trace, escaped: true};
  }
}

function observeConstruction(run, enabled, blank, fault) {
  const trace = [];
  const sentinel = {};
  const event = (site, result) => {
    trace.push(site);
    if (site === fault) throw sentinel;
    return result;
  };
  let afterLookup = false;
  function Options(fields) {
    assert.equal(new.target, Options);
    event('construct');
    this.fields = fields;
  }
  const types = {
    get Options() {
      afterLookup = true;
      return event('lookup', Options);
    },
  };
  const device = enabled ? {
    model() {
      assert.equal(this, device);
      const phase = afterLookup ? 'late' : 'early';
      return event(`${phase} model`, {toString() { return event(`${phase} conversion`, phase); }});
    },
    version() { assert.equal(this, device); return event('version', 6); },
  } : null;
  const options = {get names() { return {get type() { return event('kind', 'share'); }}; }};
  const empty = {test() { assert.equal(this, empty); return event('test', blank); }};
  const extra = {};
  try {
    const result = run(types, options, device, empty, extra);
    assert.ok(result instanceof Options);
    assert.equal(result.fields.extra, extra);
    return {trace, fields: Object.getOwnPropertyDescriptors(result.fields)};
  } catch (error) {
    assert.equal(error, sentinel);
    return {trace, threw: true};
  }
}

async function compareSavedArguments(root) {
  const literal = '{weak: new kit.Wrapper(key), info: {token: kit.info}}';
  const program = {
    retained: `let saved; kit.primary.set(key, saved = ${literal}); return kit.secondary.register(key, saved);`,
    trailing: `let saved; kit.primary.set(saved = ${literal}, kit.right()); return kit.secondary.register(key, saved);`,
    leading: `let saved; kit.primary.set(kit.left(), saved = ${literal}); return kit.secondary.register(key, saved);`,
    reused: `let saved; return kit.primary.set(saved = ${literal}, saved);`,
    branch: `let saved;
      if (key) { kit.primary.set(key, saved = ${literal}); } else saved = kit.other();
      return kit.secondary.register(key, saved);`,
    prior: `const saved = ${literal}; kit.primary.set(key, saved); return kit.secondary.register(key, saved);`,
    sole: `return kit.primary.set(key, ${literal});`,
    constructor: 'let saved; kit.primary.set(key, saved = new kit.Wrapper(key)); return kit.secondary.register(key, saved);',
  };
  const observe = (run, key, fault, replace) => {
    const trace = [];
    const marker = new RangeError('retained result');
    const step = (event, result) => {
      trace.push(event);
      if (event === fault) throw marker;
      return result;
    };
    const other = {};
    let passed;
    const shape = value => {
      if (value instanceof Wrapper) return ['wrapper', value.key];
      if (value === other) return 'other';
      if (value && typeof value === 'object') {
        return ['literal', Object.getPrototypeOf(value) === Object.prototype,
          Object.getOwnPropertyDescriptor(value, 'weak')?.value.key,
          Object.getOwnPropertyDescriptor(value, 'info')?.value.token];
      }
      return value;
    };
    function Wrapper(value) {
      assert.equal(new.target, Wrapper);
      this.key = step('construct', value);
    }
    const target = {};
    Object.defineProperty(target, 'set', {configurable: true, get() {
      return step('lookup', fault === 'noncallable' ? 42 : function (...args) {
        assert.equal(this, target);
        passed = args.find(value => value && typeof value === 'object');
        step(['arguments', args.map(shape), args.length === 2 && args[0] === args[1]]);
        return step('invoke', passed);
      });
    }});
    const secondary = {register(which, value) {
      assert.equal(this, secondary);
      assert.equal(which, key);
      step(['registered', shape(value), value === passed]);
      return step('register', value);
    }};
    const kit = {
      get primary() { return step('receiver', target); },
      get secondary() { return step('after', secondary); },
      get Wrapper() {
        if (replace) Object.defineProperty(target, 'set', {configurable: true, value: function (first, second) {
          assert.equal(this, target);
          passed = second;
          return step('replacement', first);
        }});
        return step('constructor', Wrapper);
      },
      get info() { return step('nested field', 'info'); },
      left() { assert.equal(this, kit); return step('left', 13); },
      right() { assert.equal(this, kit); return step('right', 17); },
      other() { assert.equal(this, kit); return step('other', other); },
    };
    try {
      const value = run(kit, key);
      return {trace, value: shape(value), isArgument: value === passed};
    } catch (error) {
      return {trace, threw: error === marker ? 'sentinel' : error.name};
    }
  };
  let checks = 0;
  for (const [name, body] of Object.entries(program)) {
    const source = `export function run(kit, key) { ${body} }\n`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(root, `saved-${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `saved-${name}-API${api}-O${opt}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)).href)).run;
      for (const fault of [undefined, 'receiver', 'lookup', 'constructor', 'construct', 'nested field',
        'left', 'right', 'invoke', 'after', 'register', 'noncallable', 'replacement', 'other']) {
        for (const key of [0, 13]) for (const replace of [false, true]) {
          assert.deepEqual(observe(actual, key, fault, replace), observe(original, key, fault, replace),
            `${label}, fault=${fault}, key=${key}, replace=${replace}`);
          ++checks;
        }
      }
    }
  }
  return checks;
}

const root = mkdtempSync(join(tmpdir(), 'abcd-retained-literal-predicate-'));
const load = file => import(pathToFileURL(file));
try {
  const fixture = join(root, 'predicate.js');
  writeFileSync(fixture, source);
  writeFileSync(join(root, 'original.mjs'), source);
  writeFileSync(join(root, 'codec.mjs'), provider);
  const expected = await load(join(root, 'original.mjs'));
  const reference = await load(join(root, 'codec.mjs'));
  let compared = 0;
  for (const api of [12, 18]) for (const level of [0, 1, 2]) {
    const out = join(root, `api${api}-O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${out}.abc`, fixture]);
    execFileSync(engine, [`${out}.abc`, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `API ${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
    const generated = join(out, record.source);
    writeFileSync(join(dirname(generated), 'codec.mjs'), provider);
    const actual = await load(generated);
    const generatedProvider = await load(join(dirname(generated), 'codec.mjs'));
    for (const name of ['nested', 'outside', 'suspended']) {
      for (const value of [undefined, null, false, 0, '', true, Symbol('flag')]) {
        for (const allowed of name === 'suspended' ? [false, true] : [true]) {
          for (const fault of [undefined, 'flag', 'resume', 'between', 'allowed', 'code',
            'get left', 'left', 'get right', 'right']) {
            assert.deepEqual(await observe(actual[name], generatedProvider.install, name, value, allowed, fault),
              await observe(expected[name], reference.install, name, value, allowed, fault),
              `${name}/API ${api}/O${level}/${fault}`);
            ++compared;
          }
        }
      }
    }
  }
  console.log(`${compared} retained predicate behavior comparisons`);
  let constructions = 0;
  for (const [name, test] of Object.entries({
    single: 'empty.test(device?.model())',
    compound: 'empty.test(device?.model()) && empty.test(device?.version())',
  })) {
    const text = `export function construct(types, config, device, empty, extra) {
      const info = ${test} ? 'default' : String(device?.model() || '');
      return new types.Options({target: config.names.type, info,
        model: String(device?.model() || ''), version: String(device?.version() || ''), extra});
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(text)}`)).construct;
    const file = join(root, name + '.js');
    writeFileSync(file, text);
    for (const level of [0, 1, 2]) {
      const out = join(root, `${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, file]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const {construct} = await load(join(out, record.source));
      for (const enabled of [false, true]) for (const blank of [false, true]) {
        for (const fault of [undefined, 'early model', 'early conversion', 'test', 'lookup',
          'kind', 'late model', 'late conversion', 'version', 'construct']) {
          assert.deepEqual(observeConstruction(construct, enabled, blank, fault),
            observeConstruction(original, enabled, blank, fault), `${name}/O${level}/${fault}`);
          ++constructions;
        }
      }
    }
  }
  console.log(`${constructions} retained construction behavior comparisons`);
  console.log(`${await compareSavedArguments(root)} retained literal argument behavior comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
