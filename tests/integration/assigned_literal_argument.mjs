// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import fs from 'node:fs';

const moduleUrl = input => `data:text/javascript;base64,${Buffer.from(input).toString('base64')}`;
const source = fs.readFileSync(process.argv[2], 'utf8');
const original = await import(moduleUrl(source));
const emitted = process.argv[3] && await import(moduleUrl(fs.readFileSync(process.argv[3])));
const detached = await import(moduleUrl(source.replace('return o.send(1,', 'return (0, o.send)(1,')));
const lateGetter = await import(moduleUrl(source.replace(
  'return o.send(1, storage.payload = { value: read() }, later());',
  'const payload = storage.payload = { value: read() }; return o.send(1, payload, later());')));

function observe(module, form, fault, replace, invalidStore) {
  const log = [], error = Symbol('fault');
  let payload, target, changed = false;
  function event(name, value) {
    log.push(name);
    if (fault === name) throw error;
    return value;
  }
  function send(first, value, last) {
    event('call');
    log.push(['argument', this === target, value === payload, first, last]);
    if (Array.isArray(value)) return value.slice();
    if (form === 'captured') return [value.value, value.method(), value.arrow()];
    return value.value;
  }
  function getSend() {
    return event('get method', changed ? () => event('changed method', 0) : send);
  }
  const receiver = {get send() { return getSend(); }};
  target = receiver;
  function Client(flag) {
    event('construct');
    log.push(['new target', new.target === Client, flag]);
    target = this;
  }
  Object.defineProperty(Client.prototype, 'send', {get: getSend});
  const storage = {};
  Object.defineProperty(storage, 'payload', {
    set: invalidStore ? undefined : value => {
      event('store');
      payload = value;
      changed ||= replace;
    },
    get() { return event('get payload', -1); }
  });
  const read = () => event('value', 17);
  const later = () => event('later', 29);
  const key = () => event('key', {
    [Symbol.toPrimitive](hint) {
      log.push(['key hint', hint]);
      return event('key conversion', 'payload');
    }
  });
  const items = {
    [Symbol.iterator]() {
      event('iterator');
      let cursor = 0;
      return {next() {
        event('next');
        return {done: cursor > 1, value: cursor++};
      }};
    }
  };
  const describe = value => value === error ? 'caught fault' : value instanceof Error ? value.name : value;
  try {
    const result = form === 'captured' ? module.captured(Client, storage, read, later)(3)
        : form === 'computed' ? module.computed(receiver, storage, key, read, later)
        : form === 'array' ? module.array(receiver, storage, read, items, later)
        : module.plain(receiver, storage, read, later);
    return {log, result: describe(result)};
  } catch (thrown) {
    return {log, thrown: describe(thrown)};
  }
}

assert.notDeepEqual(observe(original, 'plain', '', true, false), observe(detached, 'plain', '', true, false));
assert.notDeepEqual(observe(original, 'plain', '', true, false), observe(lateGetter, 'plain', '', true, false));
let cases = 0;
for (const form of ['plain', 'captured', 'computed', 'array'])
  for (const fault of ['', 'construct', 'get method', 'key', 'key conversion', 'value', 'iterator', 'next',
    'store', 'later', 'call'])
    for (const replace of [false, true])
      for (const invalidStore of [false, true]) {
        const args = [form, fault, replace, invalidStore];
        if (emitted) assert.deepEqual(observe(emitted, ...args), observe(original, ...args), args.join(', '));
        cases++;
      }
console.log(JSON.stringify({cases, decompiled: Boolean(emitted)}));
