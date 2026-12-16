// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'joined-call-reference-'));
const load = async source =>
  (await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`)).run;
const shapes = [
  {name: 'named', expression: '(base?.run)()'},
  {name: 'computed', expression: '(base?.[input?.name])()'},
  {name: 'async', expression: '(await (base?.[input?.name])())?.result', async: true},
  {name: 'twice', prefix: '(base?.run)();', expression: '(base?.[input?.name])()'},
  {name: 'chain', expression: 'base?.[input?.name]()', chain: true},
];

async function observe(run, state, fault) {
  const trace = [];
  const observeEvent = (event, value) => {
    trace.push(event);
    if (event === fault) throw new Error(`failure: ${event}`);
    return value;
  };
  const input = {get name() { return observeEvent('key', 'run'); }};
  const receiver = {get run() {
    return observeEvent('getter', state === 'notCallable' ? 0 : function (...args) {
      assert.equal(this, receiver);
      return observeEvent('invoke', {result: args.length});
    });
  }};
  const base = state === 'null' ? null : state === 'undefined' ? undefined : receiver;
  const result = await run(base, input, () => observeEvent('argument', 17));
  return {result, trace};
}

function exportRecord(abc, name) {
  const output = join(directory, name);
  const options = ['--workers', '8', '--debug-artifacts'];
  execFileSync(engine, [abc, output, ...options]);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record, name);
  return {record, output};
}

function traceReceivers(run, fault) {
  const events = [];
  const make = name => ({reset: true, get note() {
    events.push(['get', name]);
    if (fault === name) throw fault;
    const owner = this;
    return function (value) {
      assert.equal(this, owner);
      events.push(['call', name, Array.isArray(value) ? value.length : value]);
    };
  }});
  const first = make('first'), second = make('second');
  const rows = [[first], [second, {skip: true}], [], [first, second], [first]];
  try {
    assert.equal(run(rows, make('initial')), first);
  } catch (error) {
    assert.equal(error, fault);
    events.push(['throw', fault]);
  }
  return events;
}

try {
  // Early exit and normal exhaustion join different receiver versions.
  // A saved receiver must keep its earlier activation across reassignment.
  for (const [variant, call] of Object.entries({
    direct: 'target.note(row);',
    argument: 'target.note(row.length);',
    saved: 'before.note(row.length);',
  })) {
    const source = `export function run(rows, initial) {
      let target = initial;
      for (const row of rows) {
        const before = target;
        let ready = true;
        for (const option of row) {
          if (option.skip) { ready = false; break; }
          if (option.reset) target = option;
        }
        if (ready) ${call}
      }
      return target;
    }`;
    const file = join(directory, variant + '.js');
    writeFileSync(file, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const name = variant + '-O' + opt;
      const abc = join(directory, name + '.abc');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, file]);
      const {record, output} = exportRecord(abc, name);
      assert.equal(record.source_status, 0, name);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const fault of [null, 'first', 'second'])
        assert.deepEqual(traceReceivers(recovered, fault), traceReceivers(original, fault), name);
    }
  }
  for (const shape of shapes) {
    const source = `export ${shape.async ? 'async ' : ''}function run(base, input, arg) {
      try { ${shape.prefix ?? ''} return ${shape.expression}; }
      catch (error) { return error.name; }
    }`;
    const sourcePath = join(directory, `${shape.name}.js`);
    writeFileSync(sourcePath, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const name = `${shape.name}-O${opt}`;
      const abc = join(directory, `${name}.abc`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, sourcePath]);
      const ordinary = exportRecord(abc, name);
      assert.equal(ordinary.record.source_status, 0, `${name} ${JSON.stringify(ordinary.record.source_failure)}`);
      const text = readFileSync(join(ordinary.output, ordinary.record.source), 'utf8');
      if (!shape.chain) {
        assert.match(text, /\?\.[^\n]+\)\(\)/, name);
        assert.doesNotMatch(text, /\?\.\[\([^\n]*\?\./, name);
      }
      assert.doesNotMatch(text, /arkCallReceiver/, name);
      const recovered = await load(text);
      for (const state of ['null', 'undefined', 'receiver', 'notCallable']) {
        for (const fault of [null, 'key', 'getter', 'argument', 'invoke']) {
          assert.deepEqual(await observe(recovered, state, fault), await observe(original, state, fault),
            `${name} state=${state} fault=${fault}`);
        }
      }
      const absent = await observe(recovered, 'null', null);
      assert.deepEqual(absent, {result: shape.chain ? undefined : 'TypeError', trace: []}, name);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
