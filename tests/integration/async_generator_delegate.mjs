// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, disassemble, build] = process.argv.slice(2);
const temporary = mkdtempSync(join(build, 'async-generator-delegate-'));
const bodies = {
  discarded: 'yield* hooks.items();',
  consumed: 'const result = yield* hooks.items(); hooks.finish(result);',
  repeated: 'yield* hooks.items(); yield* hooks.items();',
  'with-await': 'await hooks.prepare(); const result = yield* hooks.items(); await hooks.finish(result);',
};

async function trace(run, action, close) {
  const events = [];
  const reason = {};
  const result = (name, value) => {
    events.push([name, value === reason ? 'reason' : value]);
    return Promise.resolve({
      get done() { events.push(['get done', name]); return name !== 'first'; },
      get value() { events.push(['get value', name]); return name; },
    });
  };
  const hooks = {
    prepare() { events.push('prepare'); },
    items() {
      assert.equal(this, hooks);
      let first = true;
      const iterator = {
        get next() {
          events.push('get next');
          return function (value) {
            assert.equal(this, iterator);
            const name = first ? 'first' : 'next';
            first = false;
            return result(name, value);
          };
        },
        get throw() {
          events.push('get throw');
          return action === 'throw' ? function (value) {
            assert.equal(this, iterator);
            assert.equal(value, reason);
            return result('throw', value);
          } : undefined;
        },
        get return() {
          events.push('get return');
          if (close === 'lookup') throw reason;
          if (close === 'absent') return undefined;
          return function (value) {
            assert.equal(this, iterator);
            if (action === 'missing-throw') assert.equal(arguments.length, 0);
            if (close === 'call') throw reason;
            if (close === 'await') return Promise.reject(reason);
            return result('return', value);
          };
        },
      };
      return {[Symbol.asyncIterator]() { events.push('acquire'); return iterator; }};
    },
    finish(value) { events.push(['finish', value]); },
  };
  const generator = run(hooks);
  assert.deepEqual(events, []);
  const read = pending => pending.then(
    value => [value.done, value.value],
    error => error === reason ? 'reason' : error instanceof TypeError ? 'TypeError' : String(error),
  );
  const first = await read(generator.next('ignored'));
  assert.deepEqual(first, [false, 'first']);
  const second = await read(action === 'next' ? generator.next('payload') :
    action === 'return' ? generator.return('payload') : generator.throw(reason));
  return {events, first, second, third: await read(generator.next('after')), last: await read(generator.next())};
}

function exportRecord(abc, output) {
  execFileSync(structure, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  return manifest.records.find(record => record.source_status !== 2);
}

function changeReceiver(abc, output) {
  const assembly = `${abc}.asm`;
  execFileSync(disassemble, ['--verbose', abc, assembly]);
  const call = readFileSync(assembly, 'utf8').split('\n')
    .find(line => /^\s*callthis1\s/.test(line));
  assert.match(call, /# offset:\s*0x[0-9a-f]+/i);
  const site = Number.parseInt(call.match(/# offset:\s*0x([0-9a-f]+)/i)[1], 16);
  const bytes = readFileSync(abc);
  assert.equal(bytes[site], 0x2e); // CALLTHIS1 imm8, receiver v8, payload v8.
  assert.notEqual(bytes[site + 2], bytes[site + 3]);
  bytes[site + 2] = bytes[site + 3]; // Call with the sent value instead of the iterator.
  let low = 1, high = 0;
  for (const byte of bytes.subarray(12)) {
    low = (low + byte) % 65521;
    high = (high + low) % 65521;
  }
  bytes.writeUInt32LE(high * 65536 + low, 8);
  writeFileSync(output, bytes);
}

try {
  for (const [label, body] of Object.entries(bodies)) {
    const code = `export async function* run(hooks) { ${body} }`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const input = join(temporary, `${label}.js`);
    writeFileSync(input, code);
    for (const opt of [0, 2]) {
      const output = join(temporary, `${label}-O${opt}`), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, input]);
      const record = exportRecord(abc, output);
      assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
      assert.match(record.source, /\.ets$/);
      const source = join(output, record.source);
      const recovered = readFileSync(source, 'utf8');
      assert.match(recovered, /\byield\s*\*/);
      const {run} = await import('data:text/javascript,' + encodeURIComponent(recovered));
      for (const [action, close] of [['next'], ['throw'], ['return'], ['return', 'absent'],
        ...['absent', 'lookup', 'call', 'await', undefined].map(close => ['missing-throw', close])]) {
        assert.deepEqual(await trace(run, action, close), await trace(original, action, close),
          `${label}/O${opt}/${action}/${close}`);
      }
      if (label !== 'discarded') continue;
      const changed = `${output}-foreign-receiver`;
      changeReceiver(abc, `${changed}.abc`);
      assert.equal(exportRecord(`${changed}.abc`, changed).source_status, 3);
    }
  }
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
