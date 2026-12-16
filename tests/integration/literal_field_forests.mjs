// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {recordNodeEvidence} from '../support/isa/oracle_evidence.mjs';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join,resolve} from 'node:path';
import {tmpdir} from 'node:os';
const [engine,fixtures]=process.argv.slice(2);
const registry=JSON.parse(readFileSync(join(fixtures,'build.json')));
for(const [file,hash] of Object.entries(registry.hashes))assert.equal(createHash('sha256').update(readFileSync(join(fixtures,file))).digest('hex'),hash,file+' fixture identity');
const dir=mkdtempSync(join(tmpdir(),'abcd-literal-field-forests-'));
const run=(exe,args)=>{const p=spawnSync(exe,args,{encoding:'utf8',timeout:120000,maxBuffer:32*1024*1024});assert.equal(p.status,0,p.stderr+'\n'+p.stdout);return p.stdout;};
try {
 const oracle=join(dir,'original.mjs');writeFileSync(oracle,readFileSync(join(fixtures,'fields.js')));
 const runner=join(dir,'run.mjs');writeFileSync(runner,`
const trace=[];globalThis.trace=trace;let mode,receiver;
globalThis.utility={get pick(){trace.push('pick-get');if(mode==='pick-get-throw')throw new EvalError();return function(v){trace.push(['pick',this===globalThis.utility,v]);return v;};}};
globalThis.Constructor=class {constructor(...args){trace.push(['construct',args]);if(mode==='constructor-throw')throw new URIError();this.args=args;}};
globalThis.field=name=>{trace.push(['field',name]);if(mode===name+'-throw')throw new RangeError();if(mode==='replace')Object.defineProperty(receiver,'method',{configurable:true,value(){trace.push('wrong-replacement');}});return name;};
const m=await import(process.argv[2]);
let count=0;
for(const name of (process.argv[3]==='loop'?['loop']:['run','conditional']))for(const left of [false,true])for(const right of [false,true])for(const last of [false,true])
for(mode of ['normal','callee-throw','noncallable','first-throw','pick-throw','pick-get-throw','constructor-throw','a-throw','b-throw','replace','setter']){
 receiver={};trace.push(['scenario',name,left,right,last,mode]);
 Object.defineProperty(receiver,'method',{configurable:true,get(){trace.push('callee');if(mode==='callee-throw')throw new SyntaxError();if(mode==='noncallable')return 17;return function(arg){trace.push(['invoke',this===receiver,arg,Object.keys(arg),Object.getOwnPropertyDescriptors(arg)]);return arg;};}});
 const state={};for(const [key,value] of Object.entries({left,right,last,a:11,b:22,c:33,d:44}))Object.defineProperty(state,key,{get(){trace.push(['state',key]);if(mode===key+'-throw')throw new TypeError();return value;}});
 if(mode==='setter')for(const key of ['first','guarded','made','selected'])Object.defineProperty(Object.prototype,key,{configurable:true,set(){trace.push(['inherited-setter',key]);throw new Error();}});
 try{trace.push(['result',m[name](receiver,name==='loop'?{[Symbol.iterator](){let i=0;return{next(){trace.push(['next',i]);return i++<2?{done:false,value:state}:{done:true};},return(){trace.push('close');return{done:true};}};}}:state)]);}catch(e){trace.push(['caller',e.constructor.name]);}
 finally{if(mode==='setter')for(const key of ['first','guarded','made','selected'])delete Object.prototype[key];}
 ++count;
}
console.log(JSON.stringify({count,trace}));`);
 const expected=run(process.execPath,[runner,oracle]);assert.equal(JSON.parse(expected).count,176);
 let comparisons=0,mutations=0;
 for(const suffix of ['', '.O1']) for(const [name,flags] of [['default',[]],['source',['--language-source']]]){
  const out=join(dir,name+suffix);run(engine,[join(fixtures,'fields'+suffix+'.abc'),out,'--workers','8','--value-source',...flags]);
  const records=JSON.parse(readFileSync(join(out,'manifest.json'))).records.filter(r=>r.source_status!==2);
  assert.equal(records.length,1);assert.equal(records[0].source_status,0,JSON.stringify(records[0]));
  const file=resolve(out,records[0].source);run(process.execPath,['--check',file]);assert.equal(run(process.execPath,[runner,file]),expected);++comparisons;
  recordNodeEvidence({abc:join(fixtures,'fields'+suffix+'.abc'),output:out,original:oracle,producer:import.meta.url,cases:176,engine});
  const text=readFileSync(file,'utf8');
  for(const [label,bad] of [['wrong-field',text.replaceAll('first:','wrong:').replaceAll('before:','wrong:')],['wrong-callee',text.replaceAll('.method(','.missing(')],['wrong-arm',text.replaceAll('.a', '.b')]]){
   assert.notEqual(bad,text,label+' must mutate');const mutated=join(out,label+'.mjs');writeFileSync(mutated,bad);run(process.execPath,['--check',mutated]);assert.notEqual(run(process.execPath,[runner,mutated]),expected,label);++mutations;
  }
 }
 const loopOracle=join(dir,'loop-original.mjs');writeFileSync(loopOracle,readFileSync(join(fixtures,'loop.js')));
 for(const suffix of ['', '.O1']) {
  const loopOut=join(dir,'loop'+suffix);run(engine,[join(fixtures,'loop'+suffix+'.abc'),loopOut,'--workers','8','--value-source','--language-source']);
  const loopRecord=JSON.parse(readFileSync(join(loopOut,'manifest.json'))).records.find(r=>r.source_status!==2);
  assert.equal(loopRecord.source_status,0,JSON.stringify(loopRecord));const loopFile=resolve(loopOut,loopRecord.source);run(process.execPath,['--check',loopFile]);
  assert.equal(run(process.execPath,[runner,loopFile,'loop']),run(process.execPath,[runner,loopOracle,'loop']));++comparisons;
  recordNodeEvidence({abc:join(fixtures,'loop'+suffix+'.abc'),output:loopOut,original:loopOracle,producer:import.meta.url,cases:88,engine});
 }
 const selectionOracle=join(dir,'selection-original.mjs');
 writeFileSync(selectionOracle,readFileSync(join(fixtures,'shared_selection.js')));
 const selectionRunner=join(dir,'selection-runner.mjs');
 writeFileSync(selectionRunner,`
const {run,trailing}=await import(process.argv[2]);
const trace=[];
let count=0;
for(const fn of [run,trailing])for(const mode of [
  'normal','null-input','missing','empty','changed','callee-throw','noncallable','replace-callee',
  'before-throw','first-get-throw','second-get-throw','third-get-throw','length-throw','name-throw',
  'length-object','length-coercion-throw','setter','after-throw','final-throw','invoke-throw',
]){
  trace.push(['scenario',count++]);
  let reads=0;
  const receiver={};
  Object.defineProperty(receiver,'method',{configurable:true,get(){
    trace.push('callee');
    if(mode==='callee-throw')throw new SyntaxError();
    if(mode==='noncallable')return 1;
    return function(argument,...rest){
      trace.push(['invoke',this===receiver,argument,rest,Object.getOwnPropertyDescriptor(argument.attrs,'chosen')]);
      if(mode==='invoke-throw')throw new URIError();
      return argument.attrs.chosen;
    };
  }});
  const input={get items(){
    const read=++reads;
    trace.push(['items',read]);
    if(['first-get-throw','second-get-throw','third-get-throw'][read-1]===mode)throw new EvalError();
    if(mode==='missing')return undefined;
    if(mode==='changed'&&read===2)return undefined;
    return {
      get length(){
        trace.push('length');
        if(mode==='length-throw')throw new RangeError();
        if(mode==='length-object'||mode==='length-coercion-throw')return {valueOf(){
          trace.push('length-value-of');
          if(mode==='length-coercion-throw')throw new RangeError();
          return 1;
        }};
        return mode==='empty'?0:1;
      },
      get 0(){trace.push('index');return {get name(){
        trace.push('name');
        if(mode==='name-throw')throw new TypeError();
        return 'selected-'+read;
      }};},
    };
  }};
  const after=()=>{
    trace.push('after');
    if(mode==='after-throw')throw new RangeError();
    return 'finished';
  };
  const effects={
    before(){
      trace.push('before');
      if(mode==='before-throw')throw new TypeError();
      if(mode==='replace-callee')Object.defineProperty(receiver,'method',{value(){trace.push('wrong-callee');}});
      return 'first';
    },
    get head(){trace.push('head');return 'head';},
    get last(){trace.push('last');return 'last';},
    async after(){return after();},
    afterSync:after,
    final(){trace.push('final');if(mode==='final-throw')throw new RangeError();return 'extra';},
  };
  if(mode==='setter')Object.defineProperty(Object.prototype,'chosen',{configurable:true,set(){trace.push('inherited-setter');}});
  try{trace.push(['result',await fn(receiver,mode==='null-input'?null:input,effects)]);}
  finally{if(mode==='setter')delete Object.prototype.chosen;}
}
console.log(JSON.stringify({count,trace}));`);
 const selectionExpected=run(process.execPath,[selectionRunner,selectionOracle]);
 const selectionCases=JSON.parse(selectionExpected).count;
 assert.equal(selectionCases,40);
 let selectionScenarios=0;
 for(const fixture of ['shared_selection','shared_selection.O1','shared_selection_o2']){
  const abc=join(fixtures,fixture+'.abc');
  for(const [name,flags] of [['default',[]],['source',['--language-source']]]){
   const out=join(dir,fixture+'-'+name);
   run(engine,[abc,out,'--workers','8','--value-source',...flags]);
   const records=JSON.parse(readFileSync(join(out,'manifest.json'))).records.filter(r=>r.source_status!==2);
   assert.equal(records.length,1);
   const [row]=records;
   assert.equal(row.source_status,0,JSON.stringify(row));
   const file=resolve(out,row.source);
   run(process.execPath,['--check',file]);
   assert.equal(run(process.execPath,[selectionRunner,file]),selectionExpected);
   recordNodeEvidence({abc,output:out,original:selectionOracle,producer:import.meta.url,cases:selectionCases,engine});
   selectionScenarios+=selectionCases;
   ++comparisons;
  }
 }
 const tdzOracle=join(dir,'tdz-original.mjs');
 writeFileSync(tdzOracle,readFileSync(join(fixtures,'tdz.js')));
 const tdzRunner=join(dir,'tdz-runner.mjs');
 writeFileSync(tdzRunner,`
import assert from 'node:assert/strict';
const {tdz}=await import(process.argv[2]);
const observations=[];
for(const early of [false,true])for(const getterThrows of [false,true]){
  const trace=[];
  globalThis.field=key=>{trace.push(key);return 13;};
  const receiver={get method(){
    trace.push('getter');
    if(getterThrows)throw new RangeError();
    return function(fields){assert.equal(this,receiver);trace.push('call');return fields.value;};
  }};
  let completion;
  try{completion=tdz(receiver,early);}catch(error){completion=error.constructor.name;}
  if(early)assert.deepEqual({trace,completion},{trace:['getter'],completion:getterThrows?'RangeError':'ReferenceError'});
  observations.push({trace,completion});
}
console.log(JSON.stringify(observations));`);
 const tdzExpected=run(process.execPath,[tdzRunner,tdzOracle]);
 for(const suffix of ['', '.O1']) {
  const tdzOut=join(dir,'tdz'+suffix);
  const tdzAbc=join(fixtures,'tdz'+suffix+'.abc');
  run(engine,[tdzAbc,tdzOut,'--workers','8','--value-source','--language-source']);
  const tdzRecord=JSON.parse(readFileSync(join(tdzOut,'manifest.json'))).records.find(r=>r.source_status!==2);
  assert.equal(tdzRecord.source_status,0,JSON.stringify(tdzRecord));
  const tdzFile=resolve(tdzOut,tdzRecord.source);
  run(process.execPath,['--check',tdzFile]);
  assert.equal(run(process.execPath,[tdzRunner,tdzFile]),tdzExpected);
  recordNodeEvidence({abc:tdzAbc,output:tdzOut,original:tdzOracle,producer:import.meta.url,cases:4,engine});
 }
 console.log(JSON.stringify({comparisons:comparisons+2,scenarios:888+selectionScenarios,mutations}));
}finally{rmSync(dir,{recursive:true,force:true});}
