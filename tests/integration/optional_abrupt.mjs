// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [exporter, semantic, fixtures] = process.argv.slice(2);
const moduleFrom = path => import(`data:text/javascript;base64,${readFileSync(path).toString('base64')}`);
const expected = await moduleFrom(join(fixtures, 'optional_abrupt.js'));
const failure = Symbol('injected failure');
const item = {item: true};
const callArg0 = 0x29; // Dynamic ISA callarg0 (one immediate, no arguments).

function checkCleanupEdges(input, output, record) {
  const meta = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
  const {entity} = meta.methods.find(method => method.runtime_name === 'finish');
  const instructions = execFileSync(semantic, [input, String(entity), '--instructions'], {encoding: 'utf8'})
    .trim().split('\n').map(JSON.parse);
  const calls = instructions.filter(row => row.opcode === callArg0);
  assert.equal(calls.length, 2);
  const [inline, exceptional] = calls;
  const handler = inline.exception_edge.handler_pc;
  assert.ok(handler > inline.pc && handler < exceptional.pc);
  assert.ok(instructions.some(row => row.pc >= handler && row.pc < exceptional.pc &&
    row.exception_edge?.explicit_throw && row.exception_edge.handler_pc > row.pc &&
    row.exception_edge.handler_pc <= exceptional.pc));
  assert.equal(exceptional.exception_edge.propagates_to_caller, true);
}

function observe(fn, name, methodKind, values, primitiveClose, failAt) {
  const events = [];
  const event = (...entry) => {
    events.push(entry);
    if (events.length === failAt) throw failure;
  };
  const method = function(value) { event('call', this === target, value === item); };
  Object.defineProperty(method, 'call', {get() { event('call-property'); throw failure; }});
  const target = {get m() { event('method'); return methodKind === 'callable' ? method : methodKind; }};
  const argument = (value) => { event('argument', value === item); return item; };
  const iterable = {
    [Symbol.iterator]() {
      event('iterator');
      let next = 0;
      return {
        next() { event('next'); return {done: next >= values.length, value: values[next++]}; },
        get return() {
          event('get-close');
          return function() { event('close'); return primitiveClose ? 0 : {}; };
        },
      };
    },
  };
  const cleanup = () => event('finally');
  try { return {value: fn(name === 'finish' ? item : iterable, target, argument, cleanup), events}; }
  catch (error) { return {error: error instanceof TypeError ? 'TypeError' : error, events}; }
}

const omitCall = values => {
  for (const value of values) if (value) return value;
  return null;
};
assert.notDeepEqual(observe(omitCall, 'select', 'callable', [item], false, 0),
  observe(expected.select, 'select', 'callable', [item], false, 0));

const dir = mkdtempSync(join(tmpdir(), 'abcd-optional-abrupt-'));
let comparisons = 0;
try {
  for (const opt of [0, 1, 2]) {
    const output = join(dir, `o${opt}`);
    const input = join(fixtures, `optional-abrupt-o${opt}.abc`);
    execFileSync(exporter, [input, output, '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(row => row.planned_source === 'sources/optional_abrupt.mjs');
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    checkCleanupEdges(input, output, record);
    const actual = await moduleFrom(join(output, record.source));
    for (const name of ['select', 'reject', 'finish']) for (const kind of [undefined, null, 0, 'callable']) {
      for (const values of name === 'finish' ? [[]] : [[], [false, item], [item, false]]) {
        for (const primitiveClose of name === 'finish' ? [false] : [false, true]) {
          const ordinary = observe(expected[name], name, kind, values, primitiveClose, 0);
          for (let failAt = 0; failAt <= ordinary.events.length; ++failAt) {
            const oracle = observe(expected[name], name, kind, values, primitiveClose, failAt);
            // An inline cleanup on the ABC return path is in the protected
            // range. If it throws, the handler runs its cleanup copy as well.
            if (name === 'finish' && 'value' in ordinary && failAt === ordinary.events.length)
              oracle.events.push(['finally']);
            assert.deepEqual(observe(actual[name], name, kind, values, primitiveClose, failAt), oracle);
            ++comparisons;
          }
        }
      }
    }
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
console.log(`${comparisons} optional call and completion comparisons passed`);
