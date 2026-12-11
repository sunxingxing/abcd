// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=path=>import('data:text/javascript;base64,'+readFileSync(path).toString('base64'));
function model(kind,o,a,b) {
  try {
    const shared=a ? true : !!b;
    if(shared)o.shared();
    else if(kind==='attempt') {
      const first=o.choose();
      return first ? o.first() : o.second();
    } else {
      for(;;){if(!o.more())break;o.tick();}
      return o.second();
    }
  } catch(error) {o.caught(error);}
  return o.after();
}
function observe(fn) {
  const rows=[];
  for(const a of [false,true])for(const b of [false,true])for(const choose of [false,true])
  for(const loops of [0,1,3])for(let fail=0;fail<22;++fail) {
    const trace=[],fault={};let step=0,left=loops;
    const touch=event=>{trace.push(event);if(++step===fail)throw fault;};
    const object=new Proxy({}, {get(target,key){
      touch(['get',key]);
      return function(...args){
        touch(['call',key,this===object,args.map(value=>value===fault?'fault':value)]);
        if(key==='choose')return choose;
        if(key==='more')return left-->0;
        return key;
      };
    }});
    let result;try{result=['return',fn(object,a,b)];}catch(error){result=['throw',error===fault?'fault':error.name];}
    rows.push([trace,result]);
  }
  return rows;
}
const original=await load(process.argv[2]);const recovered=process.argv[3]?await load(process.argv[3]):undefined;
for(const kind of ['attempt','loop']) {
 const expected=observe((o,a,b)=>model(kind,o,a,b));
 assert.deepEqual(observe(original[kind]),expected,`original ${kind}`);
 if(recovered)assert.deepEqual(observe(recovered[kind]),expected,`recovered ${kind}`);
}
const expected=observe((o,a,b)=>model('attempt',o,a,b));
const mutants=[
 (o,a,b)=>{try{if(a||b)o.shared();return o.choose()?o.first():o.second();}catch(e){o.caught(e);}return o.after();},
 (o,a,b)=>{try{if(a||b)return o.shared();return o.choose()?o.first():o.second();}catch(e){o.caught(e);}return o.after();},
];
for(const mutant of mutants)assert.notDeepEqual(observe(mutant),expected);
console.log(JSON.stringify({cases:2*expected.length,mutants:mutants.length,decompiled:!!recovered}));
