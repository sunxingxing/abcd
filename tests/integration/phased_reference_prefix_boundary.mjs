// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const first = 'const response = await api.execute("Delete", owner.devices[i]?.id());';
const second = 'log.info("reply:" + owner.devices[i]?.name() + ":" + response?.code);';
const third = 'await api.client().notify(owner.devices[i]?.network());';
const eagerOptional = 'log.info(owner.choose(i), "prefix:" + owner.optional?.(i) + ":suffix");';
const loop = body => `for (let i = 0; i < owner.devices.length; ++i) {
  try { ${body} } catch (error) { log.error(error); }
}`;
const guarded = body => `try { ${body} } catch (error) { log.error(error); }`;
const run = body => `export async function run(owner, api, log, i) { ${body} }`;
const fixtures = {
  'only-call': 'export async function run(owner, api, i) { return await api.execute("Delete", owner.devices[i]?.id()); }',
  'one-loop': `export async function run(owner, api, log) { ${loop(first + 'log.info(response);')} }`,
  'two-loop': `export async function run(owner, api, log) { ${loop(first + second)} }`,
  'three-loop': `export async function run(owner, api, log) { ${loop(first + second + third)} }`,
  independent: run(guarded(first + second + third)),
  'optional-callee-eager': run(guarded(eagerOptional)),
  'nested-predicate': run(guarded(`const response = await api.execute("Delete",
    (owner.choose(i) ? owner.left : owner.right)?.id()); ${second}`)),
  'saved-later': run(guarded(`let id;
    const response = await api.execute("Delete", (id = owner.devices[i]?.id()));
    log.info("reply:" + (id ? response?.code : "missing"));`)),
  'saved-nested': run(guarded(`const response = await api.execute("Delete",
    owner.devices[i]?.id() || owner.choose(i)); ${second}`)),
  class: `export class C { async run(api, log) {
    ${loop(first + second + third).replaceAll('owner.devices', 'this.devices')}
  } }`,
};
const optimized = new Set(['nested-predicate', 'saved-later', 'saved-nested']);
const load = source => import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'));

async function observe(form, module, count, missing, answer, failureAt, mutate) {
  const events = [];
  const fault = {}, rejection = {};
  const note = (...event) => {
    events.push(event);
    if (events.length === failureAt) throw fault;
  };
  const classify = value => value === fault ? 'fault' : value === rejection ? 'rejection' :
      value instanceof Error ? value.name : value === reply ? 'reply' : value;
  const reply = {get code() { note('read:code'); return 42; }};
  let replaced = false, logReplaced = false;
  const makeDevice = ordinal => ({
    get id() {
      note('read:id', ordinal);
      return function () { note('id', ordinal, this === devices[ordinal]); return ordinal + 1; };
    },
    get name() {
      note('read:name', ordinal);
      return function () { note('name', ordinal, this === devices[ordinal]); return 'name' + ordinal; };
    },
    get network() {
      note('read:network', ordinal);
      return function () { note('network', ordinal, this === devices[ordinal]); return ordinal; };
    },
  });
  const devices = Array.from({length: count}, (_, index) => index === missing ? null : makeDevice(index));
  const list = new Proxy(devices, {get(target, key, receiver) {
    note('get:list', key);
    if (mutate && key !== 'length') {
      replaced = true;
      logReplaced = true;
    }
    return Reflect.get(target, key, receiver);
  }});
  const deviceOwner = {
    get devices() { note('get:devices'); return list; },
    get choose() {
      note('read:choose');
      return function(index) {
        note('choose', this === deviceOwner, index);
        return index === 0;
      };
    },
    get optional() {
      note('read:optional');
      logReplaced = true;
      if (answer === 'null') return undefined;
      if (answer === 'reject') return 1;
      return function(index) {
        note('optional', this === deviceOwner, index);
        return {
          [Symbol.toPrimitive](hint) { note('optional:primitive', hint); return 'value'; },
        };
      };
    },
    get left() { note('get:left'); return devices[0]; },
    get right() { note('get:right'); return devices[1]; },
  };
  const client = {get notify() {
    note('read:notify');
    return function(network) { note('notify', this === client, network); return 0; };
  }};
  const api = {
    get execute() {
      note('read:execute', replaced);
      const variant = replaced;
      return function (command, id) {
        note('execute', variant, this === api, command, id);
        return {get then() {
          note('read:then');
          return (resolve, reject) => {
            note('settle');
            if (answer === 'reject') reject(rejection);
            else resolve(answer === 'null' ? null : reply);
          };
        }};
      };
    },
    get client() {
      note('read:client');
      return function() { note('client', this === api); return client; };
    },
  };
  const log = {
    get info() {
      note('read:info', logReplaced);
      const variant = logReplaced;
      return function(...args) { note('info', variant, this === log, ...args.map(classify)); };
    },
    get error() {
      note('read:error');
      return function(...args) { note('error', this === log, ...args.map(classify)); };
    },
  };
  let call = module.run;
  const index = count === 2 ? 1 : 0;
  let args = form === 'only-call' ? [deviceOwner, api, index] : [deviceOwner, api, log, index];
  if (form === 'class') {
    const instance = new module.C();
    const descriptor = Object.getOwnPropertyDescriptor(deviceOwner, 'devices');
    Object.defineProperty(instance, 'devices', descriptor);
    call = instance.run.bind(instance);
    args = [api, log];
  }
  try {
    const value = await call(...args);
    return {value: classify(value), events};
  } catch (error) { return {error: classify(error), events}; }
}

