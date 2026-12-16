// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'concurrent-iterator-'));
const load = source => import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));

function observe(scan, mode) {
  const trace = [];
  const item = {get n() {
    trace.push('read');
    if (mode === 'read') throw Error();
    return 7;
  }};
  let done = mode === 'empty';
  const input = {
    [Symbol.iterator]() { return this; },
    next() {
      trace.push('next');
      const result = {done, value: item};
      done = true;
      return result;
    },
    get return() {
      trace.push('getter');
      if (mode === 'getter') throw Error();
      if (mode === 'absent') return undefined;
      return function () {
        trace.push(this === input ? 'close' : 'wrong receiver');
        if (mode === 'close') throw Error();
        return mode === 'invalid' ? null : {};
      };
    },
  };
  const value = scan(input, x => { trace.push('call'); return x.n; });
  return [value === item ? 'item' : value, trace];
}

try {
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    for (const [i, body] of [
      'return 1;', 'return x;', 'return x.n;', 'return fn(x);', 'if (!x) continue; return fn(x);',
      'const saved = fn(x); return saved;',
    ].entries()) {
      const source = `export function scan(xs, fn) {
        "use concurrent";
        try { for (const x of xs) { ${body} } } catch (e) { return -1; }
        return 0;
      }`;
      const file = join(dir, 'loop' + api + level + i);
      writeFileSync(file + '.js', source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=' + api,
        '--opt-level=' + level, '--output=' + file + '.abc', file + '.js']);
      execFileSync(engine, [file + '.abc', file, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(file, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      const text = readFileSync(join(file, record.source), 'utf8');
      assert.match(text, /"use concurrent"/);
      const original = await load(source);
      const recovered = await load(text);
      for (const mode of ['normal', 'empty', 'absent', 'getter', 'close', 'invalid', 'read'])
        assert.deepEqual(observe(recovered.scan, mode), observe(original.scan, mode), file + mode);
    }
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
