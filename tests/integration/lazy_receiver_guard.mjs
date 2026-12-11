// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import fs from 'node:fs';

const moduleUrl = input => `data:text/javascript;base64,${Buffer.from(input).toString('base64')}`;
const source = fs.readFileSync(process.argv[2], 'utf8');
const original = await import(moduleUrl(source));
const emitted = process.argv[3] && await import(moduleUrl(fs.readFileSync(process.argv[3])));
const eager = await import(moduleUrl(source.replace(
  "if (mode === 'a' && this.config?.model.hasData)",
  "const data = this.config?.model.hasData; if (mode === 'a' && data)")));

function observe({Derived}, mode, next, turn, config, fault) {
  const log = [], error = Symbol('error');
  const access = (name, result) => {
    log.push(name);
    if (fault === name) throw error;
    return result;
  };
  const model = config === 'missing model' ? undefined : { get hasData() {
    return access('data', config === 'data');
  } };
  const data = {
    get model() { return access('model', model); },
    get hide() { return access('hide', config === 'hidden'); },
    get yes() { return access('yes', 7); },
    get no() { return access('no', 9); }
  };
  const subject = new Derived(data);
  Object.defineProperty(subject, 'config', { get() {
    return access('config', config === 'null' ? null : config === 'missing' ? undefined : data);
  } });
  const input = {
    get mode() { return access('mode', mode); },
    get turn() { return access('turn', turn); },
    get next() { return access('next', next); }
  };
  try { return { log, value: subject.run.call({}, input) }; }
  catch (failure) { return { log, error: failure === error ? 'getter error' : failure.name }; }
}

assert.notDeepEqual(observe(original, 'b', 'a', false, 'data', ''),
  observe(eager, 'b', 'a', false, 'data', ''));
let cases = 0;
for (const mode of ['a', 'b', null, undefined]) for (const next of ['a', 'b', null, undefined])
  for (const turn of [false, true]) for (const config of ['data', 'hidden', 'empty', 'null', 'missing', 'missing model'])
    for (const fault of ['', 'mode', 'turn', 'next', 'config', 'model', 'data', 'hide', 'yes', 'no']) {
      const args = [mode, next, turn, config, fault];
      if (emitted) assert.deepEqual(observe(emitted, ...args), observe(original, ...args));
      cases++;
    }
console.log(JSON.stringify({ cases, decompiled: Boolean(emitted) }));
