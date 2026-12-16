// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import vm from 'node:vm';

const [engine, compiler, scratch] = process.argv.slice(2);
const temporary = mkdtempSync(join(scratch, 'abcd-phased-imported-comparison-'));
const variants = [
  { name: 'imported-object', imports: 'import' },
  { name: 'imported-scalar', imports: 'import', scalar: true },
  { name: 'lazy-object', imports: 'import lazy' },
  { name: 'lazy-scalar', imports: 'import lazy', scalar: true },
  { name: 'reverse', imports: 'import', reversed: true },
  { name: 'local', local: true },
];

function fixture(variant, reverse = variant.reversed) {
  const left = 'input.left?.tag';
  const right = variant.local ? 'hooks.expected' : 'Expected';
  const test = reverse ? `${right} === ${left}` : `${left} === ${right}`;
  const matched = variant.scalar ? '1' : '{ kind: 1, items: [] }';
  const different = variant.scalar ? '2' : '{ kind: 2, items: [] }';
  return `${variant.local ? '' : `${variant.imports} { Expected, Sink } from './deps.mjs';`}
export function run(input, hooks) {
  try {
    return ${variant.local ? 'hooks' : 'Sink'}.save(${test} ? ${matched} : ${different});
  } catch (error) {
    return hooks.caught(error);
  }
}
`;
}

async function observe(source, variant) {
  const rows = [];
  for (const present of [false, true]) for (const value of [null, 5, 7]) {
    for (const fault of ['', 'callee', 'left', 'tag', 'call']) {
      const trace = [];
      const token = {};
      let version = 0;
      const note = (site, value) => {
        trace.push(site);
        if (site === fault) throw token;
        return value;
      };
      const model = {
        get left() {
          ++version;
          return note('left', present ? { get tag() { return note('tag', value); } } : null);
        },
      };
      const hooks = {
        get save() {
          note('callee');
          const firstVersion = version;
          return function (argument) {
            assert.equal(this, hooks);
            return note('call', [firstVersion, argument]);
          };
        },
        get expected() { return note('expected', 5); },
        caught: error => error === token ? 'fault' : error.name,
      };
      let phaseStart = 0;
      const capture = result => {
        rows.push(structuredClone({ result, events: trace.slice(phaseStart) }));
        phaseStart = trace.length;
      };
      const context = vm.createContext({ model, hooks, capture });
      // Node's module cycle exercises the TDZ at the real binding read. Start
      // with the dependency so `run` and Sink are available during the first
      // call, while Expected is still uninitialized. The second call reads it.
      const entry = new vm.SourceTextModule(source.replace(/^import lazy /gm, 'import '), { context });
      if (variant.local) {
        await entry.link(() => assert.fail('unexpected dependency'));
        await entry.evaluate();
        capture(entry.namespace.run(model, hooks));
      } else {
        const dependency = new vm.SourceTextModule(`
          import { run } from './entry.mjs';
          export const Sink = globalThis.hooks;
          globalThis.capture(run(globalThis.model, globalThis.hooks));
          export const Expected = 5;
          globalThis.capture(run(globalThis.model, globalThis.hooks));
        `, { context });
        await dependency.link(specifier => {
          if (specifier === './entry.mjs') return entry;
          assert.equal(specifier, './deps.mjs');
          return dependency;
        });
        await dependency.evaluate();
      }
    }
  }
  return rows;
}

try {
  let cases = 0;
  for (const variant of variants) {
    const source = fixture(variant);
    const expected = await observe(source, variant);
    assert.notDeepEqual(await observe(fixture(variant, !variant.reversed), variant), expected, variant.name);
    if (!variant.local && !variant.reversed) {
      assert.deepEqual(expected[0], { result: 'ReferenceError', events: ['callee', 'left'] });
    }
    for (const opt of [0, 1, 2]) {
      const name = `${variant.name}-O${opt}`;
      const work = join(temporary, name);
      mkdirSync(work);
      const input = join(work, 'input.mjs');
      writeFileSync(input, source);
      const abc = join(work, 'input.abc');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      const output = join(work, 'export');
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}: ${JSON.stringify(record)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      assert.equal(/^import lazy /m.test(recovered), variant.imports === 'import lazy', name);
      const actual = await observe(recovered, variant);
      for (const [index, row] of actual.entries()) assert.deepEqual(row, expected[index], `${name} scenario ${index}`);
      cases += expected.length;
    }
  }
  console.log(`${cases} behavior comparisons`);
} finally {
  rmSync(temporary, { recursive: true, force: true });
}
