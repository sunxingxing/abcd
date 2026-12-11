// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const [source, emitted] = process.argv.slice(2);
let serial = 0;
const load = text => import('data:text/javascript;base64,' + Buffer.from(text + `\n// ${serial++}`).toString('base64'));
async function observe(text) {
  const {View, Base} = await load(text), out = [];
  const first = new View(7), second = new View(31);
  for (const obj of [first, second]) {
    const fn = obj.callback();
    out.push(fn.call({id: 900}, 3));
    out.push(obj.nested()().call({id: 800}, 4));
    out.push(await obj.asynchronous().call({id: 700}, 5));
    out.push(obj.setter().call({id: 600}, obj.id + 1), obj.id);
    out.push(obj.log.slice());
  }
  const borrowed = View.prototype.callback.call(second);
  out.push(borrowed(2));
  first.value = x => -1000 - x;
  out.push(first.callback()(8));
  const saved = first.callback(), nested = first.nested()();
  const changed = {
    value(x) { this.log.push(['changed', this.id, x]); return this.id * x; },
    get label() { return this.id * 10; }
  };
  Object.setPrototypeOf(View.prototype, changed);
  out.push(saved(6), nested(2));
  const guarded = first.guarded();
  changed.value = function () { throw new Error('from-super-' + this.id); };
  out.push(guarded(9));
  Object.setPrototypeOf(View.prototype, null);
  try { saved(1); } catch (e) { out.push(e.constructor.name); }
  Object.setPrototypeOf(View.prototype, Base.prototype);
  out.push(saved(10), first.log.slice(), second.log.slice());
  return JSON.stringify(out);
}
const original = await observe(readFileSync(source, 'utf8'));
if (emitted) assert.equal(await observe(readFileSync(emitted, 'utf8')), original);
let killed = 0;
for (const replacement of [
  'super.value.call({id: 999, log: []}, x)',
  'Base.prototype.value.call(this, x)',
  'this.value(x)'
]) {
  const mutant = readFileSync(source, 'utf8').replaceAll('super.value(x)', replacement);
  let observation;
  try { observation = await observe(mutant); } catch (error) { observation = error.constructor.name; }
  assert.notEqual(observation, original); ++killed;
}
console.log(JSON.stringify({cases: JSON.parse(original).length, mutants: killed, decompiled: !!emitted}));
