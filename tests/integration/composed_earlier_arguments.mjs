// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-composed-earlier-'));
const args = "'tag', '' + (item.id ?? -fallback) + '', item.extra ?? ('' + item + ''), {limit: 8}";
const source = `
export function captured(logger, item, action, report, fallback) {
  return function () {
    for (const row of [item]) {
      logger.info(row.first ?? fallback, action(String(row.id ?? row.extra)), row.tail ?? fallback);
    }
  };
}
export function capturedKey(logger, item, action, report, fallback) {
  return function () {
    for (const row of [item]) {
      const read = () => row.first;
      logger.info(read() ?? fallback, action(String(row.id ?? row.extra)), row.tail ?? fallback);
    }
  };
}
export function prior(logger, item, action, report, fallback) {
  try { action(); } catch (error) { report(error); }
  return logger.info(${args});
}
export function inside(logger, item, action, report, fallback) {
  try { return logger.info(${args}); } catch (error) { return report(error); }
}
export function handler(logger, item, action, report, fallback) {
  try { return action(); } catch (error) { return logger.info(${args}); }
}
export function several(logger, item, action, report, fallback) {
  try {
    return logger.info('tag', '' + (item.id ?? -fallback) + '', '' + (item.more ?? -fallback) + '',
      item.extra ?? String(item), item.tail ?? fallback);
  } catch (error) { return report(error); }
}
export function computed(logger, item, action, report, fallback, key) {
  try {
    return logger[key()]('tag', '' + (item.ok ? item.id : -fallback) + '', item.extra ?? String(item));
  } catch (error) { return report(error); }
}
export async function resumed(logger, item, action, report, fallback) {
  try {
    return logger.info('tag', '' + ((await item.id) ?? -fallback) + '', item.extra ?? String(item));
  } catch (error) { return report(error); }
}
export function nested(logger, item, action, report, fallback, key) {
  try {
    const start = Date.now();
    const response = item.prepare();
    return logger.info(item.first, item.context,
      'id ' + (response.id ?? 0) + ': ' + (response.more ?? '') + '',
      undefined, response.id?.toString(), key());
  } catch (error) { return report(error); }
}
export async function nestedResumed(logger, item, action, report, fallback, key) {
  try {
    const start = Date.now();
    const response = await item.prepare();
    return logger.info(item.first, item.context,
      'id ' + (response.id ?? 0) + ': ' + (response.more ?? '') + '',
      undefined, response.id?.toString(), key());
  } catch (error) { return report(error); }
}`;

const optional = `
export async function nestedResumedOptional(logger, item, action, report, fallback, key) {
  try {
    const start = Date.now();
    const response = await item.prepare();
    return logger.info(item.first, item.context,
      'id ' + (response.id ?? 0) + ': ' + (response?.more ?? '') + '',
      undefined, response.id?.toString(), key());
  } catch (error) { return report(error); }
}
export function nestedChain(logger, item, action, report, fallback, key) {
  try {
    const response = item.prepare();
    return logger.info(item.first, item.context,
      'id ' + (response.id ?? 0) + ': ' + (response.more ?? '') + response.context +
      (response.extra ?? 'extra') + response.context + (response.tail ?? 'tail') + '',
      undefined, response.id?.toString(), key());
  } catch (error) { return report(error); }
}`;

// A retained subexpression is evaluated first, although its use is on the
// right of another selection. Moving it to that use reverses the getters and
// which fault reaches catch. This lowering needs a retained save.
const reversed = `
export function f(tracker, input, effects, terminal) {
  try {
    let saved;
    const response = input.prepare();
    return tracker.dot(effects.first, input.context,
      (saved = 'first' + (response.code ?? 0) + ': ',
       (response.other ?? 'other') + saved + (response.message ?? '') + ''),
      undefined, response.code?.toString(), terminal());
  } catch (error) { return effects.catch(error); }
}`;

