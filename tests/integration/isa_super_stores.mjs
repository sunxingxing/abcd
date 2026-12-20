// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const load=async p=>import('data:text/javascript;base64,'+Buffer.from(await readFile(p)).toString('base64'));
const sources=await Promise.all(process.argv.slice(2,4).map(p=>readFile(p,'utf8')));
let cases=0;
const modules = await Promise.all(process.argv.slice(2,4).map(load));
if (modules[0].f) {
  for (const {f} of modules) {
    for (const fail of [false, true]) {
      const home = f();
      const receiver = {};
      const value = {};
      const marker = new Error('setter');
      const calls = [];
      Object.setPrototypeOf(home, {set value(v) {
        calls.push(this === receiver && v === value);
        if (fail) throw marker;
      }});
      const call = () => home.setValue.call(receiver, value);
      if (fail) assert.throws(call, e => e === marker);
      else assert.equal(call(), undefined);
      assert.deepEqual(calls, [true]);
    }
  }
  console.log(JSON.stringify({cases:2}));
  process.exit(0);
}
for(const fail of [false,true])for(const value of [undefined,null,0,-0,NaN,1n,'x',{}]) {
 const run=async text=>{const {A}=await import('data:text/javascript;base64,'+Buffer.from(text+'\n//'+cases).toString('base64'));const trace=[];const receiver=new A();
  const proto={};Object.defineProperty(proto,'value',{set(v){trace.push(['set',this===receiver?'instance':this===A?'static':'wrong',v]);if(fail)throw Error('setter');},configurable:true});Object.setPrototypeOf(A.prototype,proto);Object.setPrototypeOf(A,proto);
  const results=[];for(const who of [receiver,A])for(const name of ['named','computed'])if(typeof who[name]==='function'){try{results.push(who[name](value));}catch(e){results.push([e.name,e.message]);}}
  return {trace,results};};assert.deepEqual(await run(sources[0]),await run(sources[1]));++cases;
}
const {A: Recovered} = await import('data:text/javascript;base64,' + Buffer.from(sources[1]).toString('base64'));
if (typeof Recovered.prototype.f === 'function') {
  // Ark looks up the current super base at the store. The original JS text
  // runs under a different ordering in Node, so use the pinned order here.
  for (const failure of [undefined, 'rhs', 'setter']) {
    const events = [];
    const receiver = new Recovered();
    const marker = new Error('original failure');
    const previous = {set value(_) { events.push('previous setter'); }};
    const following = {set value(value) {
      events.push(['following setter', this === receiver, value]);
      if (failure === 'setter') throw marker;
    }};
    Object.setPrototypeOf(Recovered.prototype, previous);
    let caught;
    try {
      receiver.f(() => {
        events.push('rhs');
        Object.setPrototypeOf(Recovered.prototype, following);
        if (failure === 'rhs') throw marker;
        return 31;
      });
    } catch (error) { caught = error; }
    assert.equal(caught, failure ? marker : undefined);
    assert.deepEqual(events, failure === 'rhs' ? ['rhs'] : ['rhs', ['following setter', true, 31]]);
    ++cases;
  }
}
console.log(JSON.stringify({cases}));
