// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, fixtures] = process.argv.slice(2);
for (const line of readFileSync(join(fixtures, 'SHA256SUMS'), 'utf8').trim().split('\n')) {
  const [expected, file] = line.split(/\s+/);
  assert.equal(createHash('sha256').update(readFileSync(join(fixtures, file))).digest('hex'), expected, file);
}

const load = async file => (await import(`data:text/javascript;base64,${readFileSync(file).toString('base64')}`)).probe;

async function observe(probe, scenario) {
  const trace = [];
  const error = new Error('test');
  const step = name => {
    trace.push(name);
    if (name === scenario) throw error;
  };
  const argument = {
    get uid() { step('uid'); return 42; },
    get mode() { step('mode'); return 'notify'; }
  };
  const service = {
    get verify() {
      step('lookup');
      if (scenario === 'noncallable') return 0;
      return function(uid, options) {
        step('invoke');
        trace.push([this === service, uid, Array.isArray(options), Object.keys(options),
          Array.isArray(options) ? options[0] : options.mode]);
        if (scenario === 'reject') return Promise.reject(error);
        return Promise.resolve({
          get 0() { step('result'); return scenario === 'denied' ? 'no' : 'yes'; }
        });
      };
    },
    get granted() { step('granted'); return 'yes'; }
  };
  const report = caught => {
    trace.push(['report', caught === error, caught.constructor.name]);
    if (scenario === 'report') throw error;
  };
  if (scenario === 'report') {
    Object.defineProperty(argument, 'mode', {get() { throw error; }});
  }
  try {
    return {trace, returned: await probe(service, argument, report)};
  } catch (caught) {
    return {trace, threw: caught === error};
  }
}

const temporary = mkdtempSync(join(tmpdir(), 'abcd-literal-phi-'));
try {
  for (const type of ['array', 'object']) {
    const original = await load(join(fixtures, `try-${type}.js`));
    for (const opt of [0, 1, 2]) {
      const output = join(temporary, `${type}-o${opt}`);
      execFileSync(engine, [join(fixtures, `try-${type}-O${opt}.abc`), output,
        '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(item => item.planned_source === `sources/try_${type}.mjs`);
      assert.ok(record?.source_complete && record.source, JSON.stringify(record?.source_failure));
      const decompiled = await load(join(output, record.source));
      for (const scenario of ['ok', 'denied', 'uid', 'mode', 'lookup', 'invoke',
        'reject', 'result', 'granted', 'noncallable', 'report']) {
        assert.deepEqual(await observe(decompiled, scenario), await observe(original, scenario),
          `${type} O${opt} ${scenario}`);
      }
    }
  }
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
