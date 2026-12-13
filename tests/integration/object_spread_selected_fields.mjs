// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-spread-selected-fields-'));
const literalStagedStorageCheck = 8; // EvaluationInputCheck::kLiteralStagedStorage in the manifest.
const cases = {
  global: 'return {...input, code: parseInt(input.code || 0, 10), subCode: parseInt(input.subCode || 0, 10)};',
  member: 'return {...input, code: parseInt(input.code || 0, 10), subCode: receiver.parse(input.subCode || 0, 10)};',
  spreadAgain: 'return {...input, code: parseInt(input.code || 0, 10), ...next(), subCode: parseInt(input.subCode || 0, 10)};',
  conditional: 'if (flag) return {...input, code: parseInt(input.code || 0, 10), subCode: parseInt(input.subCode || 0, 10)}; return {...input, code: 0};',
  retained: 'return {...input, code: parseInt(input.code, 10), subCode: parseInt(input.subCode, 10)};',
  booleanGuard: `let value; return {...input,
    code: parseInt((value = input.code) === true || value === false ? value : '0', 10)};`,
  nullGuard: `let value; return {...input,
    code: parseInt((value = input.code) !== null && value !== undefined ? value : '0', 10)};`,
  nested: `return {...next({code: flag ? input.code : input.subCode,
    subCode: flag ? input.subCode : input.code}, input.tail), label: 'result'};`,
  nestedMember: `return {lead: input.tail, ...receiver.expand({code: flag ? input.code : input.subCode,
    subCode: flag ? input.subCode : input.code}, input.code), label: 'result'};`,
  observed: `const args = {code: flag ? input.code : input.subCode, subCode: flag ? input.subCode : input.code};
    return {...next(args, input.tail), copy: args};`,
  caught: `try { return {...input, code: parseInt(input.code || 0, 10), subCode: parseInt(input.subCode || 0, 10)}; }
    catch (error) { return receiver.fail(error); }`,
  asyncBefore: 'await next(); return {...input, code: parse(input.code || 0, 10)};',
  asyncAfter: 'const result = {...input, code: parse(input.code || 0, 10)}; await next(result); return result;',
  spreadUpdate: 'return {...input, label: "owned", count: ++this.count, last: input.tail};',
  spreadAssignment: 'return {label: "owned", ...input, count: this.count = receiver.replacement()};',
  spreadBeforeLookup: `const payload = {...input, count: --this.count};
    return receiver.host().finish(payload, payload);`,
  spreadConditionalUpdate: 'if (flag) return {...input, count: ++this.count}; return {count: 0};',
  spreadInterveningEffect: 'return {...input, count: (receiver.trace(), ++this.count)};',
};
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

