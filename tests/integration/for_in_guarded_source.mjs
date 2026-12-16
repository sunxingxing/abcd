// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixtures] = process.argv.slice(2);
const temporary = mkdtempSync(join(tmpdir(), 'abcd-guarded-for-in-'));
const oracle = readFileSync(join(fixtures, 'guarded_source.js'), 'utf8');
let imports = 0;
const instantiate = source =>
  import('data:text/javascript;base64,' + Buffer.from(source).toString('base64') + '#' + imports++);
const exception = {};
function inherited(log, mode) {
  const prototype = {
    get svg() { log.push('read preferred'); return mode === 'prefer'; },
    get first() {
      log.push('read first');
      if (mode === 'getter throws') throw exception;
      return false;
    },
    get last() { log.push('read last'); return true; },
  };
  if (mode !== 'proxy throws') return prototype;
  return new Proxy(prototype, {
    ownKeys() { log.push('enumerate'); throw exception; },
  });
}
async function observe(source, own, mode) {
  const {add, pick} = await instantiate(source);
  const trace = [];
  for (const [key, value] of own) add(key, value);
  if (mode) add('__proto__', inherited(trace, mode));
  try { return {trace, result: pick()}; }
  catch (error) { return {trace, originalException: error === exception}; }
}

try {
  const cases = [
    [], [['svg', 1]], [['z', 0], ['a', 1]],
    [['10', true], ['2', true]], [['last', false], ['first', false]],
  ];
  const modes = [null, 'prefer', 'inherited', 'getter throws', 'proxy throws'];
  for (const optimization of [0, 1, 2]) {
    const abc = join(fixtures, 'guarded_source-O' + optimization + '.abc');
    const output = join(temporary, 'O' + optimization);
    const compiled = spawnSync(structure, [abc, output, '--value-source'], {encoding: 'utf8'});
    assert.ifError(compiled.error);
    assert.equal(compiled.status, 0, compiled.stderr);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records
      .find(item => item.planned_source === 'sources/guarded_source.mjs');
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const source = readFileSync(join(output, record.source), 'utf8');
    for (const own of cases) for (const mode of modes)
      assert.deepEqual(await observe(source, own, mode), await observe(oracle, own, mode));
    const wrong = source.replace(/for \(([^)\n]+) in ([^)\n]+)\)/,
      'for ($1 of Object.keys($2))');
    assert.notEqual(wrong, source);
    for (const mode of ['inherited', 'proxy throws'])
      assert.notDeepEqual(await observe(wrong, [], mode), await observe(oracle, [], mode));
    assert.deepEqual(await observe(source, [], 'proxy throws'),
      {trace: ['read preferred', 'enumerate'], originalException: true});
  }
  console.log('O0 and O2 native for-in passed 50 behavior comparisons and rejected the own-keys mutation');
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
