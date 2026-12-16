// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {verifyDispatch} from './dispatch_oracle.mjs';

const kinds={PRINT:1,RESET:2,PREVIEW:3,PUBLISH:4,COPY:5,LOAD:6,SAVE:7};
const editorNames=['open','reset','preview','copy','publish','load','save','print'];
const fields=['choice','offset','count','pages'];
const failNames=[...fields,...editorNames,'warn','info'];
function observe(bind) {
  const results=[];
  for(let kind=0;kind<=8;kind++) for(const address of [-1,0]) for(const count of [0,1])
  for(const data of [[],[4]]) for(const changing of [false,true])
  for(const fail of ['',...failNames.flatMap(n=>['get:'+n,'call:'+n])]) {
    const trace=[],state={},tool={},editor={},history={};let choiceReads=0;
    const access=(name,value)=>{trace.push('get:'+name);if(fail==='get:'+name)throw new TypeError(name);return value;};
    const method=(owner,name,value)=>Object.defineProperty(owner,name,{get(){
      return access(name,function(...args){
        assert.equal(this,owner);trace.push(['call:'+name,...args]);
        if(fail==='call:'+name)throw new RangeError(name);return value;
      });
    }});
    for(const field of fields) Object.defineProperty(state,field,{get(){
      const value=field==='choice' ? (choiceReads++ && changing ? kinds.COPY : kind) :
        field==='offset'?address:field==='count'?count:data;
      return access(field,value);
    }});
    method(state,'warn');method(tool,'open',editor);method(history,'info');
    for(const name of editorNames.slice(1))method(editor,name);
    let result;
    try{result={value:bind(state,kinds,tool,history)()};}
    catch(e){result={exception:e.constructor.name};}
    results.push({kind,address,count,data,changing,fail,result,trace});
  }
  return results;
}

await verifyDispatch('shared_terminal',observe,4176,
  text=>text.replace(/return( void 0)?;/g,'void 0;'));
