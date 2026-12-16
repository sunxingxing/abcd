// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const dispatch = `switch (mode) {
  case 1: hooks.first();
  case 2: hooks.second();
  case 3: hooks.third(); break;
}`;
const optional = '"prefix " + input.key?.name + "!"';
const nestedOptional = '"prefix " + input.key?.name?.detail + "!"';
const withFallthrough = arm => `switch (mode) {
  case 0: hooks.first(); break;
  case 1: ${arm}
  case 2: hooks.third(); break;
  default: hooks.second();
}
return hooks.finish(input.tag);`;
const cases = {
  optionalTailFallthrough: `${dispatch} hooks.notify?.(input.tag);`,
  optionalSelectedFallthrough: `${dispatch}
    const receiver = hooks;
    receiver.notify?.(input.key?.name !== undefined ? input.tag : input.fallback);`,
  independentDispatch: `${dispatch}
    switch (input.tag) {
      case null: hooks.first(); break;
      case undefined: hooks.second(); break;
      default: hooks.third();
    }`,
  optionalWithinFallthrough: withFallthrough('hooks.notify?.();'),
  optionalConditionalFallthrough: withFallthrough('if (input.pick) hooks.notify?.(input.tag);'),
  optionalExitFromCase: withFallthrough('hooks.notify?.(); if (input.pick) break;'),
  conditionalFallthrough: withFallthrough('if (input.pick) hooks.first();'),
  nullish: `${dispatch} return hooks.finish(input.key ?? input.fallback);`,
  separateSwitch: `${dispatch}
    switch (input.tag) {
      case 1: hooks.first();
      case 2: hooks.third(); break;
    }
    return hooks.finish(input.key ?? input.fallback);`,
  nestedArgument: `${dispatch} return hooks.finish(Number(input.key ?? input.fallback));`,
  conditional: `${dispatch} return hooks.finish(input.pick ? input.key : input.fallback);`,
  optionalAfterSwitch: `${dispatch} return hooks.finish(${optional});`,
  optionalBeforeSwitch: `const value = hooks.finish(${optional}); ${dispatch} return value;`,
  optionalAfterEarlierArgument: `${dispatch} return hooks.finish(input.tag, ${optional});`,
  optionalNestedAfterSwitch: `${dispatch} return hooks.finish(input.tag, ${nestedOptional});`,
  optionalNestedBeforeSwitch: `const value = hooks.finish(input.tag, ${nestedOptional}); ${dispatch} return value;`,
  optionalPredicateFields: `${dispatch}
    const retained = {tag: input.tag};
    return hooks.finish({meta: {
      pick: input.key?.name ? retained : input.fallback,
      detail: input.key?.name ? "present" : input.fallback,
    }});`,
  distinctValues: `${dispatch} return hooks.finish(input.key === null ? input.onNull :
    input.key === undefined ? input.fallback : input.key.name);`,
};

function observe(module, mode, tag, value, fail) {
  const trace = [];
  const failure = new Error('observable failure');
  const tick = (step, value) => {
    trace.push(step);
    if (step === fail) throw failure;
    return value;
  };
  const hooks = {};
  for (const name of ['first', 'second', 'third'])
    hooks[name] = function() {
      assert.equal(this, hooks);
      tick(name);
    };
  Object.defineProperty(hooks, 'notify', {get() {
    tick('lookup notify');
    if (value === null || value === undefined) return value;
    return function (...args) {
      assert.equal(this, hooks);
      tick('notify', args);
    };
  }});
  Object.defineProperty(hooks, 'finish', {
    configurable: true,
    get() {
      tick('lookup finish');
      return function(...args) {
        assert.equal(this, hooks);
        return tick('call original finish', args.length === 1 ? args[0] : args);
      };
    },
  });
  const input = {
    get tag() { return tick('tag', tag); },
    get pick() { return tick('pick', tag === 1); },
    get key() {
      Object.defineProperty(hooks, 'finish', {value() { return tick('call replacement', 99); }});
      return tick('key', ['present', 'innerMissing', 'innerNull'].includes(value) ? {
        get name() {
          if (value === 'innerMissing') return tick('name', undefined);
          if (value === 'innerNull') return tick('name', null);
          return tick('name', {
            get detail() { return tick('detail', 'nested'); },
            [Symbol.toPrimitive]() { return tick('convert', 'named'); },
          });
        },
      } : value);
    },
    get onNull() { return tick('null value', 'null'); },
    get fallback() { return tick('fallback', 'missing'); },
  };
  try {
    return {result: module.take(mode, input, hooks), trace};
  } catch (error) {
    assert.equal(error, failure);
    return {threw: true, trace};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-switch-suffix-reference-'));
try {
  let scenarios = 0;
  let optionalScenarios = 0;
  for (const [name, body] of Object.entries(cases)) {
    const optionalCase = name.startsWith('optional');
    const nested = name.startsWith('optionalNested');
    const source = `export function take(mode, input, hooks) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const destination = join(scratch, name + '-O' + level);
      const abc = destination + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, destination, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const path = join(destination, record.source);
      const recovered = readFileSync(path, 'utf8');
      if (nested) {
        assert.match(recovered, /\?\.name/);
        assert.match(recovered, /\?\.detail/);
      } else {
        assert.match(recovered, /switch\s*\(/);
        if (name === 'independentDispatch') assert.equal([...recovered.matchAll(/\bswitch\s*\(/g)].length, 2);
        if (optionalCase) assert.equal([...recovered.matchAll(/\bswitch\s*\(/g)].length, 1, name);
      }
      const actual = await import(pathToFileURL(path));
      for (const mode of [0, 1, 2, 3]) for (const tag of (name === 'independentDispatch' ? [null, undefined, 1] : [0, 1, 2]))
        for (const value of [undefined, null, 0, false, '', ...(optionalCase ? ['present'] : []),
          ...(nested ? ['innerMissing', 'innerNull'] : [])]) for (const fail of
          ['', 'first', 'second', 'third', 'lookup finish', 'key', 'fallback', 'call original finish',
            'tag', ...(optionalCase ? ['name', 'convert'] : []), ...(nested ? ['detail'] : []),
            ...(name === 'distinctValues' ? ['null value'] : []),
            ...(name.endsWith('Fallthrough') || name === 'optionalExitFromCase' ? ['pick', 'lookup notify', 'notify'] : [])]) {
          assert.deepEqual(observe(actual, mode, tag, value, fail), observe(original, mode, tag, value, fail),
            `${name}/O${level}/${mode}/${tag}/${value}/${fail}`);
          ++scenarios;
          if (optionalCase) ++optionalScenarios;
        }
    }
  }
  console.log(`${scenarios} switch/argument differential scenarios`);
  console.log(`${optionalScenarios} private optional arm scenarios`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
