// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-iterator-lexical-exits-'));
const iteration = 'total += visit(item);';
const loop = `for (const item of items) { ${iteration} }`;
const exits = `outer: {
  middle: {
    inner: {
      try {
        total = visit(total);
        if (mode === 0) break outer;
        if (mode === 1) break middle;
        if (mode === 2) break inner;
        total = visit(10);
      } catch (error) {
        total = visit(error);
      }
      total += visit(20);
    }
    total += visit(30);
  }
  total += visit(40);
}`;
const bodies = {
  after: `${loop} ${exits}`,
  before: `${exits} ${loop}`,
  within: `for (const item of items) { ${iteration} ${exits} }`,
  enclosed: `try { ${loop} ${exits} } catch (error) { total += visit(error); }`,
};
const awaitedExits = exits.replace('visit(total)', 'await wait(total)');
const asyncLoop = `for await (const item of items) { ${iteration} }`;
const cases = [
  ...Object.entries(bodies).map(([name, body]) => ({name, body})),
  {name: 'suspended', body: `${loop} ${awaitedExits}`, suspended: true},
  {name: 'async-iterator', body: `${asyncLoop} ${awaitedExits}`, suspended: true, asyncLoop: true},
  {name: 'async-enclosed', body: `try { ${asyncLoop} ${awaitedExits} } catch (error) { total += visit(error); }`,
    suspended: true, asyncLoop: true},
  {name: 'return-after-await',
    body: 'for (const item of items) { if (await wait(item) === mode) return; total += visit(item); }',
    suspended: true},
  {name: 'return-through-catch',
    body: `try {
      for (const item of items) { if (await wait(item) === mode) return; total += visit(item); }
    } catch (error) { total += visit(error); }`,
    suspended: true},
];

async function observe(run, length, mode, failure, closeThrows, asyncIterator) {
  const events = [];
  const marker = new Error('original');
  const closeError = new Error('close');
  const step = event => {
    events.push(event);
    if (event === failure) throw marker;
  };
  const items = {[asyncIterator ? Symbol.asyncIterator : Symbol.iterator]() {
    step('acquire');
    let index = 0;
    const iterator = {
      get next() {
        step('get next');
        return function () {
          assert.equal(this, iterator);
          try {
            step(`next ${index}`);
            const result = index < length ? {value: ++index, done: false} : {done: true};
            return asyncIterator ? Promise.resolve(result) : result;
          } catch (error) {
            if (asyncIterator) return Promise.reject(error);
            throw error;
          }
        };
      },
      return() {
        assert.equal(this, iterator);
        step('close');
        if (asyncIterator) return closeThrows ? Promise.reject(closeError) : Promise.resolve({});
        if (closeThrows) throw closeError;
        return {};
      },
    };
    return iterator;
  }};
  try {
    const result = await run(items, mode, value => {
      step(value === marker ? 'caught' : `visit ${value}`);
      return value === marker ? 91 : value * 2;
    }, async value => {
      step('await');
      return value * 2;
    });
    return {events, result};
  } catch (error) {
    if (error !== marker && error !== closeError) throw error;
    return {events, thrown: error.message};
  }
}

async function checkJoinedPayloads(directory) {
  const observe = (run, values, failure, close) => {
    const events = [];
    const marker = new Error('original failure');
    const closing = new Error('closing failure');
    const payload = {};
    const mark = (event, value) => {
      events.push(event);
      if (event === failure) throw marker;
      return value;
    };
    let i = 0;
    const iterator = {
      next() {
        mark(`next ${i}`);
        if (i === values.length) return {done: true};
        const index = i++;
        const value = values[index];
        return { get value() {
          mark(`value ${index}`);
          return {
            startsWith() { return mark('prefix ' + index, value === 'value'); },
            indexOf() { return mark('separator ' + index, 1); },
            substring() { return {trim() { return mark('trim ' + index, payload); }}; },
            includes() { return mark('ready ' + index, value === 'ready'); },
          };
        }};
      },
      get return() {
        mark('read return');
        if (close === 'getter throws') throw closing;
        if (close === 'absent') return undefined;
        return function () {
          assert.equal(this, iterator);
          mark('call return');
          if (close === 'call throws') throw closing;
          return close === 'primitive' ? 0 : {};
        };
      },
    };
    const items = {[Symbol.iterator]() { return mark('open', iterator); }};
    const explain = error => {
      if (error === marker) return 'original';
      if (error === closing) return 'closing';
      if (error === payload) return 'payload';
      assert.ok(error instanceof TypeError);
      return 'TypeError';
    };
    try {
      const result = run(items, 'label', {
        message() { mark('message'); },
        error(error) { mark('catch'); return explain(error); },
      });
      return {completion: 'return', result: result === payload ? 'payload' : result, events};
    } catch (error) {
      return {completion: 'throw', result: explain(error), events};
    }
  };
  let checks = 0;
  for (const abrupt of ['return', 'throw']) for (const caught of [false, true]) {
    const body = `
      let chosen = ""; let found = false; let ready = false;
      for (const element of input) {
        if (element.startsWith(prefix) && element.indexOf(":") !== -1) {
          found = true;
          chosen = element.substring(element.indexOf(":") + 1).trim();
        } else if (element.includes("OK")) {
          consumer.message(element);
          ready = true;
        }
        if (found && ready) ${abrupt} chosen;
      }
      return "";`;
    const code = `export function run(input, prefix, consumer) {
      ${caught ? "try {" + body + "} catch (error) { return consumer.error(error); }" : body}
    }`;
    const label = `joined-payload-${abrupt}-${caught}`;
    const input = join(directory, label + '.ts');
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const output = join(directory, `${label}-${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const values of [[], ['value'], ['ready', 'value'], ['value', 'ready'], ['none', 'value', 'ready']])
        for (const close of ['object', 'absent', 'getter throws', 'call throws', 'primitive']) {
          const expected = observe(original, values, null, close);
          for (const failure of [null, ...new Set(expected.events.filter(event => event !== 'catch'))]) {
            assert.deepEqual(observe(run, values, failure, close), observe(original, values, failure, close),
              `${label}/${api}/O${level}/${values}/${failure}/${close}`);
            ++checks;
          }
        }
    }
  }
  return checks;
}

try {
  for (const {name, body, suspended, asyncLoop} of cases) {
    const input = join(root, `${name}.js`);
    const code = `export ${suspended ? 'async ' : ''}function run(items, mode, visit, wait) {
      let total = 0; ${body} return total;
    }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      const failures = [undefined, 'acquire', 'get next', 'next 1', 'visit 0', 'visit 1',
        'visit 10', 'visit 20', 'visit 30', 'visit 40'];
      if (suspended) failures.push('await');
      for (const asyncIterator of asyncLoop ? [false, true] : [false])
        for (const length of [0, 1, 3]) for (const mode of [0, 1, 2, 3])
          for (const failure of failures) for (const closeThrows of [false, true])
            assert.deepEqual(await observe(run, length, mode, failure, closeThrows, asyncIterator),
              await observe(original, length, mode, failure, closeThrows, asyncIterator),
              `${label} ${length} ${mode} ${failure} ${closeThrows} ${asyncIterator}`);
    }
  }
  console.log(`${await checkJoinedPayloads(root)} joined close payload behavior comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