const scratch = mkdtempSync(join(buildDirectory, 'abcd-phased-reference-prefix-'));
try {
  let comparisons = 0, sources = 0;
  for (const [form, source] of Object.entries(fixtures)) {
    const input = join(scratch, form + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const api of [18, 24]) for (const level of optimized.has(form) ? [1, 2] : [0, 1, 2]) {
      const output = join(scratch, `${form}-API${api}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
      const recoverable = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      assert.equal(recoverable.length, 1, output);
      const [record] = recoverable;
      assert.equal(record.source_status, 0, `${output} ${JSON.stringify(record.source_failure)}`);
      assert.equal(record.source_complete, true, output);
      const recovered = await import(pathToFileURL(join(output, record.source)));
      ++sources;
      for (const length of [0, 1, 2]) for (const missing of [-1, 0, 1])
        for (const answer of ['reply', 'null', 'reject']) for (const mutate of [false, true]) {
          const reference = await observe(form, original, length, missing, answer, 0, mutate);
          for (let fault = 0; fault <= reference.events.length; ++fault) {
            assert.deepEqual(await observe(form, recovered, length, missing, answer, fault, mutate),
              await observe(form, original, length, missing, answer, fault, mutate),
              `${output}/${length}/${missing}/${answer}/${fault}/${mutate}`);
            ++comparisons;
          }
        }
    }
  }
  const catchSource = `export function run(receiver, initial) {
    let snapshot = initial;
    try { return receiver.method(snapshot = true); }
    catch { return snapshot; }
  }`;
  const catchInput = join(scratch, 'catch-snapshot.js');
  writeFileSync(catchInput, catchSource);
  const observeCatch = (run, failure) => {
    const initial = {};
    const result = {};
    const trace = [];
    const receiver = {
      get method() {
        trace.push('get');
        if (failure === 'get') throw initial;
        return function(value) {
          trace.push(['call', this === receiver, value]);
          if (failure === 'call') throw initial;
          return result;
        };
      },
    };
    const value = run(receiver, initial);
    return {trace, original: value === initial, updated: value === true, returned: value === result};
  };
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const output = join(scratch, `catch-snapshot-API${api}-O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}.abc`, catchInput]);
    execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, 0, output);
    const {run} = await import(pathToFileURL(join(output, record.source)));
    const {run: original} = await load(catchSource);
    assert.equal(observeCatch(run, 'get').original, true, output);
    assert.equal(observeCatch(run, 'call').updated, true, output);
    for (const failure of ['none', 'get', 'call']) {
      assert.deepEqual(observeCatch(run, failure), observeCatch(original, failure), `${output}/${failure}`);
      ++comparisons;
    }
    ++sources;
  }
  const originalSource = fixtures['two-loop'];
  const hoisted = originalSource.replace(first,
    'const device = owner.devices[i]; const response = await api.execute("Delete", device?.id());');
  assert.notEqual(hoisted, originalSource);
  const trace = module => observe('two-loop', module, 1, -1, 'reply', 0, true);
  assert.notDeepEqual(await trace(await load(hoisted)), await trace(await load(originalSource)));
  const originalOptional = fixtures['optional-callee-eager'];
  const reorderedOptional = originalOptional.replace(eagerOptional,
    'const value = owner.optional?.(i); log.info(owner.choose(i), "prefix:" + value + ":suffix");');
  assert.notEqual(reorderedOptional, originalOptional);
  const optional = module => observe('optional-callee-eager', module, 1, -1, 'reply', 0, false);
  assert.notDeepEqual(await optional(await load(reorderedOptional)), await optional(await load(originalOptional)));
  console.log(JSON.stringify({sources, comparisons, detectedMutations: 2}));
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
