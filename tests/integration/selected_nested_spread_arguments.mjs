// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler, scratch] = process.argv.slice(2);
const directory = mkdtempSync(join(scratch, 'abcd-selected-nested-spread-'));
const variants = [
  { name: 'member', left: 'hooks.first(model.base, model.tail?.tag)', right: 'model.head?.tag, hooks.second(5)' },
  { name: 'imported', left: 'List.first(model.base, model.tail?.tag)', right: 'model.head?.tag, Sink.second(5)', imported: true },
  { name: 'conditional', left: 'model.tail ? hooks.first() : hooks.second(0)', right: 'model.head ? hooks.first() : hooks.second(1)' },
  { name: 'depth', left: 'model.tail?.tag', right: 'model.head?.tag, ...[model.end?.tag]' },
  { name: 'retained', left: 'model.tail?.tag', right: 'model.head?.tag, hooks.second(5)', retained: true },
];

function fixture(variant, move = false) {
  const receiver = variant.imported ? 'Sink' : 'receiver';
  const outer = `${receiver}.save`;
  const inner = `[${variant.right}]`;
  const body = variant.retained
    ? `const spread = ${inner}; hooks.observe(spread); return ${outer}(${variant.left}, ...spread);`
    : move
      ? `const spread = ${inner}; return ${outer}(${variant.left}, ...spread);`
      : `return ${outer}(${variant.left}, ...${inner});`;
  return `${variant.imported ? "import { List, Sink } from './deps.mjs';\n" : ''}` +
    `export function run(receiver, model, hooks) { ${body} }\n`;
}

const load = file => import(pathToFileURL(file));
const iteratorProperty = Object.getOwnPropertyDescriptor(Array.prototype, Symbol.iterator);

async function observe(file, dependency, imported) {
  const { run } = await load(file);
  const rows = [];
  const sites = ['', 'save-get', 'base', 'tail-get', 'tail-value', 'first-call', 'head-value',
    'end-value', 'second-call', 'iterator-get', 'iterator-call', 'iterator-next', 'save-call'];
  for (let state = 0; state < 8; ++state) for (const fault of sites) {
    const trace = [];
    const error = { fault };
    const note = (event, result) => {
      trace.push(event);
      if (event === fault) throw error;
      return result;
    };
    let retained;
    let version = 0;
    const receiver = {
      get save() {
        note('save-get');
        const lookup = version;
        return function(...args) {
          assert.equal(this, receiver);
          return note('save-call', [lookup, args, retained?.length]);
        };
      },
      second(value) {
        assert.equal(this, receiver);
        return note('second-call', value);
      },
    };
    const hooks = {
      first(base, tag) {
        assert.equal(this, hooks);
        return note('first-call', [base, tag]);
      },
      second(value) {
        assert.equal(this, hooks);
        return note('second-call', value);
      },
      observe(array) { retained = array; note('observe'); },
    };
    const value = (name, data) => ({ get tag() { return note(`${name}-value`, data); } });
    const model = {
      get base() { return note('base', 13); },
      get tail() { ++version; return note('tail-get', state & 1 ? value('tail', null) : null); },
      get head() { return state & 2 ? value('head', 0) : undefined; },
      get end() { return state & 4 ? value('end', 'end') : undefined; },
    };
    if (imported) dependency.configure(hooks, receiver);
    let result;
    Object.defineProperty(Array.prototype, Symbol.iterator, { configurable: true, get() {
      note('iterator-get');
      return function () {
        note('iterator-call');
        const iterator = iteratorProperty.value.call(this);
        return { next() { return note('iterator-next', iterator.next()); } };
      };
    } });
    try { result = { value: run(receiver, model, hooks) }; }
    catch (failure) {
      if (failure !== error) throw failure;
      result = { fault };
    } finally { Object.defineProperty(Array.prototype, Symbol.iterator, iteratorProperty); }
    rows.push({ result, trace });
  }
  return rows;
}

try {
  let cases = 0;
  for (const variant of variants) {
    for (const opt of [0, 2]) {
      const name = `${variant.name}-O${opt}`;
      const work = join(directory, name);
      mkdirSync(work);
      const dependency = join(work, 'deps.mjs');
      writeFileSync(dependency, 'export let List, Sink;\n' +
        'export function configure(list, sink) { List = list; Sink = sink; }\n');
      const imports = await load(dependency);
      const input = join(work, 'main.mjs');
      writeFileSync(input, fixture(variant));
      const abc = join(work, 'input.abc');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      const output = join(work, 'export');
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}: ${JSON.stringify(record)}`);
      const recovered = join(work, 'recovered.mjs');
      writeFileSync(recovered, readFileSync(join(output, record.source)));
      const expected = await observe(input, imports, variant.imported);
      const actual = await observe(recovered, imports, variant.imported);
      for (const [index, row] of actual.entries()) assert.deepEqual(row, expected[index], `${name} scenario ${index}`);
      if (!variant.retained) {
        const mutant = join(work, 'moved.mjs');
        writeFileSync(mutant, fixture(variant, true));
        assert.notDeepEqual(await observe(mutant, imports, variant.imported), expected);
      }
      cases += expected.length;
    }
  }
  console.log(`${cases} behavior comparisons`);
} finally {
  rmSync(directory, { recursive: true, force: true });
}
