// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const inner = 'o.inner(seed, x ? p.a : p.b)';
const earlier = `o.mid(${inner}, p.c)`;
const variants = {
  caught: `o.outer(${earlier}, y ? p.d : p.e)`,
  computed: 'o[p.outer](o[p.mid](o[p.inner](seed, x ? p.a : p.b), p.c), y ? p.d : p.e)',
  differentReceiver: 'o.outer(p.mid(p.inner(seed, x ? p.a : p.b), p.c), y ? p.d : p.e)',
  twoAncestors: `o.outer(o.wrap(${earlier}, p.f), y ? p.d : p.e)`,
  siblings: `o.outer(x ? p.a : p.b, o.mid(o.inner(seed, y ? p.d : p.e), p.c), z ? p.f : p.g)`,
  shortCircuit: 'o.outer(o.mid(o.inner(seed, p.a && p.b), p.c), p.d || p.e)',
  independentEffect: `o.outer(o.mid(p.before(), ${inner}), y ? p.d : p.e)`,
  awaited: `o.outer(o.mid(${inner}, await p.c), y ? p.d : p.e)`,
};
const cases = Object.fromEntries(Object.entries(variants).map(([name, expression]) => [name,
  `export ${name === 'awaited' ? 'async ' : ''}function run(o, p, seed, x, y, z) {
    try { return ${expression}; } catch (error) { return error; }
  }`]));
const savedCalls = {
  changingSnapshot: `export function run(o, p, seed, x, y) {
    let state = 0;
    try {
      return o.outer(o.mid(o.inner(seed, x ? (state = 1, p.a) : p.b), (state = 2, p.c)), y ? p.d : p.e);
    } catch (error) { return [state, error]; }
  }`,
};

const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const classSource = finalizer => `
export class Driver {
  async run(data) {
    let state;
    try {
      if (data.skip) return;
      this.start(data.id);
      const id = await this.accept(data.id, String(data?.options?.["layout"]));
      if (!id) return;
      await this.finish(data.id, id);
      const report = () => this.report(data.id, id);
      report();
      try {
        state = await this.next(id);
        await this.finish(id, state?.value?.name ?? "");
      } catch (error) { this.caught(state, error); }
      ${finalizer ? `try { await this.finish(data.id, String(data?.options?.["path"])); }
        finally { this.report(state, id); }` : ''}
      return id;
    } catch (error) { return this.caught(state, error); }
  }
}
`;

async function observeClass(Driver, present, replace, fault) {
  const trace = [];
  const interruption = new Error('original throw');
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw interruption;
    return value;
  };
  const driver = new Driver();
  const options = {
    get layout() { return event('layout', 12); },
    get path() { return event('path', 'example'); },
  };
  let reads = 0;
  const data = {
    get id() {
      if (++reads === 2 && replace)
        Object.defineProperty(driver, 'accept', { value: () => event('replacement accept') });
      return event(`id ${reads}`, 42);
    },
    get options() {
      if (replace)
        Object.defineProperty(globalThis, 'String', { value: () => event('replacement String', 'replacement') });
      return event('options', present ? options : null);
    },
  };
  const string = Object.getOwnPropertyDescriptor(globalThis, 'String');
  const state = { get value() { return event('state value', { get name() { return event('state name', 'saved'); } }); } };
  Object.assign(driver, {
    start() { event('start'); },
    finish(first, second) { trace.push(['finish', first, second]); return event('finish'); },
    report(first, second) { event(first === state ? 'final report' : 'report'); },
    next() { return event('next', state); },
    caught(saved, error) {
      assert.equal(error, interruption);
      trace.push(saved === state ? 'caught saved' : 'caught empty');
      return 'caught';
    },
  });
  Object.defineProperty(driver, 'accept', { configurable: true, get() {
    return event('get accept', function(id, value) {
      assert.equal(this, driver);
      trace.push(['accept arguments', id, value]);
      return event('accept', value);
    });
  } });
  Object.defineProperty(globalThis, 'String', { configurable: true, get() {
    return event('get String', value => event('call String', string.value(value)));
  } });
  try {
    return { trace, result: await driver.run(data) };
  } finally {
    Object.defineProperty(globalThis, 'String', string);
  }
}