async function observe(run, form, present, failure, actionFails) {
  const events = [];
  const marker = Error('injected');
  const event = (name, result) => {
    events.push(name);
    if (name === failure) throw marker;
    return result;
  };
  const logger = {get info() {
    return event('callee', function (...values) {
      assert.equal(this, logger);
      return event('call', values.map(value => value === fallback ? 'fallback identity' : value));
    });
  }};
  const coercible = {
    [Symbol.toPrimitive](hint) { return event('id convert ' + hint, 'chosen'); },
    get toString() {
      return event('toString read', function () {
        assert.equal(this, coercible);
        return event('toString call', 'converted');
      });
    },
  };
  const fallback = { [Symbol.toPrimitive](hint) { return event('fallback convert ' + hint, 17); } };
  const item = {
    get ok() { return event('test', present); },
    get id() {
      Object.defineProperty(logger, 'info', {configurable: true, value() { assert.fail('callee read again'); }});
      const value = event('id', present ? coercible : null);
      return form === 'resumed' ? Promise.resolve().then(() => event('resume', value)) : value;
    },
    get extra() { return event('extra', present ? 'extra value' : undefined); },
    get more() { return event('more', present ? 0 : null); },
    get tail() { return event('tail', present ? false : undefined); },
    get first() { return event('first', 'first value'); },
    get context() { return event('context', 'context value'); },
    prepare() {
      event('prepare');
      return form.startsWith('nestedResumed') ? Promise.resolve().then(() => event('resume', item)) : item;
    },
    [Symbol.toPrimitive](hint) { return event('item convert ' + hint, 'item'); },
  };
  function action(input) {
    if (form.startsWith('captured')) { assert.equal(this, undefined); event('argument ' + input); }
    if (actionFails) { events.push('action'); throw marker; }
    return event('action', 'direct result');
  }
  function report(error) {
    assert.equal(error, marker);
    return event('catch', 'caught');
  }
  function key() {
    if (form.startsWith('nested')) return event('key', 'trailing result');
    return event('key', { [Symbol.toPrimitive](hint) { return event('key convert ' + hint, 'info'); } });
  }
  try {
    if (form.startsWith('captured')) return {value: run(logger, item, action, report, fallback)(), events};
    return {value: await run(logger, item, action, report, fallback, key), events};
  } catch (error) {
    assert.equal(error, marker);
    return {thrown: true, events};
  }
}

try {
  const input = join(directory, 'input.js');
  for (const level of [0, 1, 2]) {
    const out = join(directory, 'O' + level);
    const reference = out + '-reference.mjs';
    const original = level === 2 ? source + optional : source;
    writeFileSync(input, original);
    writeFileSync(reference, original);
    const expected = await import(pathToFileURL(reference));
    const abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = await import(pathToFileURL(emitted));
    let cases = 0;
    const faults = [undefined, 'callee', 'id', 'extra', 'more', 'tail', 'resume', 'test',
      'key', 'key convert string', 'fallback convert number', 'id convert default',
      'item convert default', 'item convert string', 'call', 'first', 'context',
      'prepare', 'toString read', 'toString call'];
    for (const form of Object.keys(expected)) {
      for (const present of [false, true]) for (const actionFails of [false, true]) {
        for (const fault of faults) {
          assert.deepEqual(await observe(actual[form], form, present, fault, actionFails),
            await observe(expected[form], form, present, fault, actionFails),
            `O${level}/${form}/${present}/${fault}/${actionFails}`);
          ++cases;
        }
      }
    }
    console.log(`O${level}: ${cases} argument-order comparisons`);
  }
  writeFileSync(input, reversed);
  for (const optimization of [1, 2]) {
    const out = join(directory, 'reversed' + '-O' + optimization);
    const abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${optimization}`, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_status, 3);
    assert.equal(record.source, undefined);
    assert.deepEqual(record.source_failure.causes[0], {domain: 'abcd::source::EvaluationError', value: 6});
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
