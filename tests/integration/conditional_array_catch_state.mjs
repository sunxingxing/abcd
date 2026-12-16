// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-conditional-array-catch-'));
const array = '[...(api.group(key) ?? []), tail]';
const variants = {
  result: `return ${array};`,
  buffered: 'return [7, tail.last, ...(api.group(key) ?? [])];',
  bufferedArgument: 'return api.consume(key, [7, ...(api.group(key) ?? []), tail.last]);',
  argument: `return api.consume(key, ${array});`,
  getter: `return api.consume(key, ${array.replace(', tail', ', tail.last')});`,
  spreadOnly: `return api.consume(key, ${array.replace(', tail', '')});`,
  separate: `const result = ${array}; phase = 3; return api.consume(key, result);`,
};

async function observe(run, absent, failure, replace, isAsync) {
  const mark = {};
  const events = [];
  const note = name => {
    events.push(name);
    if (failure === name) throw mark;
  };
  const items = {[Symbol.iterator]() {
    note('iterator');
    let read = false;
    return {next() {
      note('next');
      if (read) return {done: true};
      read = true;
      return {get done() { note('done'); return false; }, get value() { note('value'); return 7; }};
    }};
  }};
  const api = {
    start() {
      if (isAsync && failure === 'reject') return Promise.reject(mark);
      note('start');
    },
    log() { note('log'); },
    get group() {
      note('lookup group');
      return function(key) {
        assert.equal(this, api);
        assert.equal(key, 4);
        note('group');
        if (replace) Object.defineProperty(api, 'consume', {value: () => ['wrong function']});
        return absent ? null : items;
      };
    },
    get consume() {
      note('lookup consume');
      return function(key, result) {
        assert.equal(this, api);
        note('consume');
        return [key, ...result];
      };
    },
    fail(error, state) { assert.equal(error, mark); return ['caught', state]; },
  };
  const tail = {get last() { note('tail'); return 8; }};
  const result = await run(api, 4, tail);
  return {events, result: result.map(value => value === tail ? 'same tail' : value)};
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(variants)) {
    for (const isAsync of [false, true]) {
      const form = isAsync ? 'async' : 'sync';
      const code = `export ${isAsync ? 'async ' : ''}function run(api, key, tail) {
        let phase = 0;
        try {
          ${isAsync ? 'await ' : ''}api.start();
          phase = 1;
          api.log(key);
          phase = 2;
          ${body}
        } catch (error) {
          return api.fail(error, phase);
        }
      }`;
      const source = join(directory, `${name}-${form}.js`);
      writeFileSync(source, code);
      const original = (await import(`data:text/javascript,${encodeURIComponent(code)}`)).run;
      for (const level of [0, 1, 2]) {
        const label = `${name}-${form}-O${level}`;
        const abc = join(directory, `${label}.abc`);
        const output = join(directory, label);
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
          `--opt-level=${level}`, `--output=${abc}`, source]);
        execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = records.find(entry => entry.source_status !== 2);
        assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
        const emitted = (await import(pathToFileURL(join(output, record.source)))).run;
        for (const absent of [false, true]) for (const replace of [false, true]) {
          for (const failure of [null, 'start', 'reject', 'log', 'lookup consume', 'lookup group', 'group',
            'iterator', 'next', 'done', 'value', 'tail', 'consume']) {
            assert.deepEqual(await observe(emitted, absent, failure, replace, isAsync),
              await observe(original, absent, failure, replace, isAsync), `${label}/${absent}/${replace}/${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} protected array and catch-state comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
