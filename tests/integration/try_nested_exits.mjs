// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
import {sdkFixtureReplay} from './for_of_close_reentry_oracle.mjs';

const [structure, compiler, disassembler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-try-nested-exits-'));

const decision = `
  emit(1);
  if (route === 2) break late;
  if (route === 1) break middle;
`;
const handler = `catch (error) {
  emit(error);
  if (route === 3) break late;
  break middle;
}`;
const protection = `try { ${decision} break early; } ${handler}`;
const labels = (body, first = 'emit(2);', second = 'emit(3);') => `
  late: {
    middle: {
      early: { ${body} }
      ${first}
    }
    ${second}
  }
`;
const fixtures = [
  ['three-exits', `${labels(protection)} return emit(4);`],
  ['try-in-loop', `while (repeat()) { ${labels(protection)} emit(4); } return emit(5);`],
  ['loop-in-try', `${labels(`try { while (repeat()) { ${decision} } break early; } ${handler}`)} return emit(4);`],
  ['loop-exit-through-child-try', `
    let carried = route;
    try {
      while (repeat()) {
        const item = emit(1);
        try {
          carried = emit(item);
          if (route === 1) break;
        } catch (inner) {
          emit(inner);
        }
      }
    } catch (outer) { emit(outer); }
    return carried;`],
  ['loop-exits-through-child-tries', `
    let carried = route;
    try {
      while (repeat()) {
        const item = emit(1);
        try {
          try {
            carried = emit(item);
            if (route === 1) break;
          } catch (inner) { emit(inner); }
          if (route === 2) { carried = emit(2); break; }
        } catch (middle) { emit(middle); }
      }
    } catch (outer) { emit(outer); }
    return carried;`],
  ['shared-while-exit-copies', `
    let a = route, b = 0;
    try {
      while (repeat()) {
        const x = emit(route);
        if (route === 1) { a = x; b = route; break; }
        if (route === 2) { a = route; b = x; break; }
        a = emit(x);
      }
    } catch (error) { a = emit(error); }
    emit(b);
    return a;`],
  ['shared-do-exit-copies', `
    let a = route, b = 0;
    try {
      do {
        const x = emit(route);
        if (route === 1) { a = x; b = route; break; }
        if (route === 2) { a = route; b = x; break; }
        if (route === 3) { a = true; b = x; break; }
        a = emit(x);
      } while (repeat());
    } catch (error) { a = emit(error); }
    emit(b);
    return a;`],
  ['nested-try', `${labels(`
    try { try { ${decision} } ${handler} emit(2); }
    catch (outer) { emit(outer); }
    break early;`, 'emit(3);', 'emit(4);')} return emit(5);`],
  ['sibling-entry', `${labels(`if (route === 4) { emit(0); break middle; } else { ${protection} }`)} return emit(4);`],
  ['finally', `${labels(`try { ${protection} } finally { emit(5); }`)} return emit(4);`],
  ['edge-copies', `let carried = route; ${labels(`
    try {
      carried = emit(1);
      if (route === 2) { carried = emit(2); break late; }
      if (route === 1) break middle;
      break early;
    } catch (error) {
      carried = emit(error);
      if (route === 3) break late;
      break middle;
    }`, 'carried = emit(carried);', 'emit(carried);')} return carried;`],
];

function observe(run, route, limit, faults, results) {
  const trace = [];
  let emitted = 0, checked = 0;
  try {
    const value = run(route, payload => {
      trace.push(['emit', payload]);
      ++emitted;
      assert.ok(emitted < results.length, 'repeated effects');
      if (faults.has(emitted)) throw faults.get(emitted);
      return results[emitted];
    }, () => {
      trace.push(['repeat', checked]);
      return checked++ < limit;
    });
    return {trace, value, thrown: false};
  } catch (value) {
    assert.ok([...faults.values()].includes(value), 'unexpected thrown value');
    return {trace, value, thrown: true};
  }
}

function same(left, right) {
  return left.thrown === right.thrown && Object.is(left.value, right.value) &&
    left.trace.length === right.trace.length && left.trace.every(([event, value], i) =>
      event === right.trace[i][0] && Object.is(value, right.trace[i][1]));
}

let cases = 0, sdkDifferences = 0;
try {
  for (const [name, body] of fixtures) {
    const input = join(directory, `${name}.js`);
    const script = `export function run(route, emit, repeat) { ${body} }`;
    writeFileSync(input, script);
    const source = await import(`data:text/javascript,${encodeURIComponent(script)}`);
    for (const level of [0, 1, 2]) {
      const label = `${name} O${level}`;
      const output = join(directory, `${name}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      const assembly = `${output}.pa`;
      execFileSync(disassembler, ['--verbose', abc, assembly]);
      const bytecode = sdkFixtureReplay(readFileSync(assembly, 'utf8'));
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const restored = await import(pathToFileURL(join(output, record.source)));
      for (const route of [0, 1, 2, 3, 4]) {
        for (const limit of [0, 1, 3]) {
          for (let first = 0; first <= 8; ++first) {
            for (const second of [0, first + 1, first + 2]) {
              const faults = new Map([[first, undefined], [second, {}]]);
              const results = Array.from({length: 40}, () => ({}));
              const expected = observe(bytecode, route, limit, faults, results);
              const actual = observe(restored.run, route, limit, faults, results);
              const scenario = `${label}, route ${route}, limit ${limit}, faults ${first} and ${second}`;
              assert.ok(same(actual, expected), `${scenario}: ${JSON.stringify({actual, expected})}`);
              const original = observe(source.run, route, limit, faults, results);
              if (!same(original, expected)) {
                assert.equal(name, 'finally', scenario);
                ++sdkDifferences;
              }
              if (name === 'finally' && route === 0 && limit === 0 && first === 0 && second === 2) {
                // On this path the SDK duplicates cleanup inside the inner
                // protected interval, so that catch observes cleanup throwing.
                assert.equal(original.thrown, true, scenario);
                assert.equal(expected.thrown, false, scenario);
                assert.equal(expected.trace[2][1], faults.get(second), scenario);
              }
              ++cases;
            }
          }
        }
      }
    }
  }
  console.log(JSON.stringify({fixtures: fixtures.length, cases, sdkDifferences}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
