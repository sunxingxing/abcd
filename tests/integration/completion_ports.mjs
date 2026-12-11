// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';
const original=await import('data:text/javascript;base64,'+Buffer.from(await readFile(process.argv[2])).toString('base64'));
const emitted=await import(pathToFileURL(process.argv[3]));
assert.deepEqual(Object.keys(emitted).sort(),Object.keys(original).sort());
const policies=['missing','null','object','primitive','noncallable','getterThrow','callThrow'];
const hasLeadingTry=name=>name==='nestedSiblingBefore'||name==='nestedOuterBreakSibling'||
  name==='singleReturnSibling'||name==='singleBreakSibling'||name==='singleThrowSibling'||name==='linkedReentry';
const hasSiblingCatch=name=>name==='ordinaryBefore'||name==='ordinaryAfter'||hasLeadingTry(name);
const hasRetainedFinally=name=>['retainedFinallyAsync','retainedFinallyType','retainedFinallySync'].includes(name);
const hasNestedCloseAnchor=name=>['exitFromFor','exitFromWhile','overrideFromFor','overrideFromWhile'].includes(name);
// es2abc emits the return-path copy of cleanup inside the protected region
// and the ordinary cleanup after its handler. A throw in that first copy
// reaches the handler's cleanup. This oracle follows the emitted try ranges.
const retainedBytecode = name => async (items, actions) => {
  const synchronous = name === 'retainedFinallySync';
  const batch = synchronous ? actions.begin() : await actions.begin();
  const clean = name === 'retainedFinallyType' ? typeof batch === 'number' : !!batch;
  let returning = false;
  try {
    for (const item of items) {
      if (actions.test(item)) { returning = true; break; }
      if (synchronous) actions.step(item);
      else await actions.step(item);
    }
    if (returning) {
      if (clean) {
        if (synchronous) actions.cleanup();
        else await actions.cleanup();
      }
      return;
    }
    actions.exhausted();
  } catch (error) {
    if (clean) {
      if (synchronous) actions.cleanup();
      else await actions.cleanup();
    }
    throw error;
  }
  if (clean) {
    if (synchronous) actions.cleanup();
    else await actions.cleanup();
  }
  return actions.done();
};
let cases=0;
async function run(module,name,options) {
  const log=[],known=new Map(),identities=new WeakMap();let nextIdentity=0,changed=false;
  const bodyError=new Error('body failure'),innerError=new Error('inner failure'),outerError=new Error('outer failure');
  known.set(bodyError,'body');known.set(innerError,'inner');known.set(outerError,'outer');
  const encode=value=>{
    if(value===undefined)return ['undefined'];
    if(known.has(value))return ['user',known.get(value),value.message];
    if(value!==null&&(typeof value==='object'||typeof value==='function')) {
      if(!identities.has(value))identities.set(value,++nextIdentity);
      return ['identity',identities.get(value)];
    }
    return value;
  };
  const failure=which=>options.payload==='undefined'?undefined:options.payload==='null'?null:
    options.payload==='number'?19:which==='outer'?outerError:innerError;
  function iterable(label,values,policy,which) {
    const receiver={};let cursor=0;
    Object.defineProperty(receiver,'next',{get(){
      log.push([label,'next-get']);
      return function(){
        assert.equal(this,receiver);log.push([label,'next',cursor]);
        const done=cursor>=values.length,value=values[cursor++];
        return {get done(){log.push([label,'done',done]);return done;},
          get value(){log.push([label,'value',encode(value)]);return value;}};
      };
    }});
    Object.defineProperty(receiver,'return',{get(){
      const actual=which==='outer'&&changed?'getterThrow':policy;
      log.push([label,'return-get',actual]);
      if(actual==='getterThrow')throw failure(which);
      if(actual==='missing')return undefined;
      if(actual==='null')return null;
      if(actual==='noncallable')return 17;
      return function(){
        assert.equal(this,receiver);log.push([label,'return-call']);
        if(which==='inner'&&options.mutate)changed=true;
        if(actual==='callThrow')throw failure(which);
        return actual==='primitive'?0:{};
      };
    }});
    return {get [Symbol.iterator](){
      log.push([label,'iterator-get']);const self=this;
      return function(){assert.equal(this,self);log.push([label,'acquire']);return receiver;};
    }};
  }
  const outerValues=Array.from({length:options.size??2},()=>({}));
  if (name==='linkedReentry') {
    function trace(){log.push(['trace',encode(this)]);}
    for (const head of outerValues) {
      head.trace=trace;
      Object.defineProperty(head,'next',{get(){
        log.push(['read next item',encode(this)]);
        return {trace};
      }});
    }
  }
  const row=()=>iterable('pattern',[{},{}],options.inner,'inner');
  const xs=iterable('outer',name==='pattern'?outerValues.map(row):outerValues,options.outer,'outer');
  const ys=x=>{
    log.push(['ys',encode(x)]);
    if(name==='localAwait' && options.reject)return Promise.reject(bodyError);
    const values=name==='breakAndPattern'?[row(),row()]:[{},{}];
    return iterable('inner',values,options.inner,'inner');
  };
  const visit=(...args)=>{
    log.push(['visit',...args.map(encode)]);
    if(hasSiblingCatch(name)&&options.siblingThrow) {
      if(args.length===0||(hasLeadingTry(name)&&args.length===1&&args[0]===0))throw bodyError;
      if(options.catchThrow&&args.length===1&&args[0]===bodyError)throw innerError;
    }
    if(options.bodyThrow)throw bodyError;
    if(hasLeadingTry(name)&&args.length===1&&typeof args[0]==='number')return args[0]===options.action;
    if(name==='suspended'||name==='caughtSuspended'||name==='singleIteration'||(name==='breakAndPattern'&&args.length===2))return {then(yes,no){
      log.push(['suspend']);queueMicrotask(()=>{
        log.push(['resume',Boolean(options.reject)]);if(options.reject)no(bodyError);else yes(!options.exhaust);
      });
    }};
    return !options.exhaust;
  };
  const choose=(...args)=>{
    log.push(['choose',...args.map(encode)]);
    if(options.bodyThrow)throw bodyError;
    return args.length===1?options.action:options.action>=6?-1:options.action;
  };
  try {
    let value;
    if(hasRetainedFinally(name)) {
      let cleanups=0;
      const action=(site,result)=>(...args)=>{
        log.push([site,...args.map(encode)]);
        if(options.faultAt===site || (site==='test'&&options.bodyThrow))throw bodyError;
        if(options.rejectAt===site)return Promise.reject(bodyError);
        return result;
      };
      value=await module[name](xs,{
        begin:action('begin','batch' in options?options.batch:true),
        test:action('test',!options.exhaust),
        step:action('step',undefined),
        exhausted:action('exhausted',undefined),
        cleanup() {
          ++cleanups;
          if (options.failFirstCleanup) {
            log.push(['cleanup']);
            if (cleanups===1)throw bodyError;
            if (options.failRetryCleanup)throw innerError;
          } else return action('cleanup',undefined)();
        },
        done:action('done',42),
      });
    }
    else if(hasNestedCloseAnchor(name)) {
      let again=0;
      const at=item=>outerValues.indexOf(item)===options.at;
      const actions={
        initial:7,
        again(item) {log.push(['again',encode(item)]);return again++%3<2;},
        test(item) {log.push(['test',encode(item)]);return at(item)&&options.exit==='return';},
        other(item) {log.push(['other',encode(item)]);return at(item)&&options.exit==='break';},
        async value(item) {
          assert.equal(this,actions);log.push(['result',encode(item)]);
          if(options.faultAt==='value')throw bodyError;
          return item;
        },
        async step(item) {
          log.push(['step',encode(item)]);
          if(options.faultAt==='step')throw bodyError;
        },
        exhausted(saved) {log.push(['exhausted',saved]);return saved+1;},
        catch(error,saved) {
          const observed=known.has(error)||!(error instanceof Error)?encode(error):error.constructor.name;
          log.push(['catch',observed,saved]);return -saved;
        },
        done(saved) {
          log.push(['done',saved]);
          if(options.faultAt==='done')throw bodyError;
          return saved;
        },
      };
      value=await module[name](xs,actions,options.finalizerBranch);
    }
    else if(name==='pattern')value=await module[name](xs,visit);
    else if(name==='transfers')value=await module[name](xs,ys,choose);
    else if(name==='forwardedBranch')value=await module[name](xs,ys,visit,options.forwardingBranch);
    else if(name==='breakAndPattern')value=await module[name](xs,ys,x=>{
      log.push(['stop',encode(x)]);return Boolean(options.stop);
    },visit);
    else value=await module[name](xs,ys,visit);
    return {outcome:['return',encode(value)],log};
  } catch(error) {
    const outcome=known.has(error)?['throw',encode(error)]:error instanceof Error?
      ['error',error.constructor.name]:['throw-value',encode(error)];
    return {outcome,log};
  }
}
const scenarios=[];
for(const inner of policies)for(const outer of policies) {
  for(const action of [0,1,2,3,4,5,6,7,8,9])scenarios.push({inner,outer,action});
  scenarios.push({inner,outer,action:4,bodyThrow:true},{inner,outer,action:4,reject:true});
}
for(const payload of ['undefined','null','number'])for(const inner of ['getterThrow','callThrow'])
  scenarios.push({inner,outer:'callThrow',action:4,payload});
