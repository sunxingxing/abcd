// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-array-suspension-'));
const asyncBodies = {
  returned: 'return [...await receiver.items(), 0];',
  arguments: 'return receiver.emit([before(), ...await receiver.items(), await receiver.last(), after()]);',
  caught: 'try { return receiver.emit([...await receiver.items()]); } catch (error) { return receiver.report(error); }',
  elements: 'try { return [before(), await receiver.items(), after(), ...receiver.remaining()]; } catch (error) { return receiver.report(error); }',
};

function setup(length, fault) {
  const events = [];
  const marker = new RangeError('sentinel');
  const payload = {};
  function event(name, value) {
    events.push(name);
    if (fault === name) throw marker;
    return value;
  }
  const iterable = {get [Symbol.iterator]() {
    return event('get iterator', function () {
      events.push(['iterator receiver', this === iterable]);
      let at = 0;
      return {next() {
        event('next');
        return at++ < length ? {get value() { return event('value', payload); }} : {done: true};
      }};
    });
  }};
  const item = {get then() { return event('get then', function (resolve, reject) {
    events.push(['then receiver', this === item]);
    if (fault === 'reject') reject(marker);
    else resolve(fault === 'non iterable' ? null : iterable);
  }); }};
  const describe = value => {
    if (value === marker) return 'sentinel identity';
    if (value === payload) return 'payload identity';
    if (value === iterable) return 'iterable identity';
    if (value === item) return 'thenable identity';
    if (value instanceof Error) return value.name;
    return Array.isArray(value) ? value.map(describe) : value;
  };
  const receiver = {
    get emit() {
      return event('get emit', function (value) {
        events.push(['emit receiver', this === receiver]);
        return event('emit call', value);
      });
    },
    get items() {
      return event('get items', function () {
        events.push(['items receiver', this === receiver]);
        Object.defineProperty(receiver, 'emit', {value() { return event('replacement'); }});
        return event('items call', item);
      });
    },
    last() { return event('last', Promise.resolve(payload)); },
    remaining() { return event('remaining', iterable); },
    report(error) { events.push(['report', this === receiver, describe(error)]); return error; },
  };
  return {events, receiver, iterable, marker, describe,
    before: () => event('before', 1), after: () => event('after', payload)};
}

async function asyncTrace(make, length, fault) {
  const state = setup(length, fault);
  const pending = make(state.receiver, state.before, state.after);
  state.events.push('promise returned');
  try { state.events.push(['return', state.describe(await pending)]); }
  catch (error) { state.events.push(['throw', state.describe(error)]); }
  return state.events;
}

function generatorTrace(make, length, resume) {
  const state = setup(length);
  const iterator = make(state.receiver);
  const first = iterator.next();
  state.events.push(['yield', first.done, state.describe(first.value)]);
  try {
    const result = resume === 'throw' ? iterator.throw(state.marker) :
      resume === 'return' ? iterator.return(state.marker) : iterator.next(state.iterable);
    state.events.push(['return', result.done, state.describe(result.value)]);
  } catch (error) { state.events.push(['throw', state.describe(error)]); }
  return state.events;
}

try {
  let cases = 0;
  const fixtures = Object.entries(asyncBodies).map(([name, body]) =>
    ({name, source: `export async function make(receiver, before, after) { ${body} }`, levels: [0, 1, 2]}));
  fixtures.push({name: 'yielded', source: 'export function* make(receiver) { return [...(yield receiver.items()), 0]; }',
    levels: [0, 1], generator: true});
  for (const {name, source, levels, generator} of fixtures) {
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).make;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const optimization of levels) {
      const label = `${name}/API${api}/O${optimization}`;
      const output = join(root, `${name}-API${api}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).make;
      for (const length of [0, 2]) {
        if (generator) {
          for (const resume of ['next', 'throw', 'return']) {
            assert.deepEqual(generatorTrace(actual, length, resume), generatorTrace(expected, length, resume), label + '/' + resume);
            cases++;
          }
        } else {
          for (const fault of [null, 'get emit', 'before', 'get items', 'items call', 'get then', 'reject',
              'non iterable', 'get iterator', 'next', 'value', 'last', 'remaining', 'after', 'emit call']) {
            assert.deepEqual(await asyncTrace(actual, length, fault), await asyncTrace(expected, length, fault), label + '/' + fault);
            cases++;
          }
        }
      }
    }
  }
  console.log(JSON.stringify({cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
