import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-literal-spread-'));
const source = `
export function plain(make) {
  return {first: [...make(1)], second: [0, ...make(2), 9]};
}
export function nested(make) {
  return {inner: {flag: true, first: [...make(1)], second: [...make(2)]}, tail: [...make(3)]};
}
export function consecutive(make) {
  const first = {flag: true, items: [...make(1)]};
  const second = {flag: false, items: [...make(2)]};
  return first.items.concat(second.items);
}
export function caught(make, handle) {
  try { return {x: [...make(1), ...make(2)], y: [...make(3)]}; }
  catch (error) { return handle(error); }
}
export async function awaited(make) {
  return {first: [...await make(1)], second: [...await make(2)]};
}`;

async function observe(fn, form, failingOperand, fault, length) {
  const events = [];
  function step(id, phase) {
    events.push([id, phase]);
    if (id === failingOperand && phase === fault) throw new Error('fault-' + phase);
  }
  function iterable(id) {
    return {
      get [Symbol.iterator]() {
        step(id, 'lookup');
        return () => {
          step(id, 'iterator');
          let index = 0;
          return {
            next() {
              step(id, 'next');
              return {
                get done() { step(id, 'done'); return index === length; },
                get value() { step(id, 'value'); return id * 10 + index++; },
              };
            },
            return() { step(id, 'close'); return {}; },
          };
        };
      },
    };
  }
  function make(id) {
    step(id, 'call');
    if (form !== 'awaited') return iterable(id);
    return Promise.resolve().then(() => { step(id, 'resume'); return iterable(id); });
  }
  function handle(error) { events.push(['catch', error.message]); return {caught: error.message}; }
  try {
    const result = await fn(make, handle);
    // Serialization retains insertion order for the non-index object fields.
    return {value: JSON.stringify(result), events};
  } catch (error) {
    return {error: error.name, message: error.message, events};
  }
}

try {
  const input = join(directory, 'input.js');
  const reference = join(directory, 'reference.mjs');
  writeFileSync(input, source);
  writeFileSync(reference, source);
  const expected = await import(pathToFileURL(reference));
  for (const level of [0, 2]) {
    const out = join(directory, 'O' + level);
    const abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = await import(pathToFileURL(emitted));
    let cases = 0;
    for (const [form, operands] of Object.entries({plain: 2, nested: 3, consecutive: 2, caught: 3, awaited: 2})) {
      const faults = ['call', 'lookup', 'iterator', 'next', 'done', 'value'];
      if (form === 'awaited') faults.push('resume');
      for (const length of [0, 1, 3]) {
        for (const [id, fault] of [[0, undefined], ...Array.from({length: operands},
          (_, i) => faults.map(phase => [i + 1, phase])).flat()]) {
          assert.deepEqual(await observe(actual[form], form, id, fault, length),
            await observe(expected[form], form, id, fault, length),
            `O${level}/${form}/${id}/${fault}/${length}`);
          ++cases;
        }
      }
    }
    console.log(`O${level}: ${cases} execution comparisons`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
