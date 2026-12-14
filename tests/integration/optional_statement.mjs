// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
const rows=execFileSync(process.argv[2],['--source'],{encoding:'utf8',maxBuffer:8*1024*1024})
  .trim().split('\n').map(line=>JSON.parse(line));
assert.equal(rows.length,160);
function observe(fn,row,kind,middle,point,failure) {
  const trace=[], marker={}, objects=[{}, {}, {}];let sources=0;
  const event=(...parts)=>{trace.push(parts);if(trace.length===point) throw failure;};
  const last=row.computed ? row.chained ? 2 : 1 : row.chained ? 1 : 0;
  const leaf=function(value) {
    assert.equal(this,row.value ? undefined : objects[last]);assert.equal(value,marker);
    event('call');if(row.assigned) return marker;return {get then(){assert.fail('discarded call result must not be assimilated');}};
  };
  for(let i=0;i<=last;++i) Object.defineProperty(objects[i],'field',{get() {
    assert.equal(this,objects[i]);event('get',i);
    Object.defineProperty(this,'field',{get(){assert.fail('callee producer replayed');}});
    return i===0 && middle!=='object' ? middle : i<last ? objects[i+1] : leaf;
  },configurable:true});
  const value=kind==='object' ? row.value ? leaf : objects[0] : kind;
  const key=Object.assign(function() {assert.equal(this,undefined);event('argument');return marker;},
    {[Symbol.toPrimitive](hint){assert.equal(hint,'string');event('key');return 'field';}});
  const source=()=>{assert.equal(++sources,1);event('source');return value;};
  try {const result=fn(value,key,source);
    assert.equal(result,row.assigned && trace.some(e=>e[0]==='call') ? marker : undefined);
    return {trace,sources,outcome:result===marker ? 'result' : 'void'};}
  catch(error) {
    if(error instanceof assert.AssertionError) throw error;
    if(Object.is(error,failure)) return {trace,sources,outcome:'raw'};
    assert.equal(error.name,'TypeError');return {trace,sources,outcome:'TypeError'};
  }
}
let cases=0,mutations=0;
for(const row of rows) {
  const actual=Function(`"use strict";return (${row.source});`)();
  const callee=row.value ? 'value' : `value.field${row.chained ? '.field' : ''}${row.computed ? '[key]' : ''}`;
  const reference=Function(`"use strict";return function(value,key,source,result) {
    ${row.formed ? 'value=source();' : ''}
    if(value!==null && value!==undefined) ${row.assigned ? 'result = ' : ''}${callee}(key());
    ${row.assigned ? 'else result=undefined; return result;' : ''}
  };`)();
  assert.equal((row.source.match(/\?\./g)??[]).length,1);assert.doesNotMatch(row.source,/\bif\s*\(/);
  for(const kind of [undefined,null,false,0,-0,NaN,'',1n,Symbol('value'),'object'])
    for(const middle of ['object',undefined,null,false]) {
      const baseline=observe(reference,row,kind,middle,0,{});
      for(let point=0;point<=baseline.trace.length;++point) for(const failure of [undefined,null,0,Symbol('fault'),{}]) {
        const observed=observe(actual,row,kind,middle,point,failure);
        assert.deepEqual(observed,observe(reference,row,kind,middle,point,failure));
        if(point) assert.equal(observed.outcome,'raw');++cases;
      }
    }
  if(row.guards===1 && !row.formed && !row.computed && row.chained && !row.reverse && !row.assigned) {
    for(const changed of [row.source.replace('value?.field.field','value?.field?.field'),
      row.source.replace('value?.field.field','(value?.field).field')]) {
      assert.notEqual(changed,row.source);const mutant=Function(`"use strict";return (${changed});`)();
      const nil=changed.includes('field?.') ? 'object' : null;
      assert.notDeepEqual(observe(mutant,row,nil,null,0,{}),observe(reference,row,nil,null,0,{}));++mutations;
    }
  }
}
assert.equal(mutations,2);console.log(JSON.stringify({fixtures:rows.length,cases,mutations}));

const splitSource = execFileSync(process.argv[2], ['--guarded-completion-source'], {encoding: 'utf8'});
const withCompletion = Function(`"use strict"; return (${splitSource});`)();
for (const method of [undefined, null, 0, 'callable']) for (const returned of [undefined, null, false, 42]) {
  for (const fault of ['', 'lookup', 'call']) {
    const observe = run => {
      const trace = [];
      const marker = {};
      const step = name => { trace.push(name); if (name === fault) throw marker; };
      const receiver = {get field() {
        step('lookup');
        return method === 'callable' ? function (arg) {
          assert.equal(this, receiver);
          assert.equal(arg, 'key');
          step('call');
          return returned;
        } : method;
      }};
      try { return {trace, result: run(receiver, 'key', 7)}; }
      catch (error) {
        if (error instanceof assert.AssertionError) throw error;
        return {trace, error: error === marker ? 'marker' : error.name};
      }
    };
    const expected = (receiver, key) => {
      const callee = receiver.field;
      if (callee === undefined || callee === null) return 1;
      Reflect.apply(callee, receiver, [key]);
      return 2;
    };
    assert.deepEqual(observe(withCompletion), observe(expected));
  }
}
