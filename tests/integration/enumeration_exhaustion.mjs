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

const directory = mkdtempSync(join(tmpdir(), 'abcd-enumeration-exhaustion-'));
try {
  const source = join(directory, 'oracle.mjs');
  copyFileSync(fixture, source);
  const expected = await import(pathToFileURL(source));
  let comparisons = 0;
  for (const level of [0, 2]) {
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
  }
  console.log(`${comparisons} enumeration exhaustion trace comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
