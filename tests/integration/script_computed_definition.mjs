// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler] = process.argv.slice(2);
const ordinary = '{ first: provider.first, [provider.key]: provider.value, last: provider.last }';
const sources = {
  plain: `const result = ${ordinary};`,
  nested: 'const result = { first: provider.first, [provider.key]: { [provider.inner]: provider.value }, last: provider.last };',
  function: `function build() { return ${ordinary}; } const result = build();`,
  caught: `function build() { try { return ${ordinary}; } catch (error) { return failed(error); } } const result = build();`,
  primitive: 'const result = { first: provider.first, ["field"]: provider.value, last: provider.last };',
  accessor: 'const result = { first: provider.first, get [provider.key]() { return provider.value; }, last: provider.last };',
};
const prefix = '"use strict";\n';

function describe(result) {
  if (!result || typeof result !== 'object') return result;
  return Reflect.ownKeys(result).map(key => {
    const {value, writable, enumerable, configurable} = Object.getOwnPropertyDescriptor(result, key);
    return [typeof key, String(key), typeof value === 'function' ? value.name : describe(value),
      writable, enumerable, configurable];
  });
}

function observe(text, name, key, fault) {
  const trace = [];
  const exception = new Error('original exception');
  const originalValue = (0, function () {});
  const event = (point, value) => {
    trace.push(point);
    if (fault === point) throw exception;
    return value;
  };
  const coercible = (point, value) => ({[Symbol.toPrimitive](hint) {
    assert.equal(hint, 'string');
    return event(point, value);
  }});
  const provider = {
    get first() { return event('first', 1); },
    get key() { return event('key', coercible('convert key', key)); },
    get inner() { return event('inner', coercible('convert inner', 'inside')); },
    get value() { return event('value', originalValue); },
    get last() { return event('last', 2); },
  };
  const failed = error => event(error === exception ? 'catch' : 'unexpected exception', 'caught');
  const before = () => event('inherited setter');
  try {
    let result;
    if (text) {
      const context = vm.createContext({provider, failed, before});
      vm.runInContext('Object.defineProperty(Object.prototype, "field", {set: before});', context);
      new vm.Script(text).runInContext(context);
      result = vm.runInContext('result', context);
    } else {
      const data = (object, property, value) => Object.defineProperty(object, property,
        {value, writable: true, enumerable: true, configurable: true});
      const literal = () => {
        const result = {};
        data(result, 'first', provider.first);
        const property = name === 'primitive' ? 'field' : provider.key;
        if (name === 'nested') data(result, property, data({}, provider.inner, provider.value));
        else data(result, property, provider.value);
        data(result, 'last', provider.last);
        return result;
      };
      if (name === 'caught') {
        try { result = literal(); } catch (error) { result = failed(error); }
      } else result = literal();
    }
    return {trace, result: describe(result)};
  } catch (error) {
    assert.equal(error, exception);
    return {trace, thrown: true};
  }
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-script-computed-definition-'));
let comparisons = 0;
try {
  for (const [name, source] of Object.entries(sources)) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, prefix + source);
    for (const api of [12, 18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${name}-api${api}-O${opt}`;
      const output = join(scratch, label);
      execFileSync(compiler, ['--extension=js', `--target-api-version=${api}`, `--opt-level=${opt}`,
        `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '1']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = records.filter(row => row.source_status !== 2);
      assert.equal(record.source_language, 'javascript-script', label);
      if (name === 'accessor') {
        assert.equal(record.source_status, 3, label);
        assert.deepEqual(record.source_failure.causes.at(-1),
          {domain: 'abcd::source::CreationContextError', value: 3}, label);
        continue;
      }
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const key of ['field', '__proto__', 'first', 'last', 3, Symbol('field')])
        for (const fault of [undefined, 'first', 'key', 'inner', 'value', 'convert key', 'convert inner', 'last']) {
          assert.deepEqual(observe(recovered, name, key, fault), observe(undefined, name, key, fault),
            `${label} ${String(key)} ${fault}`);
          ++comparisons;
        }
    }
  }
  assert.notDeepEqual(observe(prefix + sources.plain, 'plain', 'field', 'value'),
    observe(undefined, 'plain', 'field', 'value'));
  for (const optimization of [1, 2]) for (const count of [200, 201, 400, 800]) {
    const input = join(scratch, `scale-${count}.js`);
    const output = join(scratch, `scale-${count}-O${optimization}`);
    writeFileSync(input, prefix + 'const result = {\n' + '[provider.key]: provider.value,\n'.repeat(count) + '};');
    execFileSync(compiler, ['--extension=js', '--target-api-version=24', `--opt-level=${optimization}`,
      `--output=${output}.abc`, input]);
    execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '1']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_complete);
    assert.ok(record, `scale-${count}`);
    let property = 0;
    let phase = 'key';
    const provider = {
      get key() {
        assert.equal(phase, 'key');
        phase = 'value';
        return {[Symbol.toPrimitive]() {
          assert.equal(phase, 'convert');
          phase = 'key';
          return `field${++property}`;
        }};
      },
      get value() {
        assert.equal(phase, 'value');
        phase = 'convert';
        return property + 1;
      },
    };
    const context = vm.createContext({provider});
    vm.runInContext(readFileSync(join(output, record.source), 'utf8'), context);
    const result = vm.runInContext('result', context);
    assert.equal(property, count);
    assert.equal(phase, 'key');
    assert.equal(Object.keys(result).length, count);
    for (let key = 1; key <= count; ++key) assert.equal(result[`field${key}`], key);
  }
  console.log(`${comparisons} script computed definition comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
