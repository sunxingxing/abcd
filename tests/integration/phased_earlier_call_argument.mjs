// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import fs from 'node:fs';

const moduleUrl = input => `data:text/javascript;base64,${Buffer.from(input).toString('base64')}`;
const source = fs.readFileSync(process.argv[2], 'utf8');
const original = await import(moduleUrl(source));
const emitted = process.argv[3] && await import(moduleUrl(fs.readFileSync(process.argv[3])));
const detached = await import(moduleUrl(source.replace('return o.outer(', 'return (0, o.outer)(')));
const late = await import(moduleUrl(source.replace(
  'return o.outer(convert.transform(input?.model?.id),',
  'const first = convert.transform(input?.model?.id); return o.outer(first,')));

function observe(module, form, state, fault, replace) {
  const log = [], trouble = Symbol('fault');
  const access = (site, result) => {
    log.push(site);
    if (fault === site) throw trouble;
    return result;
  };
  let replaced = false, reads = 0;
  const info = {get id() { return access('info id', 2); }, get name() { return access('name', 3); }};
  const model = {get id() { return access('id', 1); }, get label() { return access('label', 4); },
    get info() { return access('info', state === 'no info' ? null : info); }};
  const input = state === 'no input' ? undefined : {get model() {
    return access('model', state === 'no model' || (state === 'changing' && reads++ === 1) ? null : model);
  }};
  const output = {then(done) { return access('then', [this === output, done('value')]); }};
  const o = {get outer() { return access('outer getter', replaced ? changed : outer); }};
  function outer(...args) {
    access('outer call'); log.push([this === o, args]);
    return form === 'chained' ? output : args;
  }
  function changed() { return access('late outer', 'changed'); }
  const convert = {get transform() {
    return access('inner getter', function (value) {
      access('inner call'); log.push([this === convert, value]); replaced = replace;
      return value === undefined ? 'none' : value * 2;
    });
  }};
  const after = {get make() {
    return access('last getter', function () { log.push(this === after); return access('last call', 9); });
  }, catch(error) { return access('catch', [this === after, error === trouble, error?.name]); }};
  const done = value => access('done', value);
  const value = form === 'captured' ? new module.Captured(o, convert, input, after).run()
      : module[form](o, convert, input, after, done);
  return { log, value };
}

assert.notDeepEqual(observe(original, 'run', 'all', '', true), observe(detached, 'run', 'all', '', true));
assert.notDeepEqual(observe(original, 'run', 'all', '', true), observe(late, 'run', 'all', '', true));
let cases = 0;
for (const form of ['run', 'chained', 'captured'])
  for (const state of ['all', 'no input', 'no model', 'no info', 'changing'])
    for (const fault of ['', 'outer getter', 'inner getter', 'model', 'id', 'info', 'name', 'label',
      'inner call', 'last getter', 'last call', 'outer call', 'then', 'done'])
      for (const replace of [false, true]) {
        const args = [form, state, fault, replace];
        if (emitted) assert.deepEqual(observe(emitted, ...args), observe(original, ...args));
        cases++;
      }
console.log(JSON.stringify({ cases, decompiled: Boolean(emitted) }));
