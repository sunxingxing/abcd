// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + Buffer.from(readFileSync(path)).toString('base64'));
const [original, emitted] = await Promise.all(process.argv.slice(2).map(load));
assert.deepEqual(Object.keys(original), Object.keys(emitted));
function run(module, form, kind, at, fault, mutation = 0) {
  const trace = []; let count = 0, changed = false;
  const event = (...args) => { trace.push(args); if (++count === at) throw fault; };
  const result = {}, datum = {}, method = {}, url = {};
  const initial = () => { event('get data'); return datum; };
  const config = kind === 'object' ? {get data() {return initial();}} :
    kind === 'proxy' ? new Proxy({}, {get(target, key) {event('proxy', String(key)); return datum;}}) : kind;
  let fallbackReceiver;
  const prior = Object.getOwnPropertyDescriptor(Object.prototype, 'data');
  if (!config) Object.defineProperty(Object.prototype, 'data', {configurable:true, get() {
    event('fallback data'); fallbackReceiver = this; return datum;
  }});
  const receiver = {get request() {
    event('get request', changed);
    if (changed) return function() {event('changed request'); return null;};
    return function(value) {
      assert.equal(this, receiver);
      assert.equal(value.method, method); assert.equal(value.url, url);
      assert.equal(value.data, !config || kind === 'object' || kind === 'proxy' ? datum : undefined);
      event('request'); return result;
    };
  }};
  const merge = (left, right) => {
    event('merge'); changed = true;
    assert.equal(typeof left, typeof (config || {}));
    if (config) assert.equal(left, config);
    else assert.notEqual(left, fallbackReceiver);
    return right;
  };
  try {
    let value;
    if (mutation) {
      // These valid JavaScript alternatives lose either the early getter or
      // the original member Reference receiver; the oracle must distinguish.
      const saved = mutation === 2 ? receiver.request : null;
      const args = merge(config || {}, {method, url, data:(config || {}).data});
      if (mutation === 1) value = receiver.request(args);
      else value = saved(args);
    } else value = form === 'invoke' ? module.invoke(receiver, merge, method, url, config) :
      module.factory(merge, method).call(receiver, url, config);
    return {trace, value: value === result ? 'result' : value};
  } catch (error) {
    if (error instanceof assert.AssertionError) throw error;
    return {trace, error: Object.is(error, fault) ? 'fault' : error.constructor.name};
  } finally {
    if (!config) {if (prior) Object.defineProperty(Object.prototype, 'data', prior); else delete Object.prototype.data;}
  }
}
let cases = 0;
for (const form of ['invoke','factory'])
for (const kind of [undefined,null,false,true,0,1,'','x',2n,Symbol('config'),'object','proxy'])
for (let at=0;at<12;++at)
for (const fault of [undefined,null,false,0,Symbol('fault'),{}]) {
  assert.deepEqual(run(emitted,form,kind,at,fault),run(original,form,kind,at,fault),`${form}/${String(kind)}/${at}`);
  ++cases;
}
assert.notDeepEqual(run(original,'invoke','object',0,{},1),run(original,'invoke','object',0,{}));
assert.throws(() => run(original,'invoke','object',0,{},2), assert.AssertionError);
console.log(JSON.stringify({cases,mutations:2}));
