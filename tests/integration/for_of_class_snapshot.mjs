// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-for-of-class-snapshot-'));
const fixtures = [
  ['plain', '', 'class Entry { get() { return 7; } } host.use(Entry, item);'],
  ['captured', '', 'class Entry { get() { return capture; } } host.use(Entry, item);'],
  ['resumed', 'async', 'const loaded = await host.load(item); class Entry { get() { return capture; } } host.use(Entry, loaded);'],
  ['nested', '', `for (const sub of host.more(item)) {
    class Entry { get() { return capture; } }
    host.use(Entry, sub);
    if (host.stop(sub)) return state;
  }`],
];
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

async function observe(run, length, stop, fault) {
  const events = [];
  const exception = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw exception;
    return value;
  };
  const items = (label, count) => ({[Symbol.iterator]() {
    event(`${label} acquire`);
    let index = 0;
    const iterator = {
      get next() {
        event(`${label} next getter`);
        return function () {
          assert.equal(this, iterator);
          const i = ++index;
          event(`${label} next ${i}`);
          return {
            get done() { return event(`${label} done ${i}`, i > count); },
            get value() { return event(`${label} value ${i}`, i); },
          };
        };
      },
      return() { assert.equal(this, iterator); return event(`${label} close`, {}); },
    };
    return iterator;
  }});
  const classes = [];
  const host = {
    seed() { return event('seed', 11); },
    more(item) { return event(`more ${item}`, items('inner', 2)); },
    async load(item) { await 0; return event(`load ${item}`, item + 17); },
    use(Entry, value) {
      classes.push(Entry);
      event(`use ${new Entry().get()}/${value}`);
    },
    stop(value) { return event(`stop ${value}`, stop && value === 1); },
    fail(value, error) { assert.equal(error, exception); return ['caught', value]; },
  };
  let result;
  try { result = await run(items('outer', length), host); }
  catch (error) { assert.equal(error, exception); result = 'threw'; }
  return {result, events, retained: classes.map(Entry => new Entry().get())};
}

let comparisons = 0;
try {
  for (const [name, mode, body] of fixtures) {
    const source = `export ${mode} function run(items, host) {
      let capture = host.seed(); let state = null;
      try {
        for (const item of items) {
          state = item; ${body}
          if (host.stop(item)) return state;
        }
      } catch (error) { return host.fail(state, error); }
      return state;
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${output}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const length of [0, 2]) for (const stop of [false, true]) {
        const {events} = await observe(original, length, stop);
        for (const fault of [undefined, ...new Set(events)]) {
          assert.deepEqual(await observe(recovered, length, stop, fault),
            await observe(original, length, stop, fault), `${name}/O${opt}/${length}/${stop}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`For-of class snapshots: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
