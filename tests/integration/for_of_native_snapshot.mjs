// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-native-snapshot-'));
const cases = [
  {name: 'empty', body: 'for (const item of iterable) {}'},
  {name: 'continue', body: 'for (const item of iterable) { if (item === 1) continue; }'},
  {name: 'conditional', body: 'if (visit(null)) { for (const item of iterable) {} }'},
  {name: 'two-loops', body: 'for (const item of iterable) {} result = finish(); for (const item of iterable) {}'},
  {name: 'nested-catch', body: 'for (const item of iterable) { try { visit(item); } catch (error) { last = error; } }'},
  {name: 'selected-snapshot', initialize: 'let result = enterLoop ? finish() : visit(0);',
    body: 'visit(null); for (const item of iterable) {}', tail: 'return visit(3);'},
  {name: 'split-snapshot', initialize: 'let result; if (enterLoop) result = finish(); else result = visit(0);',
    body: 'visit(null); for (const item of iterable) {} result = visit(1); for (const item of iterable) {}',
    tail: 'return visit(3);'},
  {name: 'changed-backedge', body: 'for (const item of iterable) { result = item; visit(item); }'},
  {name: 'changed-constant', body: 'for (const item of iterable) { result = false; visit(item); }'},
  {name: 'changed-after-call', body: 'for (const item of iterable) { visit(item); result = finish(); }'},
  // A coalesced header phi still needs the step snapshot on the
  // directly taken repeat edge when the other arm owns a statement.
  {name: 'conditional-step', body: 'for (const item of iterable) { result = item; if (enterLoop) visit(item); }'},
  {name: 'copied-step', body: 'for (const item of iterable) { const next = item; result = next; if (!enterLoop) visit(next); }'},
  {name: 'changed-on-continue',
    body: 'for (const item of iterable) { if (visit(item)) { result = finish(); continue; } }'},
  {name: 'changed-on-separate-continues',
    body: `for (const item of iterable) {
      if (item === 1) { result = finish(); continue; }
      if (enterLoop) { result = item; continue; }
      visit(item);
    }`},
  {name: 'changed-two-values', observation: '[result, last]',
    body: 'for (const item of iterable) { result = item; visit(item); last = finish(); }'},
  {name: 'async-step', asyncIteration: true, levels: [0, 1],
    body: 'for await (const item of iterable) {}'},
  {name: 'async-changed-backedge', asyncIteration: true,
    body: 'for await (const item of iterable) { result = item; visit(item); }'},
  {name: 'await-save', asyncIteration: true,
    body: 'try { result = await finish(); } catch (error) { visit(0); }', tail: 'visit(1);'},
  {name: 'await-save-copy', asyncIteration: true,
    body: 'try { const saved = await finish(); result = saved; } catch (error) { visit(0); }',
    tail: 'if (enterLoop) visit(1);'},
  {name: 'async-body-await', asyncIteration: true,
    body: 'for await (const item of iterable) { visit(await finish(item)); }'},
];

async function trace(run, failure, enterLoop, length, asyncIteration) {
  const events = [];
  const error = {};
  const event = name => {
    events.push(name);
    if (failure === name) throw error;
  };
  let acquisition = 0;
  const iteratorKey = asyncIteration ? Symbol.asyncIterator : Symbol.iterator;
  const iterable = {[iteratorKey]() {
    const loop = ++acquisition;
    event(`acquire:${loop}`);
    let index = 0;
    const iterator = {
      get next() {
        event(`next-get:${loop}`);
        return function () {
          assert.equal(this, iterator);
          const at = index++;
          event(`next:${loop}:${at}`);
          const result = {get done() { event(`done:${loop}:${at}`); return at >= length; },
            get value() { event(`value:${loop}:${at}`); return at + 1; }};
          if (!asyncIteration) return result;
          return {get then() {
            event(`then-get:${loop}:${at}`);
            return resolve => { event(`then:${loop}:${at}`); resolve(result); };
          }};
        };
      },
      return() { event(`close:${loop}`); return {}; },
    };
    return iterator;
  }};
  let finishes = 0;
  try {
    const result = await run(iterable,
      value => { event(`visit:${value}`); return enterLoop; },
      () => { event(`finish:${++finishes}`); return `saved:${finishes}`; }, enterLoop);
    return {events, result: result === error ? 'caught value' : result};
  } catch (thrown) {
    if (thrown !== error) throw thrown;
    return {events, threw: true};
  }
}

let comparisons = 0;
try {
  for (const {name, body, initialize = 'let result = null;', tail = 'result = finish(); visit(result);',
    observation = 'result', asyncIteration = false, levels = [0, 1, 2]} of cases) {
    const code = `export ${asyncIteration ? 'async ' : ''}function run(iterable, visit, finish, enterLoop) {
      ${initialize}
      let last = null;
      try { ${body} ${tail} }
      catch (error) { return ${observation}; }
      return last;
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const src = join(root, name + '.js');
    writeFileSync(src, code);
    for (const level of levels) {
      const label = `${name}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, src]);
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record.source_complete, `${label} ${JSON.stringify(record.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const length of [0, 2])
        for (const enterLoop of [false, true])
          for (const failure of [undefined, 'acquire:1', 'next-get:1', 'next:1:0', 'next:1:1',
            'next:1:2', 'done:1:0', 'done:1:1', 'value:1:1', 'next-get:2', 'next:2:1', 'done:2:0', 'visit:0', 'visit:1', 'visit:3', 'finish:1',
            'finish:2', 'visit:saved:1', 'visit:saved:2',
            ...(asyncIteration ? ['then-get:1:0', 'then:1:0', 'then:1:1'] : [])]) {
            assert.deepEqual(await trace(run, failure, enterLoop, length, asyncIteration),
              await trace(expected, failure, enterLoop, length, asyncIteration), label);
            ++comparisons;
          }
    }
  }
  console.log(`${comparisons} O0/O2 native iterator snapshot comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
