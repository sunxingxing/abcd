// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-entry-loop-selections-'));
const shapes = {
  boolean: 'while (!!input.more()) input.sink.push(input.next());',
  conditional: 'while (input.more() ? true : false) input.sink.push(input.next());',
  inverse: 'while (input.more() ? false : true) input.sink.push(input.next());',
  forCondition: 'for (; input.more() ? true : false;) input.sink.push(input.next());',
  nested: 'while ((input.more() ? input.left() : input.right()) ? true : false) input.sink.push(input.next());',
  compound: 'while ((input.more() ? true : false) && input.keep()) input.sink.push(input.next());',
  withContinue: `while (input.more() ? true : false) {
    if (input.skip()) continue;
    input.sink.push(input.next());
  }`,
  afterPrefix: 'input.begin(); while (input.more() ? true : false) input.sink.push(input.next());',
};

function observe(run, name, times, truthy, falsy, fault) {
  const events = [];
  const stopped = new Error(fault);
  let checks = 0;
  const event = (key, value) => {
    events.push(key);
    assert.ok(events.length <= 64, 'the loop ran beyond its final condition');
    if (key === fault) throw stopped;
    return value;
  };
  const sink = {
    get push() {
      return event('lookup', function (item) {
        assert.equal(this, sink);
        event(`push:${item}`);
      });
    },
  };
  const input = {
    get more() {
      return event('condition getter', function() {
        assert.equal(this, input);
        const active = checks++ < times;
        return event('condition', active !== (name === 'inverse') ? truthy : falsy);
      });
    },
    get sink() { return event('sink', sink); },
    left() { assert.equal(this, input); return event('left', truthy); },
    right() { assert.equal(this, input); return event('right', falsy); },
    keep() { assert.equal(this, input); return event('keep', truthy); },
    next() { assert.equal(this, input); return event('next', checks); },
    skip() { assert.equal(this, input); return event('continue', checks % 2 !== 0); },
    begin() { assert.equal(this, input); event('prefix'); },
  };
  try {
    return {value: run(input), events};
  } catch (error) {
    assert.equal(error, stopped);
    return {fault, events};
  }
}

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(shapes)) {
    const source = `export function run(input) { ${body} }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const times of [0, 1, 3]) for (const [truthy, falsy] of [[true, false], [{}, undefined]]) {
        for (const fault of ['', 'condition getter', 'condition', 'prefix', 'continue', 'left', 'right', 'keep',
          'sink', 'lookup', 'next', 'push:1']) {
          assert.deepEqual(observe(recovered, name, times, truthy, falsy, fault),
            observe(original, name, times, truthy, falsy, fault), `${label} ${times} ${fault}`);
          comparisons++;
        }
      }
    }
  }
  console.log(`Method-entry loop selections: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
