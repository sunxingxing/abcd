// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const methods = ['nested', 'nestedEnumeration', 'tail', 'iterator'];
const inputs = [[], [null], [[]], [['first', 'second']], [[], null, ['first', 'second'], ['third']]];
const modes = ['normal', 'skip', 'break', 'visit throws', 'acquisition throws'];

function observe(fn, input, mode) {
  const events = [];
  const marker = new RangeError('marker');
  const groups = input.map((values, index) => {
    if (values === null) return null;
    const items = [...values];
    items[Symbol.iterator] = function () {
      events.push(['iterator', index]);
      if (mode === 'acquisition throws') throw marker;
      let i = 0;
      return {
        next() {
          events.push(['next', index, i]);
          return i === values.length ? {done: true} : {value: values[i++]};
        },
        return() {
          events.push(['close', index]);
          return {};
        },
      };
    };
    return new Proxy(items, {
      ownKeys(target) {
        events.push(['ownKeys', index]);
        if (mode === 'acquisition throws') throw marker;
        return Reflect.ownKeys(target);
      },
    });
  });
  try {
    const value = fn(groups, key => {
      events.push(['visit', key]);
      if (key !== '0' && key !== 'first') return;
      if (mode === 'visit throws') throw marker;
      return mode;
    });
    events.push(['return', value]);
  } catch (error) {
    events.push(['throw', error.name, error === marker]);
  }
  return events;
}

function observeEarlySuccess(fn, keys, matching, skip, failure) {
  const events = [];
  const marker = new RangeError('marker');
  const event = name => {
    events.push(name);
    if (name === failure) throw marker;
  };
  const target = Object.assign(Object.create({ count: true }), Object.fromEntries(keys.map(key => [key, true])));
  const input = new Proxy(target, {
    ownKeys(target) { event('acquire'); return Reflect.ownKeys(target); },
    getOwnPropertyDescriptor(target, key) { event(`key ${key}`); return Reflect.getOwnPropertyDescriptor(target, key); },
  });
  const options = {
    get text() { event('text'); return matching === 'text'; },
    get cdata() { event('cdata'); return matching === 'cdata'; },
    get instruction() { event('instruction'); return matching === 'instruction'; },
  };
  try { events.push(['return', fn(input, options, skip)]); }
  catch (error) { events.push(['throw', error.name, error === marker]); }
  return events;
}

function observeKeyArgument(fn, keys, format, failure) {
  const events = [];
  const marker = new RangeError('marker');
  const event = (name, ...args) => {
    events.push([name, ...args]);
    if (name === failure) throw marker;
  };
  const target = Object.fromEntries(keys.map(key => [key, key.toUpperCase()]));
  const input = new Proxy(target, {
    ownKeys(target) { event('acquire'); return Reflect.ownKeys(target); },
    get(target, key) { event('value', key); return Reflect.get(target, key); },
  });
  let revision = 0;
  const output = {get push() {
    const observed = revision;
    event('getter', observed);
    return function(value) { event('call', value, this === output, observed); };
  }};
  const options = new Proxy({ get format() {
    event('format getter');
    return function(value, key, original, destination) {
      event('format', key, this === options, original === input, destination === output);
      return value.toLowerCase();
    };
  }}, {has(target, key) { event('has', key); ++revision; return format; }});
  const prefix = { [Symbol.toPrimitive]() { event('coerce'); return '='; } };
  const method = { [Symbol.toPrimitive]() { event('key'); return 'push'; } };
  try { const result = fn(output, options, input, prefix, method); event('return', result === marker); }
  catch (error) { events.push(['throw', error.name, error === marker]); }
  return events;
}

function observeExitCopy(fn, keys, stopAt, failure) {
  const events = [];
  const initial = {}, matched = {}, marker = new RangeError('marker');
  const event = name => { events.push(name); if (name === failure) throw marker; };
  const target = Object.fromEntries(keys);
  const input = new Proxy(target, {
    ownKeys(target) { event('acquire'); return Reflect.ownKeys(target); },
    get(target, key) { event('get ' + key); return Reflect.get(target, key); },
  });
  try {
    const result = fn(input, initial, key => { event('alternate ' + key); return matched; },
      key => { event('stop ' + key); return key === stopAt; });
    events.push(['return', result === initial ? 'initial' : result === matched ? 'matched' : result]);
  } catch (error) { events.push(['throw', error.name, error === marker]); }
  return events;
}