async function compareClassCases(scratch) {
  let comparisons = 0;
  for (const finalizer of [false, true]) {
    const source = classSource(finalizer);
    const original = (await asModule(source)).Driver;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `class-${Number(finalizer)}-api${api}-O${level}`;
      const input = join(scratch, `${label}.js`);
      const out = join(scratch, label);
      writeFileSync(input, source);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = (await asModule(readFileSync(join(out, record.source)))).Driver;
      for (const present of [false, true]) for (const replace of [false, true]) {
        for (const fault of [undefined, 'get accept', 'id 2', 'get String', 'options', 'layout',
          'call String', 'accept', 'finish', 'state value', 'state name']) {
          assert.deepEqual(await observeClass(recovered, present, replace, fault),
            await observeClass(original, present, replace, fault), `${label} ${present} ${replace} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function observe(run, mask, options = {}) {
  const trace = [];
  const interruption = new Error('original throw');
  const outer = {}, input = {};
  const methods = ['outer', 'wrap', 'mid', 'inner'];
  const step = (event, result) => {
    trace.push(event);
    if (event === options.fault) throw interruption;
    return result;
  };
  // A selected argument can replace any already fetched method. Receiver
  // identity and the old callee remain observable throughout the nesting.
  const replacement = (...args) => step('replacement call', args);
  for (const [label, object] of [['receiver', outer], ['input', input]]) {
    for (const name of methods) Object.defineProperty(object, name, {configurable: true, get() {
      const site = `${label} ${name}`;
      return step(`get ${site}`, options.noncallable === name ? 0 : function (...args) {
        trace.push(this === object ? `receiver ${site}` : `wrong receiver ${site}`);
        return step(`call ${site}`, [site, ...args]);
      });
    }});
  }
  Object.defineProperty(input, 'before', {get() {
    return step('get before', function () {
      assert.equal(this, input);
      return step('call before', -1);
    });
  }});
  // Computed references use a separate object for key lookup, so key access,
  // key conversion and method access each remain independently observable.
  const properties = Object.create(input);
  for (const name of ['outer', 'mid', 'inner']) Object.defineProperty(properties, name, {get() {
    return step(`key ${name}`, {[Symbol.toPrimitive]() { return step(`coerce ${name}`, name); }});
  }});
  const source = options.computed ? properties : input;
  for (const [index, name] of [...'abcdefg'].entries()) Object.defineProperty(source, name, {get() {
    if (options.replace && (name === 'a' || name === 'b')) {
      for (const [object, method] of [[outer, 'outer'], [outer, 'mid'], [input, 'mid'], [outer, 'inner']])
        Object.defineProperty(object, method, {value: replacement});
    }
    if (name === 'c' && options.awaited) return step('get c', {get then() {
      return step('read then', (resolve, reject) => {
        trace.push('resume then');
        if (options.fault === 'resume then') reject(interruption);
        else resolve(3);
      });
    }});
    return step(`get ${name}`, index || (mask & 2));
  }});
  const result = await run(outer, source, 10, Boolean(mask & 1), Boolean(mask & 2), Boolean(mask & 4));
  // The engine supplies different messages for direct calls and Reflect.apply.
  if (Array.isArray(result) && result[1] instanceof TypeError) return {trace, result: [result[0], 'TypeError']};
  if (Array.isArray(result) && result[1] === interruption) return {trace, result: [result[0], 'original throw']};
  return {trace, result: result === interruption ? 'original throw' : result instanceof TypeError ? 'TypeError' : result};
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-phased-ancestor-call-'));
let comparisons = 0;
try {
  for (const [name, source] of Object.entries({...cases, ...savedCalls})) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    const original = (await asModule(source)).run;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${name}-api${api}-O${level}`;
      const out = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_status, name in savedCalls ? 5 : 0, label);
      const emitted = readFileSync(join(out, record.source ?? record.approximate_source), 'utf8');
      if (name in savedCalls) assert.match(emitted, /Reflect\.apply/);
      const recovered = (await asModule(emitted)).run;
      const settings = {computed: name === 'computed', awaited: name === 'awaited'};
      for (let mask = 0; mask < 8; ++mask) for (const replace of [false, true]) {
        const options = {...settings, replace};
        const expected = await observe(original, mask, options);
        assert.deepEqual(await observe(recovered, mask, options), expected, label);
        ++comparisons;
        for (const fault of expected.trace.filter(event => !event.startsWith('receiver '))) {
          assert.deepEqual(await observe(recovered, mask, {...options, fault}),
            await observe(original, mask, {...options, fault}), `${label} ${fault}`);
          ++comparisons;
        }
        for (const noncallable of ['outer', 'mid', 'inner']) {
          assert.deepEqual(await observe(recovered, mask, {...options, noncallable}),
            await observe(original, mask, {...options, noncallable}), `${label} ${noncallable}`);
          ++comparisons;
        }
      }
    }
  }
  const original = (await asModule(cases.caught)).run;
  const detached = (await asModule(cases.caught.replace('return o.outer(', 'return (0, o.outer)('))).run;
  const delayed = (await asModule(cases.caught.replace(`return o.outer(${earlier},`,
    `const first = ${earlier}; return o.outer(first,`))).run;
  const expected = await observe(original, 1, {replace: true});
  assert.notDeepEqual(await observe(detached, 1, {replace: true}), expected);
  assert.notDeepEqual(await observe(delayed, 1, {replace: true}), expected);
  const snapshot = (await asModule(savedCalls.changingSnapshot)).run;
  assert.deepEqual((await observe(snapshot, 1, {fault: 'get a'})).result, [1, 'original throw']);
  assert.deepEqual((await observe(snapshot, 1, {fault: 'get c'})).result, [2, 'original throw']);
  console.log(`${await compareClassCases(scratch)} phased earlier argument class comparisons`);
  console.log(`${comparisons} phased ancestor call comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
