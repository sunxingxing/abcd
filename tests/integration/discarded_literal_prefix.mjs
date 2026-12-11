// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import fs from 'node:fs';

const moduleUrl = source => `data:text/javascript;base64,${Buffer.from(source).toString('base64')}`;
const dependency = moduleUrl('export let flags; export function install(value) { flags = value; }');
const {install} = await import(dependency);
const compile = source => {
  assert.match(source, /["']\.\/deps["']/);
  return import(moduleUrl(source.replace(/(["'])\.\/deps\1/, JSON.stringify(dependency))));
};
const source = fs.readFileSync(process.argv[2], 'utf8');
const original = await compile(source);
const emitted = process.argv[3] && await compile(fs.readFileSync(process.argv[3], 'utf8'));
const omitted = await compile(source.replace('(flags.visible, 1472511)', '1472511'));
const delayed = await compile(source.replace(
  'return o.send({ staticValue: 1, enabled: (flags.visible, 1472511) });',
  'const value = { staticValue: 1, enabled: (flags.visible, 1472511) }; return o.send(value);'));

function observe(module, form, fault, replace, truth) {
  const log = [], error = Symbol('fault');
  const value = {value: 'same object'};
  let changed = false;
  function event(name, result) {
    log.push(name);
    if (fault === name) throw error;
    return result;
  }
  const flags = {
    get visible() { changed ||= replace; return event('visible', truth); },
    get count() { return event('count', 42); },
    get run() {
      return event('get run', function () {
        log.push(this === flags);
        changed ||= replace;
        return event('run', -1);
      });
    }
  };
  install(flags);
  const receiver = {get send() { return event('get send', changed ? wrong : send); }};
  const later = () => event('later', 37);
  function send(...args) {
    log.push([this === receiver, args[0].first === value, args[1]?.second === value]);
    return event('send', args);
  }
  function wrong() { return event('changed send', []); }
  try {
    return {log, returned: module[form](receiver, value, later)};
  } catch (thrown) {
    return {log, thrown: thrown === error ? 'original fault' : thrown?.name};
  }
}

assert.notDeepEqual(observe(original, 'read', '', true, true), observe(omitted, 'read', '', true, true));
assert.notDeepEqual(observe(original, 'read', '', true, true), observe(delayed, 'read', '', true, true));
let cases = 0;
for (const form of ['read', 'call', 'two', 'same'])
  for (const fault of ['', 'get send', 'visible', 'count', 'get run', 'run', 'later', 'send'])
    for (const replace of [false, true])
      for (const truth of [false, true]) {
        const args = [form, fault, replace, truth];
        if (emitted) assert.deepEqual(observe(emitted, ...args), observe(original, ...args), args.join(', '));
        cases++;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
