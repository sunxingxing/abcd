// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import vm from 'node:vm';

const [engine, compiler, scratch = tmpdir()] = process.argv.slice(2);
const root = mkdtempSync(join(scratch, 'abcd-phased-argument-dispatch-'));
const variants = [
  { name: 'local', receiver: 'hooks', access: 'data?.row' },
  { name: 'eager', imports: 'import', receiver: 'Sink', access: 'data?.row' },
  { name: 'lazy-retained', imports: 'import lazy', receiver: 'Sink', access: '(saved = data?.row)' },
  { name: 'lazy-nested', imports: 'import lazy', receiver: 'Sink', access: '(saved = data?.head?.row)' },
  { name: 'nested-catch', imports: 'import lazy', receiver: 'Sink', access: '(saved = data?.row)', nestedCatch: true },
];

function fixture(variant, awaited, reorder = false) {
  const { imports, receiver, access, nestedCatch } = variant;
  const expected = imports ? 'tokens.expected' : 'hooks.expected';
  const compare = `match = ${receiver}.save(${access} ?? []) === ${reorder ? 'early' : expected};`;
  return `${imports ? `${imports} { Sink, tokens } from './dep.mjs';` : ''}
export ${awaited ? 'async ' : ''}function run(input, hooks) {
  try {
    let saved, match = false;
    if (!hooks.ready()) {
      const data = ${awaited ? 'await ' : ''}hooks.load(input);
      ${reorder ? `const early = ${expected};` : ''}
      ${nestedCatch ? `try { ${compare} } catch (error) { return hooks.caught('inner', error); }` : compare}
      hooks.after(saved);
    }
    hooks.more();
    return match ? hooks.hit() : hooks.miss();
  } catch (error) { return hooks.caught('outer', error); }
}
`;
}

async function observe(source, variant) {
  const context = vm.createContext({});
  const dependency = new vm.SourceTextModule(`
    export let Sink, tokens;
    export function configure(sink, expected) { Sink = sink; tokens = expected; }
  `, { context });
  // Node supplies the live bindings for the order check. The SDK input and
  // decompiled artifact still use the Ark lazy import syntax.
  const entry = new vm.SourceTextModule(source.replace(/^import lazy /gm, 'import '), { context });
  await entry.link(specifier => {
    assert.equal(specifier, './dep.mjs');
    return dependency;
  });
  await entry.evaluate();

  const rows = [];
  for (const value of [null, undefined, 0, ['row']]) {
    for (const present of [false, true]) {
      for (const fail of ['', 'load', 'lookup', 'head', 'row', 'call', 'expected', 'after', 'more']) {
        const events = [];
        const note = (event, result) => {
          events.push(event);
          if (fail === event) throw event;
          return result;
        };
        let changed = false;
        const row = {
          get row() {
            changed = true;
            return note('row', value);
          },
        };
        const data = present ? {
          get row() { return row.row; },
          get head() { return note('head', row); },
        } : null;
        const hooks = {
          ready: () => false,
          load: input => note('load', input),
          get save() {
            note('lookup');
            const stale = changed;
            return function(argument) {
              assert.equal(this, hooks);
              events.push(['argument', argument]);
              return note('call', stale ? 'replacement' : 'same');
            };
          },
          get expected() { return note('expected', 'same'); },
          after: saved => { events.push(['saved', saved]); note('after'); },
          more: () => note('more'),
          hit: () => 'hit',
          miss: () => 'miss',
          caught: (handler, error) => [handler, error],
        };
        if (variant.imports) dependency.namespace.configure(hooks, hooks);
        const result = await entry.namespace.run(data, hooks);
        rows.push({ result, events });
      }
    }
  }
  return structuredClone(rows);
}

try {
  let cases = 0;
  for (const variant of variants) {
    for (const awaited of [false, true]) {
      const source = fixture(variant, awaited);
      const expected = await observe(source, variant);
      assert.notDeepEqual(await observe(fixture(variant, awaited, true), variant), expected);
      if (variant.nestedCatch) {
        assert(expected.some(row => row.result[0] === 'inner' && row.result[1] === 'call'));
        assert(expected.some(row => row.result[0] === 'outer' && row.result[1] === 'more'));
      }
      for (const opt of [0, 1, 2]) {
        const name = `${variant.name}-${Number(awaited)}-O${opt}`;
        const directory = join(root, name);
        mkdirSync(directory);
        const input = join(directory, 'main.mjs');
        writeFileSync(input, source);
        const abc = join(directory, 'main.abc');
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
          `--opt-level=${opt}`, `--output=${abc}`, input]);
        const out = join(directory, 'export');
        execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
        const { records } = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
        const record = records.find(row => row.source_status !== 2);
        assert.equal(record.source_complete, true, `${name}: ${JSON.stringify(record)}`);
        const recovered = readFileSync(join(out, record.source), 'utf8');
        assert.equal(/^import lazy /m.test(recovered), variant.imports === 'import lazy', name);
        const actual = await observe(recovered, variant);
        for (const [index, row] of actual.entries())
          assert.deepEqual(row, expected[index], `${name} scenario ${index}`);
        cases += expected.length;
      }
    }
  }
  console.log(`${cases} behavior comparisons`);
} finally {
  rmSync(root, { recursive: true, force: true });
}