scenarios.push({inner:'object',outer:'object',action:4,mutate:true},
  {inner:'object',outer:'object',action:4,size:0},
  {inner:'object',outer:'object',action:4,exhaust:true},
  {inner:'object',outer:'object',action:4,stop:true});
for(const name of Object.keys(original).sort()) {
  const retainedCases=[];
  const anchoredCases=[];
  if(hasRetainedFinally(name)) {
    for(const outer of policies)for(const batch of [false,true,0,7]) {
      for(const faultAt of ['begin','test','cleanup','done'])retainedCases.push({outer,batch,faultAt});
      retainedCases.push({outer,batch,exhaust:true},{outer,batch,exhaust:true,faultAt:'step'},
        {outer,batch,exhaust:true,faultAt:'exhausted'},{outer,batch,failFirstCleanup:true},
        {outer,batch,failFirstCleanup:true,failRetryCleanup:true});
      if(name!=='retainedFinallySync')for(const rejectAt of ['begin','step','cleanup'])
        retainedCases.push({outer,batch,exhaust:rejectAt==='step',rejectAt});
    }
  }
  if(hasNestedCloseAnchor(name)) {
    for(const outer of policies)for(const exit of ['return','break','exhaust']) {
      for(const at of [0,1])for(const finalizerBranch of [false,true])for(const faultAt of [null,'value','step','done'])
        anchoredCases.push({outer,exit,at,finalizerBranch,faultAt});
    }
  }
  const inputs = hasNestedCloseAnchor(name) ? anchoredCases : hasSiblingCatch(name) ? [...scenarios,
    {inner:'object',outer:'object',siblingThrow:true},
    {inner:'object',outer:'object',siblingThrow:true,catchThrow:true}] :
    hasRetainedFinally(name) ? [...scenarios,...retainedCases] :
    name==='forwardedBranch' ? scenarios.flatMap(options => [
      {...options,forwardingBranch:true},{...options,forwardingBranch:false}]) : scenarios;
  const oracle=hasRetainedFinally(name)?{[name]:retainedBytecode(name)}:original;
  for(const options of inputs) {
    assert.deepEqual(await run(emitted,name,options),await run(oracle,name,options),JSON.stringify({name,options}));
    ++cases;
  }
}
console.log(JSON.stringify({cases}));