function observeCloseTransfer(fn, input, selectAt, close, grouped) {
  const events = [];
  const marker = new RangeError('close');
  const body = new TypeError('body');
  const iterable = (values, id) => ({
    [Symbol.iterator]() {
      events.push(['iterator', id]);
      let i = 0;
      const iterator = {
        next() {
          events.push(['next', id, i]);
          return i === values.length ? {done: true} : {value: values[i++], done: false};
        },
      };
      if (close !== 'missing') Object.defineProperty(iterator, 'return', {get() {
        events.push(['return getter', id]);
        if (close === 'getter throws') throw marker;
        if (close === 'null') return null;
        return function () {
          events.push(['return call', id, this === iterator]);
          if (close === 'call throws') throw marker;
          return close === 'primitive' ? 1 : {};
        };
      }});
      return iterator;
    },
  });
  const values = grouped ? input.map(iterable) : iterable(input.flat(), 0);
  let turns = 0, selections = 0;
  try {
    const value = fn(values, 8, last => {
      events.push(['ready', last]);
      return turns++ < (Array.isArray(selectAt) ? 8 : 3);
    }, value => {
      events.push(['select', value]);
      if (selectAt === 'throws') throw body;
      if (Array.isArray(selectAt)) return selectAt[selections++ % selectAt.length];
      return ++selections === selectAt || selectAt === 'always';
    }, last => events.push(['visit', last]));
    events.push(['return', value]);
  } catch (error) {
    events.push(['throw', error.name, error === marker, error === body]);
  }
  return events;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-enumeration-exhaustion-'));
try {
  const source = join(directory, 'oracle.mjs');
  copyFileSync(fixture, source);
  const expected = await import(pathToFileURL(source));
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const abc = join(directory, `O${level}.abc`);
    const output = join(directory, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--output', abc, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)));
    for (const method of methods) for (const input of inputs) for (const mode of modes) {
      assert.deepEqual(observe(actual[method], input, mode), observe(expected[method], input, mode),
        `O${level} ${method} ${JSON.stringify(input)} ${mode}`);
      ++comparisons;
    }
    for (const keys of [[], ['text'], ['cdata', 'instruction'], ['raw', 'text'], ['miss', 'text', 'cdata', 'instruction']]) {
      for (const matching of [undefined, 'text', 'cdata', 'instruction']) for (const skip of [false, true]) {
        for (const failure of [undefined, 'acquire', 'key text', 'text', 'cdata', 'instruction']) {
          const args = [keys, matching, skip, failure];
          assert.deepEqual(observeEarlySuccess(actual.earlySuccess, ...args), observeEarlySuccess(expected.earlySuccess, ...args),
            `O${level} earlySuccess ${keys} ${matching} ${skip} ${failure}`);
          ++comparisons;
        }
      }
    }
    for (const name of ['assignNamed', 'assignComputed']) for (const keys of [[], ['a'], ['a', 'b']]) {
      for (const format of [false, true]) for (const failure of [undefined, 'acquire', 'value', 'key', 'getter', 'has', 'format getter', 'format', 'coerce', 'call']) {
        const args = [keys, format, failure];
        assert.deepEqual(observeKeyArgument(actual[name], ...args), observeKeyArgument(expected[name], ...args),
          `O${level} ${name} ${keys} ${format} ${failure}`);
        ++comparisons;
      }
    }
    const keyCases = [[], [['a', false]], [['a', true]], [['a', false], ['b', true]], [['a', false], ['b', false]]];
    for (const name of ['lastOrMatch', 'lastOrFirst']) for (const keys of keyCases) {
      for (const stopAt of [undefined, 'a']) for (const failure of [undefined, 'acquire', 'get a', 'get b', 'alternate a', 'alternate b', 'stop a']) {
        const args = [keys, stopAt, failure];
        assert.deepEqual(observeExitCopy(actual[name], ...args), observeExitCopy(expected[name], ...args),
          `O${level} ${name} ${keys} ${stopAt} ${failure}`);
        ++comparisons;
      }
    }
    for (const [name, grouped, decisions] of [
      ['continueWithCarriedValue', true, [0, 1, 2, 'always', 'throws']],
      ['continueWithParallelCopies', false, [0, 1, 2, 'always', 'throws']],
      ['continueWithSharedDestination', false, [[1, 2, 3], [0, 3, 0, 2], [0], 'throws']],
    ]) {
      for (const input of [[], [[]], [[2, 8], [3]], [[2], [], [3, 4]]]) {
        for (const selectAt of decisions) {
          for (const close of ['object', 'missing', 'null', 'getter throws', 'call throws', 'primitive']) {
            const args = [input, selectAt, close, grouped];
            assert.deepEqual(observeCloseTransfer(actual[name], ...args), observeCloseTransfer(expected[name], ...args),
              `O${level} ${name} ${JSON.stringify(input)} ${selectAt} ${close}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} enumeration exhaustion trace comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
