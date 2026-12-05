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
    for (const opt of [0, 2]) {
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
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
