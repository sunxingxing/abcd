// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-phased-optional-spread-'));
const fixtures = [
  ['array', 'return [...data?.a?.b];'],
  ['member', 'return receiver.send(...data?.a?.b);'],
  ['optional_receiver', 'return receiver?.array?.send(...data?.a?.b);'],
  ['after_resume', 'const result = await wait(); receiver.saved = result; return receiver.array?.send(...data?.a?.b);'],
];
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

async function observe(run, name, absent, fault, replace) {
  const events = [];
  const token = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw token;
    return value;
  };
  const invoke = (label, target) => function (...values) {
    assert.equal(this, target);
    return event(label, values);
  };
  const child = {get send() { return event('get child send', invoke('child send', child)); }};
  const receiver = {
    get array() { return event('get array', absent === 'array' ? null : child); },
    get send() { return event('get send', invoke('send', receiver)); },
    set saved(value) { event('save await', value); },
  };
  const iterable = {
    [Symbol.iterator]() {
      event('iterator');
      let i = 0;
      return {next() {
        const index = i++;
        event('next');
        return {
          get done() { return event('done', index === 2); },
          get value() { return event('value', index + 19); },
        };
      }};
    },
  };
  const data = absent === 'data' ? undefined : {
    get a() {
      if (replace) {
        for (const target of [receiver, child])
          Object.defineProperty(target, 'send', {value: invoke('replacement send', target)});
      }
      return event('a', absent === 'a' ? null : {
        get b() { return event('b', absent === 'b' ? undefined : iterable); },
      });
    },
  };
  const result = await run(absent === 'receiver' ? null : receiver, data, async () => event('await', 11));
  if (result === token) return {events, error: 'original exception'};
  if (result instanceof Error) return {events, error: result.name};
  if (name === 'optional_receiver' && (absent === 'receiver' || absent === 'array'))
    assert.equal(result, undefined);
  return {events, result};
}

let comparisons = 0;
try {
  for (const [name, body] of fixtures) {
    const source = `export async function run(receiver, data, wait) {
      try { ${body} } catch (error) { return error; }
    }`;
    const javaScript = join(work, name + '.js');
    writeFileSync(javaScript, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, javaScript]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${output}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const absent of [null, 'data', 'a', 'b', 'receiver', 'array']) for (const replace of [false, true]) {
        const observed = await observe(original, name, absent, undefined, replace);
        if (name === 'array' && ['data', 'a', 'b'].includes(absent))
          assert.equal(observed.error, 'TypeError');
        for (const fault of [undefined, ...new Set(observed.events)]) {
          assert.deepEqual(await observe(recovered, name, absent, fault, replace),
            await observe(original, name, absent, fault, replace), `${name}/O${opt}/${absent}/${replace}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Phased optional array spread: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
