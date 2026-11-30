import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {execFileSync} from 'node:child_process';
const treeMode=process.argv[2]==='--tree';
const load=path=>import('data:text/javascript;base64,'+Buffer.from(readFileSync(path,'utf8')).toString('base64'));
let pairs;
if(treeMode) {
  const rows=execFileSync(process.argv[3],['--source'],{encoding:'utf8',maxBuffer:8*1024*1024}).trim().split('\n').map(JSON.parse);
  assert.equal(rows.length,34);
  const reference=function(object,argument,tick) {
    while(tick()) {const callee=object.m;if(callee!==null && callee!==undefined)Reflect.apply(callee,object,[argument()]);}
  };
  const referenceCopies=function(object,argument,tick) {
    let state;
    while(tick()) {
      const callee=object.m;
      if(callee!==null && callee!==undefined)Reflect.apply(callee,object,[argument()]);
      state=24;
    }
    return state;
  };
  pairs=rows.map((r,i)=>({name:`tree${i}`,copyTail:r.copyTail,
    original:r.copyTail ? referenceCopies : reference,emitted:Function(`"use strict";return (${r.source});`)()}));
} else {
  const [original,emitted]=await Promise.all(process.argv.slice(2).map(load));
  assert.deepEqual(Object.keys(emitted),Object.keys(original));
  pairs=Object.keys(original).map(name=>({name,original:original[name],emitted:emitted[name]}));
}
async function observe(fn,name,kind,input,point,fault,copyTail) {
  const trace=[];let iteration=0,reads=0,expected;
  const event=(...e)=>{trace.push(e);if(trace.length===point)throw fault;};
  const token={get then(){event('then');return undefined;}};
  const argument=function(){assert.equal(this,undefined);event('argument');expected=input==='token' ? token : input;return expected;};
  const tick=()=>{assert.ok(++iteration<=4,'loop failed to advance');reads=0;event('tick',iteration);return iteration<=3;};
  const object={get active(){return tick();},get inner(){event('inner');return true;},
    get stop(){event('stop');return iteration===2;},get key(){event('key');return 'm';},
    end(){assert.equal(this,object);event('end');},
    get f(){event('get-transform');return function(value){assert.equal(this,object);assert.equal(value,expected);event('transform');expected={iteration};return expected;};},
    get m(){assert.equal(++reads,1,'callee was replayed');event('get-method');return kind==='callable' || kind==='mixed' && iteration===2 ? method : kind==='mixed' ? iteration===1 ? null : undefined : kind;}};
  const method=function(value){assert.equal(this,object);assert.equal(name==='constructed' ? value.value : value,expected);event('call');};
  Object.defineProperty(method,'call',{get(){assert.fail('mutable .call lookup');}});
  try {
    const result=await fn(object,argument,tick);assert.equal(result,copyTail ? 24 : undefined);return {trace,result};
  } catch(error) {
    if(error instanceof assert.AssertionError)throw error;
    if(Object.is(error,fault))return {trace,error:'injected'};
    assert.equal(error.name,'TypeError');return {trace,error:'TypeError'};
  }
}
let cases=0;
for(const {name,original,emitted,copyTail} of pairs)
  for(const kind of ['callable','mixed',null,undefined,false,0])for(const input of ['token',null,undefined,false,0,NaN,'']) {
    const baseline=await observe(original,name,kind,input,0,{},copyTail);
    for(let point=0;point<=baseline.trace.length;++point)for(const fault of [undefined,null,0,Symbol('fault'),{}]) {
      assert.deepEqual(await observe(emitted,name,kind,input,point,fault,copyTail),await observe(original,name,kind,input,point,fault,copyTail),`${name}/${String(kind)}/${String(input)}/${point}`);
      ++cases;
    }
  }
console.log(JSON.stringify({functions:pairs.length,cases}));
