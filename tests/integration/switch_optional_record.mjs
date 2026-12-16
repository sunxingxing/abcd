// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {verifyDispatch} from './dispatch_oracle.mjs';

const keys=['HIDE','SHOW','EDIT','MOVE'];
function observe(bind){
  const result=[];
  for(const kind of [0,1,2,3,4])for(const count of [0,2])for(const enabled of [false,true])
  for(const ticker of ['object','null','undefined'])for(const changing of [false,true])
  for(const fail of ['', 'kind','items','pause','call:pause','enum','info','update']){
    const trace=[],enums={},log={},change={};let reads=0;
    const get=(key,value)=>{trace.push('get:'+key);if(fail===key)throw new TypeError(key);return value;};
    for(const [i,k]of keys.entries())Object.defineProperty(enums,k,{get(){return get('enum',i);}});
    Object.defineProperty(change,'kind',{enumerable:true,get(){return get('kind',changing&&reads++?0:kind);}});
    const items=Array.from({length:count},(_,i)=>({id:i,name:'change'+i,changeType:i+10}));
    Object.defineProperty(change,'items',{enumerable:true,get(){return get('items',items);}});
    const owner={};Object.defineProperty(owner,'pause',{get(){return get('pause',function(){assert.equal(this,owner);trace.push('pause');if(fail==='call:pause')throw new RangeError('pause');});}});
    log.info=function(x){assert.equal(this,log);trace.push(['info',x]);if(fail==='info')throw new SyntaxError('info');};
    const update=enabled?function(x){trace.push(['update',x]);if(fail==='update')throw new ReferenceError('update');}:undefined;
    const value=ticker==='null'?null:ticker==='undefined'?undefined:owner;
    let outcome;try{outcome={returned:bind(enums,value,update,log)(change)};}catch(e){outcome={thrown:e.constructor.name};}
    result.push({kind,count,enabled,ticker,changing,fail,trace,outcome});
  }
  return result;
}

await verifyDispatch('switch_optional',observe,960,
  text=>text.replace('?.pause()','.pause()'));
