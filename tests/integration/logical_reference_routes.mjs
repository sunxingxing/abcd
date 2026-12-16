// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {createHash} from 'node:crypto';
const [engine,fixture]=process.argv.slice(2);
const temp=mkdtempSync(join(tmpdir(),'abcd-logical-references-'));
const run=(exe,args)=>{const p=spawnSync(exe,args,{encoding:'utf8'});assert.equal(p.status,0,p.stderr);return p.stdout;};
try {
  const metadata=JSON.parse(readFileSync(join(fixture,'manifest.json')));
  for(const [file,sha]of Object.entries(metadata.hashes))assert.equal(createHash('sha256').update(readFileSync(join(fixture,file))).digest('hex'),sha);
  const original=join(temp,'original.mjs');writeFileSync(original,readFileSync(join(fixture,'calls.js')));
  const runner=join(temp,'run.mjs');
  writeFileSync(runner,`
const m=await import(process.argv[2]);const trace=[];let count=0;
for(const [name,length]of [['optional',3],['conditional',2],['earlier',4]])if(m[name].length!==length||m[name].name!==name)throw new Error('function ABI');
for(const name of ['optional','conditional','earlier'])
for(const first of [null,undefined,0,false,1,'value'])for(const second of [null,undefined,0,false,1,'value'])
for(const mode of ['normal','callee-throw','noncallable','prefix-throw','middle-throw','read-throw','before-throw','after-throw','left-throw','right-throw','replace','coercion-throw','yes-throw','no-throw','first-throw','second-throw']) {
  trace.push([name,first,second,mode]);let reads=0;const receiver={};
  const replace=()=>Object.defineProperty(receiver,'invoke',{configurable:true,value(){trace.push('replacement');return 'wrong';}});
  Object.defineProperty(receiver,'invoke',{configurable:true,get(){trace.push('callee');if(mode==='callee-throw')throw new RangeError();
    if(mode==='noncallable')return 17;
    return function(...args){trace.push(['invoke',this===receiver,args]);return args;};}});
  const value=(key,v)=>{trace.push(key);if(mode===key+'-throw')throw new SyntaxError();if(mode==='replace')replace();return v;};
  const input={get prefix(){return value('prefix','from:');},get middle(){return value('middle','to:');},
    get first(){return value('first',first);},get second(){return value('second',second);},
    get yes(){return value('yes','yes');},get no(){return value('no','no');}};
  const monitor={get read(){trace.push('read getter');return function(){trace.push(['read',this===monitor,reads]);
    if(mode==='read-throw')throw new EvalError();if(mode==='replace')replace();const v=reads++===0?first:second;
    if(v===null||v===undefined)return v;
    return {get before(){return value('before',mode==='coercion-throw'?{[Symbol.toPrimitive](){trace.push('coercion');throw new URIError();}}:v);},
      get after(){return value('after',v);}};};}};
  const left={get value(){return value('left',first);}},right={get value(){return value('right',second);}};
  try {trace.push(['result',name==='optional'?m[name](receiver,monitor,input):name==='conditional'?m[name](receiver,input):m[name](receiver,left,right,monitor)]);}
  catch(e){trace.push(['error',e.constructor.name]);}
  ++count;
}
console.log(JSON.stringify({count,trace}));`);
  const expected=run(process.execPath,[runner,original]);assert.equal(JSON.parse(expected).count,1728);
  for(const abc of ['calls.abc','calls-O1.abc','default.abc']) {
    const output=join(temp,abc);run(engine,[join(fixture,abc),output,'--debug-artifacts','--workers','8']);
    const record=JSON.parse(readFileSync(join(output,'manifest.json'))).records.find(r=>r.source_status===0);
    assert.ok(record,abc);const source=join(output,record.source);run(process.execPath,['--check',source]);
    assert.equal(run(process.execPath,[runner,source]),expected,abc);
    const text=readFileSync(source,'utf8');assert.match(text,/\?\./);assert.ok(!text.includes('.call(')&&!text.includes('.apply('));
    // An ordinary value-call replacement must be observable: native member
    // reference identity is still required independently of argument ownership.
    const wrong=join(temp,abc+'-wrong.mjs');assert.ok(/arg0\.invoke\(/.test(text));
    writeFileSync(wrong,text.replaceAll('arg0.invoke(','(0, arg0.invoke)('));
    assert.notEqual(run(process.execPath,[runner,wrong]),expected);
  }
  // Sibling retained selections inside one argument expression: the Reference
  // stays native and every coercion and getter keeps its original order.
  const siblings=join(temp,'siblings.mjs');
  writeFileSync(siblings,`
const m=await import(process.argv[2]);const trace=[];let count=0;
for(const first of [0,'a',null])for(const second of [0,'b',undefined])for(const fallback of ['f',0])
for(const mode of ['normal','callee-throw','noncallable','prefix-throw','middle-throw','child-throw','replace']) {
  let calls=0;const receiver={};
  Object.defineProperty(receiver,'invoke',{configurable:true,get(){trace.push('callee');if(mode==='callee-throw')throw new RangeError();if(mode==='noncallable')return 1;
    return function(v){trace.push(['invoke',this===receiver,v]);return v;};}});
  const child=()=>{const n=calls++;trace.push(['child',n]);if(mode==='child-throw'&&n===1)throw new EvalError();if(mode==='replace')Object.defineProperty(receiver,'invoke',{configurable:true,value(){trace.push('wrong');}});return n?second:first;};
  const input={get prefix(){trace.push('prefix');if(mode==='prefix-throw')throw new SyntaxError();return 'p';},get middle(){trace.push('middle');if(mode==='middle-throw')throw new URIError();return 'm';}};
  try{trace.push(['result',m.siblings(receiver,child,fallback,input)]);}catch(e){trace.push(['error',e.constructor.name]);}++count;
}
console.log(JSON.stringify({count,trace}));`);
  const originalSiblings=join(temp,'retained-original.mjs');writeFileSync(originalSiblings,readFileSync(join(fixture,'retained.js')));
  const siblingsExpected=run(process.execPath,[siblings,originalSiblings]);assert.equal(JSON.parse(siblingsExpected).count,126);
  for (const binary of ['retained.abc', 'retained-O1.abc']) {
    const retained=join(temp,binary);run(engine,[join(fixture,binary),retained,'--debug-artifacts','--workers','8']);
    const published=JSON.parse(readFileSync(join(retained,'manifest.json'))).records.find(r=>r.source_status===0);
    assert.ok(published);
    const siblingsSource=join(retained,published.source);assert.equal(run(process.execPath,[siblings,siblingsSource]),siblingsExpected);
    const siblingsText=readFileSync(siblingsSource,'utf8');const siblingsWrong=join(temp,'siblings-wrong.mjs');
    writeFileSync(siblingsWrong,siblingsText.replaceAll('arg0.invoke(','(0, arg0.invoke)('));assert.notEqual(run(process.execPath,[siblings,siblingsWrong]),siblingsExpected);
  }
  console.log('5184+252 engine-output/original scenarios passed (O0/O1/default/retained), receiver mutations observed');
} finally {rmSync(temp,{recursive:true,force:true});}
