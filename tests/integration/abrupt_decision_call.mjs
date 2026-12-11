// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=path=>import('data:text/javascript;base64,'+readFileSync(path).toString('base64'));
function model(o,a,b,c,v) {
  const method=o.method;
  let field;
  if(v!==null && v!==undefined)field=v.field;
  const value=Reflect.apply(method,o,[field,0]);
  if(a)return o.after(value);
  const shared=b ? true : !!c;
  if(!shared)return o.second();
  if(!o.choose())return o.first();
  o.shared();
  return o.after(value);
}
function observe(fn) {
  const rows=[];
  for(const a of [false,true])for(const b of [false,true])for(const c of [false,true])
  for(const choose of [false,true])for(const input of [null,undefined,'object'])
  for(let fail=0;fail<18;++fail) {
    const trace=[],fault={};let step=0;
    const touch=event=>{trace.push(event);if(++step===fail)throw fault;};
    const object=new Proxy({}, {get(target,key){
      touch(['get',key]);
      return function(...args){
        touch(['call',key,this===object,args]);
        return key==='choose'?choose:key;
      };
    }});
    const v=input==='object'?{get field(){touch(['field']);return 7;}}:input;
    let result;try{result=['return',fn(object,a,b,c,v)];}
    catch(error){result=['throw',error===fault?'fault':error.name];}
    rows.push([trace,result]);
  }
  return rows;
}
const original=await load(process.argv[2]);
const recovered=process.argv[3]?await load(process.argv[3]):undefined;
const expected=observe(model);
assert.deepEqual(observe(original.attempt),expected);
if(recovered)assert.deepEqual(observe(recovered.attempt),expected);
const mutants=[
 (o,a,b,c,v)=>{const value=o.method(v?.field,0);if(!a){if(b||c){if(o.choose())o.shared();else o.first();}else return o.second();}return o.after(value);},
 (o,a,b,c,v)=>{const field=v?.field;const value=o.method(field,0);if(!a){if(b||c){if(o.choose())o.shared();else return o.first();}else return o.second();}return o.after(value);},
 (o,a,b,c,v)=>{const method=o.method;const value=method(v?.field,0);if(!a){if(b||c){if(o.choose())o.shared();else return o.first();}else return o.second();}return o.after(value);},
];
for(const mutant of mutants)assert.notDeepEqual(observe(mutant),expected);
console.log(JSON.stringify({cases:expected.length,mutants:mutants.length,decompiled:!!recovered}));
