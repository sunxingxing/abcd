// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'shared-argument-immediates-'));
const variants = [
  ['siblings', 'function', 'const code = getCode();',
    'target.send(id, code === 0, code === 0 ? undefined : code)'],
  ['earlier-effect', 'function', 'const code = getCode();',
    'target.send(first(id), code === 0, code === 0 ? undefined : code)'],
  ['suspension', 'async function', 'const code = await getCode();',
    'target.send(id, code === 0, code === 0 ? undefined : code)'],
  ['coercion', 'function', 'const code = getCode();',
    'target.send(id, code == 0, code == 0 ? undefined : code)'],
  ['different-constants', 'function', 'const code = getCode();',
    'target.send(id, code === 0, code === 1 ? undefined : code)'],
  ['observable-value', 'function', 'const code = getCode(), threshold = target.threshold;',
    'target.send(id, code == threshold, code == threshold ? undefined : code)'],
];
const sourceFor = (prefix, before, call) =>
  `export ${prefix} run(target, id, getCode, observe, first) { try { ${before} return ${call}; } catch (e) { return observe(e); } }`;
const load = async text =>
  (await import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`)).run;

async function observe(run, codeShape, fail, replace) {
  const events = [], marker = {};
  const signal = name => {
    events.push(name);
    if (name === fail) throw marker;
  };
  let coercions = 0;
  const code = Array.isArray(codeShape) ? {
    valueOf() {
      signal(`coerce ${++coercions}`);
      return codeShape[coercions - 1];
    },
  } : codeShape;
  const target = {
    get send() {
      signal('callee');
      return function (id, boolean, result) {
        assert.equal(this, target);
        signal('invoke');
        return [id, boolean, result === code && Array.isArray(codeShape) ? 'original object' : result];
      };
    },
    get threshold() {
      signal('threshold');
      return 0;
    },
  };
  const result = await run(target, 'identifier',
    () => { signal('code'); return code; },
    error => {
      assert.equal(error, marker);
      signal('catch');
      return fail;
    },
    id => {
      signal('first argument');
      if (replace) Object.defineProperty(target, 'send', {
        configurable: true,
        value() { assert.fail('member read repeated after the first argument'); },
      });
      return id;
    });
  return {events, result};
}

function observeLaterUse(run, hasValue, scale, failAt) {
  const events = [], marker = {};
  const visit = (name, value) => {
    events.push(name);
    if (events.length === failAt) throw marker;
    return value;
  };
  const outer = {
    get note() {
      return visit('get note', function (...args) {
        assert.equal(this, outer);
        return visit('note', args);
      });
    },
    get read() {
      return visit('get read', function (value) {
        assert.equal(this, outer);
        return visit('read', value);
      });
    },
  };
  const target = {get send() {
    return visit('get send', function (first, second) {
      assert.equal(this, target);
      return visit('send', [first, second]);
    });
  }};
  const value = hasValue ? {get key() { return visit('key', 'key'); }} : null;
  const flags = {
    get 3() { return visit('three', scale); },
    get 4() { return visit('four', hasValue); },
    get scale() {
      Object.defineProperty(target, 'send', {
        value() { assert.fail('the member was read again after evaluating an argument'); },
      });
      return visit('scale', scale);
    },
    get fallback() { return visit('fallback', 1); },
  };
  const result = run(outer, target, value, flags, error => {
    assert.equal(error, marker);
    events.push('catch');
    return 'caught';
  });
  return {events, result};
}

async function checkLaterUses() {
  const nested = (immediate, operator, later) =>
    `return outer.note(target.send(value?.key, (fallback = ${immediate}, flags.scale ${operator} fallback)), ${later});`;
  const cases = [
    ['independent', `target.send(outer.read(3), flags[outer.read(3)] || "first");
      return target.send(outer.read(4), flags[outer.read(4)] || "last");`],
    ['distinct', `target.send(outer.read(3), flags[outer.read(3)] || "first");
      return target.send(outer.read(5), flags[outer.read(4)] || "last");`],
    ['later-call', nested('1', '||', 'outer.read(fallback)')],
    ['later-value', nested('1', '||', 'fallback')],
    ['later-nullish', nested('1', '??', 'outer.read(fallback)')],
    ['effectful-fallback', nested('flags.fallback', '||', 'outer.read(fallback)'), false],
  ];
  let comparisons = 0;
  for (const [name, body, required = true] of cases) {
    const source = `export function run(outer, target, value, flags, failure) {
      let fallback;
      try {
        ${body}
      } catch (error) { return failure(error); }
    }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--record-name=${name}`, `--source-file=${name}.js`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      const savedCall = !required;
      assert.equal(record.source_status, savedCall ? 5 : 0, label);
      const path = join(output, record.source ?? record.approximate_source);
      if (savedCall) assert.match(readFileSync(path, 'utf8'), /APPROXIMATE.*Reflect\.apply/);
      const recovered = await load(readFileSync(path, 'utf8'));
      for (const hasValue of [false, true]) for (const scale of [null, 0, 2]) {
        const expected = observeLaterUse(original, hasValue, scale, 0);
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(observeLaterUse(recovered, hasValue, scale, fault),
            observeLaterUse(original, hasValue, scale, fault), `${label}/${hasValue}/${scale}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Shared immediates across later operands: ${comparisons} behavior comparisons passed`);
}

try {
  for (const [name, prefix, before, call] of variants) {
    const source = sourceFor(prefix, before, call);
    const sourcePath = join(directory, `${name}.js`);
    writeFileSync(sourcePath, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const abc = join(directory, `${name}-O${opt}.abc`);
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--record-name=${name}`, `--source-file=${name}.js`, `--opt-level=${opt}`, `--output=${abc}`, sourcePath]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, `${name} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const shape of [0, 1, null, '0', [0, 1], [1, 0]])
        for (const fail of ['', 'code', 'threshold', 'callee', 'first argument', 'coerce 1', 'coerce 2', 'invoke'])
          for (const replace of [false, true])
            assert.deepEqual(await observe(recovered, shape, fail, replace),
              await observe(original, shape, fail, replace),
              `${name} O${opt} ${JSON.stringify([shape, fail, replace])}`);
    }
  }
  await checkLaterUses();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