async function observe(run, code, subCode, fault, flag) {
  const events = [];
  const marker = {};
  const symbol = Symbol('tag');
  const step = (site, value) => {
    events.push(site);
    if (site === fault) throw marker;
    return value;
  };
  const target = Object.assign(Object.create(null), {
    code, subCode, ['__proto__']: 'own prototype key', [symbol]: 'symbol',
  });
  Object.defineProperty(target, 'hidden', {value: 1});
  Object.defineProperty(target, 'tail', {enumerable: true, get() { return step('getter', 'tail'); }});
  let codeReads = 0;
  let subCodeReads = 0;
  const input = new Proxy(target, {
    ownKeys(value) { return step('ownKeys', Reflect.ownKeys(value)); },
    getOwnPropertyDescriptor(value, key) {
      return step(`descriptor ${String(key)}`, Reflect.getOwnPropertyDescriptor(value, key));
    },
    get(value, key, receiver) {
      const suffix = key === 'code' ? ` ${++codeReads}` : key === 'subCode' ? ` ${++subCodeReads}` : '';
      step(`read ${String(key)}${suffix}`);
      return Reflect.get(value, key, receiver);
    },
  });
  const parse = function (value, radix) {
    assert.equal(this, undefined);
    return step('parse', [value, radix]);
  };
  const next = (...args) => step('next', {
    ...(args.length ? {payload: args[0], suffix: args[1]} : {}),
    get another() { return step('next getter', 3); },
  });
  let updated;
  const receiver = {get parse() {
    return step('member', function(value, radix) {
      assert.equal(this, receiver);
      return parse(value, radix);
    });
  }, get expand() {
    return step('member', function(payload, suffix) {
      assert.equal(this, receiver);
      return next(payload, suffix);
    });
  }, fail(error) {
    assert.equal(error, marker);
    return step('catch', null);
  }, get count() {
    assert.equal(this, receiver);
    return step('update getter', {[Symbol.toPrimitive](hint) {
      assert.equal(hint, 'number');
      return step('numeric conversion', subCode);
    }});
  }, set count(value) {
    assert.equal(this, receiver);
    updated = step('update setter', value);
  }, replacement() {
    return step('assignment input', subCode);
  }, trace() {
    step('independent call');
  }, host() {
    assert.equal(this, receiver);
    return step('method host', receiver);
  }, get finish() {
    return step('late lookup', function(payload, copy) {
      assert.equal(this, receiver);
      assert.equal(payload, copy);
      return step('late call', payload);
    });
  }};
  const descriptor = Object.getOwnPropertyDescriptor(globalThis, 'parseInt');
  Object.defineProperty(globalThis, 'parseInt', {configurable: true, get() { return step('lookup parseInt', parse); }});
  try {
    const value = await run.call(receiver, input, parse, next, receiver, flag);
    const properties = value && Reflect.ownKeys(value).map(key => [String(key), Object.getOwnPropertyDescriptor(value, key)]);
    const samePayload = value && Object.hasOwn(value, 'copy') && value.copy === value.payload;
    return {properties, events, samePayload, ordinary: value && Object.getPrototypeOf(value) === Object.prototype, updated};
  } catch (error) {
    assert.equal(error, marker);
    return {threw: true, events};
  } finally {
    Object.defineProperty(globalThis, 'parseInt', descriptor);
  }
}

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export ${name.startsWith('async') ? 'async ' : ''}function run(input, parse, next, receiver, flag) { ${body} }`;
    const original = await load(source);
    if (name === 'global') {
      const {events} = await observe(original, 0, '3', undefined);
      assert.deepEqual(events.slice(-6), ['lookup parseInt', 'read code 2', 'parse', 'lookup parseInt', 'read subCode 2', 'parse']);
    }
    if (name === 'observed') assert.equal((await observe(original, '8', '7', undefined, true)).samePayload, true);
    if (name === 'spreadBeforeLookup') {
      const {events} = await observe(original, false, 4n, undefined, true);
      assert.deepEqual(events.slice(-6), ['update getter', 'numeric conversion', 'update setter', 'method host', 'late lookup', 'late call']);
    }
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const spreadUpdate = name.startsWith('spread') && name !== 'spreadAgain';
    for (const api of spreadUpdate ? [18, 24] : [18]) for (const level of [0, 2]) {
      const output = join(directory, `${name}-${api}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--record-name=${name}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source?.endsWith(`/${name}.mjs`));
      if (name === 'spreadInterveningEffect' && !row?.source_complete) {
        assert.equal(row?.source_failure?.evaluation?.input_check, literalStagedStorageCheck, `${name}/API${api}/O${level}`);
        continue;
      }
      assert.ok(row?.source_complete, `${name}/O${level}: ${JSON.stringify(row?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, row.source), 'utf8'));
      const subCodes = spreadUpdate ? [0, NaN, '07', null, 4n] : [0, NaN, '07', null];
      const faults = spreadUpdate ? [undefined, 'ownKeys', 'descriptor code', 'getter', 'update getter', 'numeric conversion',
        'update setter', 'assignment input', 'independent call', 'method host', 'late lookup', 'late call'] :
        [undefined, 'ownKeys', 'descriptor code', 'getter', 'lookup parseInt', 'read code 2',
          'read subCode 2', 'parse', 'next', 'next getter', 'member'];
      const branches = name === 'conditional' || name === 'observed' || name === 'spreadConditionalUpdate' || name.startsWith('nested');
      for (const code of [false, true, '8', null, undefined]) for (const subCode of subCodes) {
        for (const fault of faults) {
          for (const flag of branches ? [false, true] : [true]) {
            assert.deepEqual(await observe(recovered, code, subCode, fault, flag), await observe(original, code, subCode, fault, flag),
              `${name}/O${level} ${code} ${subCode} ${fault} ${flag}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} object spread and selected field comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
