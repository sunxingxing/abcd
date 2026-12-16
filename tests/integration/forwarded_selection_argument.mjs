// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'forwarded-selection-argument-'));
const error = new Error('effect failure');
const select = 'window.devicePixelRatio || (window.screen && window.screen.deviceXDPI / window.screen.logicalXDPI)';
const body = `let ratio = 1;
  if (present) ratio = Math.max(${select} || 1, 1);
  return ratio;`;
const cases = [
  ['caught', `export function run(present, trap) { try { ${body} } catch(e) { return trap(e); } }`],
  ['async', `export async function run(present) { ${body} }`],
  ['ordinary', `export function run(present) { ${body} }`],
  ['observable-join', `export function run(present, trap, observe) {
    try {
      if (!present) return 1;
      const retained = ${select};
      observe(retained);
      return Math.max(retained || 1, retained);
    } catch (e) { return trap(e); }
  }`],
];
const moduleOf = source => import('data:text/javascript,' + encodeURIComponent(source));

function nestedSelection({ awaited, coalesce, retained }) {
  const choice = coalesce
    ? '(value.first ?? (value.second ? true : false)) ? value.yes : value.no'
    : 'value.first && !value.second ? value.yes : value.no';
  return `
export function capture(hooks) {
  const sink = hooks.sink;
  return ${awaited ? 'async ' : ''}function run(value, types) {
    switch (value.kind) {
      case types.A:
      case types.B:
      case types.C:
        if (value.ready1) {
          try { return hooks.transform(value, false); } catch (e) { hooks.warn(e); }
        }
      case types.D:
      case types.E:
        if (value.ready2) {
          try { return hooks.transform(value, true); } catch (e) { hooks.warn(e); }
        }
      case types.F:
        ${retained ? `const chosen = ${choice};` : ''}
        return ${awaited ? 'await ' : ''}sink.emit(value.a, value.b, ${retained ? 'chosen' : choice}, value.tail);
      default: return hooks.fallback(value);
    }
  };
}
`;
}

async function observeNested(capture, kind, first, second, failsAt) {
  const events = [];
  const note = (event, value) => {
    events.push(event);
    if (event === failsAt) throw error;
    return value;
  };
  const sink = {
    get emit() {
      return note('callee', function(...args) {
        assert.equal(this, sink);
        return note('invoke', args);
      });
    },
  };
  const value = {
    kind,
    ready1: true,
    ready2: true,
    get a() {
      // The earlier argument can change the member before the nested tests.
      // The original Reference has already saved its getter result.
      Object.defineProperty(sink, 'emit', { value: () => note('replacement', []) });
      return note('argument', 1);
    },
    b: 2,
    get first() { return note('first', first); },
    get second() { return note('second', second); },
    get yes() { return note('yes', 3); },
    get no() { return note('no', 4); },
    get tail() { return note('tail', 5); },
  };
  const run = capture({
    sink,
    transform(value, second) {
      note(second ? 'second transform' : 'first transform');
      throw error;
    },
    warn(thrown) { assert.equal(thrown, error); note('catch'); },
    fallback() { return note('fallback', []); },
  });
  const types = Object.fromEntries([...('ABCDEF')].map(key => [key, key]));
  try {
    return { result: await run(value, types), events };
  } catch (thrown) {
    assert.equal(thrown, error);
    return { threw: true, events };
  }
}

async function nestedComparisons() {
  let count = 0;
  for (const [name, options] of [
    ['nested-callee', {}],
    ['nested-await', { awaited: true }],
    ['nullish-predicate', { coalesce: true }],
    ['retained-before-callee', { retained: true }],
  ]) {
    const source = nestedSelection(options);
    const original = (await moduleOf(source)).capture;
    for (const opt of [0, 1, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=24', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`${stem}.mjs`));
      assert.ok(record?.source_complete, stem + JSON.stringify(record?.source_failure));
      const recovered = (await moduleOf(readFileSync(join(output, record.source), 'utf8'))).capture;
      for (const kind of ['A', 'D', 'F', 'Z']) {
        for (const first of [null, false, true]) {
          for (const second of [false, true]) {
            for (const failsAt of [null, 'callee', 'argument', 'first', 'second', 'yes', 'no', 'tail', 'invoke']) {
              const args = [kind, first, second, failsAt];
              assert.deepEqual(await observeNested(recovered, ...args), await observeNested(original, ...args),
                `${stem} ${JSON.stringify(args)}`);
              count++;
            }
          }
        }
      }
    }
  }
  return count;
}

async function observe(run, present, ratio, screen, throwsAt) {
  const events = [];
  const event = (name, value) => {
    events.push(name);
    if (name === throwsAt) throw error;
    return value;
  };
  const page = {
    get devicePixelRatio() {
      // The invocation must keep the original property and receiver even
      // when an earlier argument callback replaces the member.
      Object.defineProperty(Math, 'max', {value: replacement, configurable: true});
      return event('ratio', ratio);
    },
    get screen() {
      return event('screen', screen && {
        get deviceXDPI() { return event('dpi', 144); },
        get logicalXDPI() { return event('logical', 96); },
      });
    },
  };
  const originalMax = Object.getOwnPropertyDescriptor(Math, 'max');
  const originalWindow = Object.getOwnPropertyDescriptor(globalThis, 'window');
  const trap = thrown => {
    assert.equal(thrown, error);
    return event('catch', 'caught');
  };
  const replacement = function(left, right) {
    assert.equal(this, Math);
    return event('replacement', originalMax.value(left, right));
  };
  Object.defineProperty(Math, 'max', {configurable: true, get() {
    return event('callee', function(left, right) {
      assert.equal(this, Math);
      return event('invoke', originalMax.value(left, right));
    });
  }});
  Object.defineProperty(globalThis, 'window', {configurable: true, value: page});
  try {
    const value = await run(present, trap, saved => event('observe', saved));
    return {value, events};
  } catch (thrown) {
    assert.equal(thrown, error);
    return {value: 'threw', events};
  } finally {
    Object.defineProperty(Math, 'max', originalMax);
    if (originalWindow) Object.defineProperty(globalThis, 'window', originalWindow);
    else delete globalThis.window;
  }
}

let comparisons = 0;
try {
  for (const [name, source] of cases) {
    const original = await moduleOf(source);
    for (const opt of [0, 1, 2]) {
      const stem = `${name}-O${opt}`;
      const input = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${stem}.mjs`));
      assert.ok(record?.source_complete, stem + JSON.stringify(record?.source_failure));
      const recovered = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      for (const present of [false, true]) {
        for (const ratio of [undefined, null, false, 0, 2.25]) {
          for (const screen of [false, true]) {
            for (const throwsAt of [null, 'callee', 'ratio', 'screen', 'dpi', 'logical', 'invoke', 'observe', 'replacement']) {
              const args = [present, ratio, screen, throwsAt];
              const expected = await observe(original.run, ...args);
              assert.deepEqual(await observe(recovered.run, ...args), expected,
                `${stem} present=${present} ratio=${ratio} screen=${screen} throws=${throwsAt}`);
              comparisons++;
            }
          }
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons, nestedComparisons: await nestedComparisons()}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
