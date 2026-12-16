// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const prefix = 'const out = []; let count = 0;';
const loop = `for (const key of values) {
  if (!key) break;
  if (out.length) out.push('-' + key); else out.push(key);
  ++count;
}`;
const suffix = `if (count > 0) out.push('end'); return out.join('');`;
const variants = {
  ordinary: loop + suffix,
  breakWithUpdate: loop.replace('if (!key) break;', 'if (!key) { ++count; break; }') + suffix,
  multipleExits: loop.replace('if (!key) break;',
    `if (!key) break; if (key === 'stop') { ++count; break; } if (key === 'leave') break;`) + suffix,
  bypass: `if (enabled) { ${loop} } ${suffix}`,
  earlyReturn: loop.replace('if (!key) break;', `if (!key) break; if (key === 'return') return key;`) + suffix,
  selectResult: loop + `return count > 0 ? out.join('') : count;`,
  switchExit: 'scan: ' + loop.replace('if (!key) break;', `switch (key) {
    case 'stop': ++count; break scan;
    case 'leave': break scan;
  }`) + suffix,
};
const programs = Object.fromEntries(Object.entries(variants).map(([name, block]) =>
  [name, `export function select(values, enabled) { ${prefix} ${block} }`]));
programs.arrow = `export const select = values => { ${prefix} ${loop} ${suffix} };`;
programs.callback = `export function select(values, invoke) {
  return invoke(() => { ${prefix} ${loop} ${suffix} });
}`;
programs.spreadCall = `export function select(values, finish) {
  const out = [];
  for (const key of values) out.push('-' + key);
  return finish(3, ...out);
}`;
programs.spreadMethod = `export function select(values, finish) {
  const out = new Array();
  for (var key of values) out.push('-' + key);
  try { return finish.accept(...out); } catch (error) { return error.name; }
}`;
programs.scalarExhaustion = `export function select(values) {
  let completed;
  exit: {
    for (const key of values) {
      if (!key || key === 'stop') { completed = false; break exit; }
    }
    completed = true;
  }
  return completed;
}`;
const checkedExhaustion = (tail) => `
const owner = { accept(value, finish) { return finish(this === owner, value); } };
export function select(values, finish) {
  let fallback = 1;
  for (const key of values) {
    if (key === 'return' || typeof key === 'object') {
      const value = +key;
      return value >= 1 ? value : fallback;
    }
  }
  return ${tail};
}`;
programs.checkedExhaustion = checkedExhaustion('owner.accept(fallback, finish)');
programs.checkedExhaustionPredicate = checkedExhaustion('!owner.accept(fallback, finish)');

// O2 stages the outgoing value on the close path. The outer loop's
// captured counter also has a protected lexical exit.
for (const [name, second] of [['outerSingle', ''], ['outerMultiple',
  "if (h.skip(x)) { found = 3; break scan; }"], ['outerLocal',
  "if (h.skip(x)) { found = 3; break; }"]]) {
  programs[name] = `export function select(rows, h) {
    let found = -1;
    scan: for (let i = 0; i < rows.length; ++i) {
      h.save(() => i);
      for (const x of rows[i]) {
        if (h.stop(x)) { found = i; break scan; }
        ${second}
      }
    }
    return found;
  }`;
}

function observe(select, keys, outcome, enabled, name) {
  const events = [];
  const bodyError = new Error('body');
  const closeError = new Error('close');
  const item = {toString() {
    events.push('convert');
    throw bodyError;
  }};
  const values = {[Symbol.iterator]() {
    events.push('iterate');
    let at = 0;
    const iterator = {get next() {
      events.push('get next');
      return function () {
        assert.equal(this, iterator);
        events.push(['next', at]);
        if (at === keys.length) return {done: true};
        const key = keys[at++];
        return {done: false, value: key === 'bodyError' ? item : key};
      };
    }};
    if (outcome !== 'missing') Object.defineProperty(iterator, 'return', {get() {
      events.push('get return');
      if (outcome === 'getter throws') throw closeError;
      if (outcome === 'null') return null;
      return function () {
        assert.equal(this, iterator);
        events.push('call return');
        if (outcome === 'call throws') throw closeError;
        return outcome === 'primitive' ? 1 : {};
      };
    }});
    return iterator;
  }};
  try {
    const finish = function (...args) {
      events.push(['finish', this === finish, this === undefined, args]);
      if (outcome === 'finish throws') throw bodyError;
      return args;
    };
    finish.accept = finish;
    if (name.startsWith('outer')) {
      const saved = [];
      const result = select([[], values, []], {
        save(read) { saved.push(read); },
        stop(x) { return x === 'stop'; },
        skip(x) { return x === 'leave'; },
      });
      return {result, counters: saved.map(read => read()), events};
    }
    let argument = enabled;
    if (name === 'callback') argument = callback => callback();
    if (name === 'spreadCall' || name === 'spreadMethod' || name.startsWith('checkedExhaustion')) argument = finish;
    return {result: select(values, argument), events};
  } catch (error) {
    return {thrown: error === bodyError ? 'body' : error === closeError ? 'close' : error.name, events};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-iterator-exit-copies-'));
let cases = 0;
try {
  for (const [name, source] of Object.entries(programs)) {
    const input = join(scratch, name + '.js');
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const out = join(scratch, `${name}-api${api}-O${level}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/api${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).select;
      for (const keys of [[], ['a', 'b'], [''], ['a', ''], ['a', 'stop'], ['a', 'leave'],
        ['a', 'return'], ['a', 'bodyError'], ['bodyError', '']])
        for (const outcome of ['object', 'missing', 'null', 'primitive', 'getter throws', 'call throws',
          ...(name.startsWith('checkedExhaustion') ? ['finish throws'] : [])])
          for (const enabled of (name === 'bypass' ? [true, false] : [true])) {
            assert.deepEqual(observe(actual, keys, outcome, enabled, name), observe(expected, keys, outcome, enabled, name),
              `${name}/api${api}/O${level}/${JSON.stringify(keys)}/${outcome}/${enabled}`);
            cases++;
          }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${cases} O0/O2 iterator exit behavior comparisons`);
