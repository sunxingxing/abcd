// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, directory] = process.argv.slice(2);
const root = mkdtempSync(join(directory, 'abcd-later-argument-'));
const dependency = 'export let constants; export function bind(value) { constants = value; }';
const variants = ['parameter', 'capture', 'module', 'computed', 'companion', 'constant',
  'saved-property', 'saved-property-chain', 'early-property', 'compared-property', 'compared-computed'];

function fixture(name) {
  const member = name === 'computed' ? '[item.key]' : '.send';
  const left = name === 'constant' ? '"prefix"' : 'constants.tag';
  const call = `api${member}(item?.first, item?.second, ${left} + item?.third, item.final)`;
  const normalResult = name === 'companion'
    ? `const reply = await ${call}; return await api.done(item?.first, reply);`
    : `return await ${call};`;
  const savedArguments = {
    'saved-property': 'return await api.send(item?.first, constants.tag, await api.read(item?.third), item.final);',
    'saved-property-chain': 'return await api.send(item?.first, item?.second, constants.holder.tag, await api.read(item?.third), item.final);',
    'early-property': 'const saved = constants.tag; return await api.send(item?.first, saved, await api.read(item?.third), item.final);',
    'compared-property': 'return await api.send(item?.first ?? 0, constants.flag === true);',
    'compared-computed': 'return await api.send(item?.first ?? 0, !(constants[constants.flagKey] !== true));',
  };
  const result = savedArguments[name] ?? normalResult;
  const body = `
    try { ${result} }
    catch (error) { return audit(error); }
  `;
  if (name === 'capture')
    return `export function make(constants) { return async function run(api, item, audit) { ${body} } }`;
  if (name === 'module')
    return `import {constants} from './argument-input.mjs';
      export async function run(api, item, audit) { ${body} }`;
  return `export async function run(api, item, constants, audit) { ${body} }`;
}

async function load(file, name) {
  const importFile = path => import(pathToFileURL(path));
  if (name === 'module') {
    const input = join(dirname(file), 'argument-input.mjs');
    writeFileSync(input, dependency);
    const {bind} = await importFile(input);
    const {run} = await importFile(file);
    return (api, item, constants, audit) => {
      bind(constants);
      return run(api, item, audit);
    };
  }
  const {run, make} = await importFile(file);
  return name === 'capture' ? (api, item, constants, audit) => make(constants)(api, item, audit) : run;
}

