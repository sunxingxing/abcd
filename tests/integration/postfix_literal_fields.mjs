// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-postfix-literal-fields-'));
const load = text => import('data:text/javascript,' + encodeURIComponent(text));
const forms = [
  {count: 1}, {count: 2}, {count: 4}, {count: 8},
  {count: 4, update: '--'}, {count: 4, async: true}, {count: 4, observeIndex: true},
];

function source({count, update = '++', async = false, observeIndex = false}) {
  const fields = Array.from({length: count}, (_, index) => 'p' + index + ': db.get(i' + update + ')');
  const before = async ? 'await observe("before");' : '';
  const catchValue = observeIndex ? 'error, i' : 'error';
  return 'export ' + (async ? 'async ' : '') + 'function run(model, db, observe, input) {\n' +
    '  let i = input;\n  ' + before + '\n' +
    '  try { do { model.accountInfos.push({' + fields.join(', ') + '}); } while (db.goToNextRow()); }\n' +
    '  catch (error) { return observe(' + catchValue + '); }\n  return i;\n}\n';
}

async function observe(run, inputType, failAt, replace) {
  const effects = [];
  const fault = {};
  let row = 0;
  let field = 0;
  function effect(name, value) {
    effects.push(value === undefined ? name : [name, value]);
    if (failAt === name) throw fault;
  }
  const receiver = {};
  function apply(name) {
    return function (value) {
      assert.equal(this, receiver);
      effect(name + row, value);
    };
  }
  Object.defineProperty(receiver, 'push', {configurable: true, get() {
    effect('callee' + row);
    return apply('push');
  }});
  const model = {get accountInfos() {
    effect('receiver' + row);
    return receiver;
  }};
  const db = {
    get get() {
      effect('getter' + row + ':' + field);
      if (replace && row === 0 && field === 0)
        Object.defineProperty(receiver, 'push', {value: apply('replacement'), configurable: true});
      return function (value) {
        assert.equal(this, db);
        effect('field' + row + ':' + field++, value);
        return value;
      };
    },
    goToNextRow() {
      effect('step' + row);
      field = 0;
      return ++row === 1;
    },
  };
  const input = {
    number: 3, string: '3', bigint: 3n,
    object: {[Symbol.toPrimitive](hint) { effect('coerce', hint); return 3; }},
  }[inputType];
  const handler = (value, index) => {
    if (value === 'before') { effect('before'); return; }
    assert.equal(value, fault);
    if (index === input && inputType === 'object') index = 'input object';
    effect('caught', index);
    return 'caught';
  };
  try {
    return {result: await run(model, db, handler, input), effects};
  } catch (error) {
    assert.equal(error, fault);
    return {threw: true, effects};
  }
}

try {
  let comparisons = 0;
  for (const [index, form] of forms.entries()) {
    const text = source(form);
    const fixture = join(directory, 'case-' + index + '.js');
    writeFileSync(fixture, text);
    const original = (await load(text)).run;
    for (const opt of [0, 2]) {
      const stem = index + '-O' + opt;
      const abc = join(directory, stem + '.abc');
      const output = join(directory, stem);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--record-name=postfix_fields', '--opt-level=' + opt, '--output=' + abc, fixture]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      if (form.observeIndex && row?.source_status === 3) {
        // Different original catch states still need their own staging.
        assert.equal(row.source_failure.call_reference?.temporary, 4, JSON.stringify(row));
        continue;
      }
      assert.equal(row?.source_complete, true, JSON.stringify({index, opt, row}));
      const recovered = (await load(readFileSync(join(output, row.source), 'utf8'))).run;
      const faults = [undefined, 'receiver0', 'callee0', 'coerce', 'step0', 'push0',
        'replacement1', 'before'];
      for (let field = 0; field < form.count; ++field)
        faults.push('getter0:' + field, 'field0:' + field, 'field1:' + field);
      for (const input of ['number', 'string', 'bigint', 'object']) for (const replace of [false, true]) {
        for (const failAt of faults) {
          const args = [input, failAt, replace];
          assert.deepEqual(await observe(recovered, ...args), await observe(original, ...args),
            JSON.stringify({index, opt, args}));
          ++comparisons;
        }
      }
    }
  }
  console.log(comparisons + ' postfix field order and exception comparisons');
} finally {
  rmSync(directory, {recursive: true, force: true});
}
