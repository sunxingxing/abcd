// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-loop-in-'));
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
const cases = [
  ['left', '("next" in value) && value.next'],
  ['right', 'flag && ("next" in value) && value.next'],
  ['alternate', 'flag ? value : ("next" in value) && value.next'],
  ['consequent', 'flag ? ("next" in value) : value'],
  ['argument', 'pass("next" in value)'],
  ['key', 'holder["next" in value]'],
  ['compare', '(("next" in value) === flag) && value.next'],
  ['negate', '!("next" in value) && value.next'],
];

function observe(run, input, flag, failure) {
  const events = [];
  const token = {};
  const effect = (name, result) => {
    events.push(name);
    if (name === failure) throw token;
    return result;
  };
  const tail = {id: 'tail'};
  const head = new Proxy(input === 'present' ? {id: 'head', next: tail} : {id: 'head'}, {
    has(target, key) { return effect(`has ${key}`, Reflect.has(target, key)); },
    get(target, key) { return effect(`get ${key}`, Reflect.get(target, key)); },
  });
  const holder = {get true() { return effect('key true', tail); }, get false() { return effect('key false', null); }};
  try {
    run(input === 'null' ? null : head, flag, flag => effect(`pass ${flag}`, flag ? tail : null),
      holder, node => effect(`visit ${node.id}`));
  } catch (error) {
    if (error === token) return {events, error: 'threw'};
    assert.ok(error instanceof TypeError);
    return {events, error: error.name};
  }
  return {events};
}

try {
  let comparisons = 0;
  for (const [name, initializer] of cases) {
    const source = `export function run(value, flag, pass, holder, visit) {
      for (let node = ${initializer}; node; node = node.next) visit(node);
    }`;
    const input = join(work, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const output = join(work, `${name}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
      const text = readFileSync(join(output, record.source), 'utf8');
      if (level === 0 && ['consequent', 'argument', 'key'].includes(name)) {
        // These contexts already reset the In parameter. No additional group.
        if (name === 'consequent') assert.match(text, /\? "next" in [\w$]+ :/);
        if (name === 'argument') assert.match(text, /[\w$]+\("next" in [\w$]+\)/);
        if (name === 'key') assert.match(text, /\["next" in [\w$]+\]/);
      }
      const recovered = await load(text);
      for (const input of ['present', 'absent', 'null']) for (const flag of [false, true]) {
        const expected = observe(original, input, flag, undefined);
        for (const failure of [undefined, ...new Set(expected.events)]) {
          assert.deepEqual(observe(recovered, input, flag, failure), observe(original, input, flag, failure),
            `${name}/O${level}/${input}/${flag}/${failure}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`In expressions in loop declarations: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
