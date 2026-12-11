// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import fs from 'node:fs';

const moduleUrl = source => `data:text/javascript;base64,${Buffer.from(source).toString('base64')}`;
const source = fs.readFileSync(process.argv[2], 'utf8');
const original = await import(moduleUrl(source));
const emitted = process.argv[3] && await import(moduleUrl(fs.readFileSync(process.argv[3])));
const detached = await import(moduleUrl(source.replace('return target.open(', 'return (0, target.open)(')));
const delayed = await import(moduleUrl(source.replace(
  'return target.open({ payload: codec.encode({ data: model?.source?.load() }) });',
  'const options = { payload: codec.encode({ data: model?.source?.load() }) }; return target.open(options);')));

async function observe(module, form, state, fault, replacement) {
  const log = [], error = Symbol('thrown'), context = {id: 41};
  let saved = 0, changed = false;
  function event(name) {
    log.push(name);
    if (fault === name) throw error;
  }
  function snapshot(value) {
    if (value === thenable) return 'thenable';
    if (value === context) return 'context';
    if (value && typeof value === 'object')
      return Object.fromEntries(Object.entries(value).map(([key, next]) => [key, snapshot(next)]));
    return value;
  }
  const thenable = { then(resolve) {
    event('resume');
    changed ||= replacement === 'resume';
    resolve(17);
  }};
  const child = {get load() {
    event('get load');
    return function() {
      event('load'); log.push(this === child);
      changed ||= replacement === 'load';
      return thenable;
    };
  }};
  const model = state === 'no model' ? null : {get source() {
    event('source');
    return state === 'no child' ? undefined : child;
  }};
  const codec = {get encode() {
    const id = ++saved;
    event('get encode ' + id);
    const version = changed ? 'changed' : 'saved';
    return function(value, extra) {
      event('encode');
      log.push([this === codec, version, id, arguments.length, snapshot(value), snapshot(extra)]);
      return {id, value};
    };
  }};
  const target = {get open() {
    event('get open');
    const version = changed ? 'changed' : 'saved';
    return function(value) {
      event('open'); log.push([this === target, version]);
      return value;
    };
  }, failure(reason) {
    event('catch'); log.push([this === target, reason === error]);
    return 'caught';
  }};
  try {
    return {log, result: snapshot(await module[form](target, codec, model, context))};
  } catch (thrown) {
    return {log, thrown: thrown === error ? 'fault' : thrown?.name};
  }
}

const witness = ['direct', 'all', '', 'load'];
assert.notDeepEqual(await observe(original, ...witness), await observe(detached, ...witness));
assert.notDeepEqual(await observe(original, ...witness), await observe(delayed, ...witness));
let cases = 0;
for (const form of ['direct', 'suspend', 'deep', 'caught'])
  for (const state of ['all', 'no model', 'no child'])
    for (const fault of ['', 'get open', 'get encode 1', 'get encode 2', 'source',
      'get load', 'load', 'resume', 'encode', 'open'])
      for (const replace of ['', 'load', 'resume']) {
        const args = [form, state, fault, replace];
        const expectation = await observe(original, ...args);
        if (emitted) assert.deepEqual(await observe(emitted, ...args), expectation, args.join(', '));
        cases++;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