async function observe(run, input, fault) {
  const trace = [];
  const marker = new Error('original');
  const step = (name, result) => {
    trace.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const api = {};
  Object.defineProperty(api, 'send', {
    configurable: true,
    get() {
      return step('callee', function (...args) {
        assert.equal(this, api);
        step('call');
        return {then(resolve, reject) {
          trace.push('await');
          if (fault === 'reject') reject(marker);
          else resolve(args);
        }};
      });
    },
  });
  Object.defineProperty(api, 'read', {
    get() {
      return step('read-get', function (value) {
        assert.equal(this, api);
        step('read');
        return {then(resolve, reject) {
          step('read-await');
          if (fault === 'read-reject') reject(marker);
          else resolve(value);
        }};
      });
    },
  });
  api.done = function (value, reply) {
    assert.equal(this, api);
    return step('done', [value, reply]);
  };
  const item = input === 'null' ? null : {
    get key() { return step('key', 'send'); },
    get first() { return step('first', 1); },
    get second() { return step('second', 2); },
    get third() { return step('third', input === 'number' ? 3 : 'third'); },
    get final() { return step('final', 4); },
  };
  const left = {[Symbol.toPrimitive]() { return step('convert', 5); }};
  const constants = {
    get holder() { return step('holder', this); },
    get tag() {
      if (fault === 'replace')
        Object.defineProperty(api, 'send', {value: () => step('replacement')});
      return step('left', left);
    },
    get flagKey() { return step('flag-key', 'flag'); },
    get flag() {
      if (fault === 'replace')
        Object.defineProperty(api, 'send', {value: () => step('replacement')});
      return step('flag', input === 'number');
    },
  };
  const audit = error => {
    assert.ok(error === marker || error instanceof TypeError);
    return step('catch', error === marker ? 'original' : error.name);
  };
  const describe = value => value === left ? {identity: 'saved left operand'} :
    Array.isArray(value) ? value.map(describe) : value;
  const value = await run(api, item, constants, audit);
  return {trace, value: describe(value)};
}

async function checkSelectedFallbackCall() {
  const selected = 'item?.info?.id';
  const argumentsInArm = 'item, item?.info?.a ?? "", item?.info?.b ?? "", item?.info?.c ?? ""';
  const forms = [
    ['bare', 'check'],
    ['named', 'check.test'],
    ['computed', 'check[ctx.key]'],
    ['module', 'constants.test'],
    ['retained', 'check'],
    ['normal', 'check'],
    ['caught', 'check'],
    ['and', 'check.test'],
  ];
  const memberForms = ['named', 'computed', 'module', 'and'];
  async function traceCall(run, form, shape, value, fault) {
    const trace = [], marker = new Error('event');
    const step = (name, result) => {
      trace.push(name);
      if (trace.length === fault) throw marker;
      return result;
    };
    let revision = 0;
    const probe = function (input, a, b, c) {
      assert.equal(input, item);
      assert.equal(this, memberForms.includes(form) ? receiver : undefined);
      step(['inner call', a, b, c]);
      return value;
    };
    const receiver = {get test() {
      const version = revision;
      return step(['inner lookup', version], function (...args) {
        step(['inner version', version]);
        return Reflect.apply(probe, this, args);
      });
    }};
    const target = {get lookup() {
      const version = revision;
      return step(['outer lookup', version], function (first, input, matching, last) {
        assert.equal(this, target);
        assert.equal(input, item);
        assert.equal(last, true);
        return step(['outer call', version, first, matching], {then(resolve, reject) {
          try { resolve(step('await', [first, matching])); }
          catch (error) { reject(error); }
        }});
      });
    }};
    const info = {
      get id() { return step('id', 12); },
      get a() { return step('a', value); },
      get b() { return step('b', 0); },
      get c() { return step('c', false); },
    };
    const item = shape === 'absent' ? null : {
      get info() { return step(['info', ++revision], shape === 'empty' ? undefined : info); },
      get status() { return step('status', shape === 'online' ? 1 : 0); },
    };
    const ctx = {
      get online() { return step('online', 1); },
      get key() { return step('key', 'test'); },
      manager() { assert.equal(this, ctx); return step('receiver', target); },
      handle(error) { assert.equal(error, marker); return step('catch', 'handled'); },
    };
    const check = memberForms.includes(form) ? receiver : probe;
    try { return {trace, result: await run(ctx, item, check)}; }
    catch (error) {
      assert.equal(error, marker);
      return {trace, threw: true};
    }
  }
  let checked = 0;
  for (const [name, inner] of forms) {
    const prefix = name === 'module' ? "import {constants} from './argument-input.mjs';" : '';
    const retained = name === 'retained';
    const asynchronous = name !== 'normal';
    const operator = name === 'and' ? '&&' : '||';
    const statement = `return ${asynchronous ? 'await ' : ''}ctx.manager().lookup(${retained ? 'first' : selected}, item,
        item?.status === ctx.online ${operator} ${inner}(${argumentsInArm}), true);`;
    const text = `${prefix} export ${asynchronous ? 'async ' : ''}function run(ctx, item, check) {
      ${retained ? `const first = ${selected};` : ''}
      ${name === 'caught' ? `try { ${statement} } catch (error) { return ctx.handle(error); }` : statement}
    }`;
    const input = join(root, `fallback-${name}.mjs`);
    writeFileSync(input, text);
    const original = await load(input, name);
    for (const level of [0, 1, 2]) {
      const label = `fallback-${name}-O${level}`;
      const abc = join(root, label + '.abc'), output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(join(output, record.source), name);
      for (const shape of ['absent', 'empty', 'offline', 'online']) {
        for (const value of [null, undefined, false, 0, '', 'available']) {
          const expected = await traceCall(original, name, shape, value, 0);
          if (shape === 'offline') {
            assert.deepEqual(expected.trace[retained ? 3 : 1], ['outer lookup', retained ? 1 : 0]);
          }
          if (name === 'and' ? shape === 'offline' : shape === 'online') {
            assert.ok(!expected.trace.some(event => event[0] === 'inner call'));
          }
          for (let fault = 0; fault <= expected.trace.length; ++fault) {
            assert.deepEqual(await traceCall(recovered, name, shape, value, fault),
              await traceCall(original, name, shape, value, fault), `${label}/${shape}/${String(value)}/${fault}`);
            ++checked;
          }
        }
      }
    }
  }
  console.log(`${checked} short-circuit fallback argument comparisons`);
}

let comparisons = 0;
try {
  await checkSelectedFallbackCall();
  for (const name of variants) {
    const input = join(root, name + '.mjs');
    writeFileSync(input, fixture(name));
    const original = await load(input, name);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=13',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(join(output, record.source), name);
      for (const input of ['null', 'number', 'string']) {
        for (const fault of [undefined, 'key', 'callee', 'first', 'second', 'holder', 'left', 'third', 'convert',
          'final', 'read-get', 'read', 'read-await', 'read-reject', 'call', 'reject', 'done', 'replace',
          'flag-key', 'flag']) {
          assert.deepEqual(await observe(recovered, input, fault), await observe(original, input, fault),
            `${label} ${input} ${fault}`);
          comparisons++;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
