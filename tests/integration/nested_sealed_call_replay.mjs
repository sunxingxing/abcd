// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'abcd-nested-call-replay-'));
const inner = 'probe.factory().record(value.id, 1, input?.time, {from: input?.from, kind})';
const computed = 'probe.factory()[probe.key()](value.id, value.token, input?.time, {from: input?.from, kind})';
const protect = body => `try { ${body} } catch (error) { return probe.catchCall(error); }`;
const cases = new Map([
  ['named', protect(`return sink.push(${inner});`)],
  ['computed', protect(`return sink[probe.outerKey()](${computed});`)],
  ['statement', `${protect(`sink.push(${inner});`)} return 99;`],
  ['deeper', protect(`return sink.push(probe.wrap(${inner}), probe.tail());`)],
  ['root', protect(`return ${inner};`)],
  ['split', `let id;
    try { id = value.id; } catch (error) { return probe.catchId(error); }
    ${protect(`return sink.push(probe.factory().record(id, 1, input?.time, {from: input?.from, kind, other: id}));`)}`],
]);

const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

function observe(run, present, replace, fault) {
  const events = [];
  const marker = {};
  const step = (label, result) => {
    events.push(label);
    if (fault === label) throw marker;
    return result;
  };
  const sink = {get push() {
    return step('outer lookup', function (...args) {
      assert.equal(this, sink);
      return step('outer invoke', args);
    });
  }};
  const receiver = {get record() {
    return step('inner lookup', function (...args) {
      assert.equal(this, receiver);
      return step('inner invoke', args);
    });
  }};
  const probe = {
    factory() { assert.equal(this, probe); return step('factory', receiver); },
    key() { return step('inner key', 'record'); },
    outerKey() { return step('outer key', 'push'); },
    wrap(value) { assert.equal(this, probe); return step('wrap', [value]); },
    tail() { return step('tail', 7); },
    catchCall(error) { assert.equal(error, marker); return step('catch call', 'caught call'); },
    catchId(error) { assert.equal(error, marker); return step('catch id', 'caught id'); },
  };
  const value = {
    get id() {
      if (replace && events.includes('inner lookup')) {
        Object.defineProperty(receiver, 'record', {value() { return step('replacement inner', 91); }});
      }
      if (replace && events.includes('outer lookup')) {
        Object.defineProperty(sink, 'push', {value() { return step('replacement outer', 92); }});
      }
      return step('id', 11);
    },
    get token() { return step('token', 13); },
  };
  const input = present ? {
    get time() { return step('time', 17); },
    get from() { return step('from', 19); },
  } : null;
  return {result: run(sink, probe, value, input, 23), events};
}

try {
  let comparisons = 0;
  for (const [name, body] of cases) {
    const original = `export function run(sink, probe, value, input, kind) { ${body} }`;
    const js = join(dir, `${name}.js`);
    const expected = await load(original);
    writeFileSync(js, original);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(dir, `${label}.abc`);
      const out = join(dir, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
        '--target-api-version=17', `--opt-level=${level}`, `--output=${abc}`, js]);
      execFileSync(structure, [abc, out, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${name}.mjs`));
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const present of [false, true]) for (const replace of [false, true]) {
        const {events} = observe(expected, present, replace);
        for (const fault of [null, ...new Set(events)]) {
          assert.deepEqual(observe(recovered, present, replace, fault),
            observe(expected, present, replace, fault), `${label}/${present}/${replace}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Nested sealed call replay: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(dir, {recursive: true, force: true});
}
