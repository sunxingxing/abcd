// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load=path=>import('data:text/javascript;base64,'+readFileSync(path).toString('base64'));
const nil=value=>value===null || value===undefined;
function model(kind,o,a) {
  try {
    let result;
    if(!nil(o)) {
      const method=o.m;
      if(!nil(method))result=Reflect.apply(method,o,[a]);
    }
    let value;
    if(!nil(result))value=result[kind==='computed' ? a.key : 'x'];
    if(kind==='nested')return nil(value) ? undefined : value.y;
    if(kind==='discarded') {
      if(!nil(value)) {const method=value.n;if(!nil(method))Reflect.apply(method,value,[a]);}
      return 'done';
    }
    return value;
  } catch(error) {return error.name;}
}
const modes=['null','undefined','getter-throw','method-null','method-undefined','noncallable',
  'call-throw','result-null','result-undefined','field-throw','key-throw','x-null','x-undefined',
  'y-throw','n-null','n-noncallable','n-getter-throw','n-call-throw','value'];
function observe(fn) {
  const rows=[];
  for(const mode of modes) {
    const trace=[];
    const touch=name=>{trace.push(name);};
    const a={get key(){touch('key');if(mode==='key-throw')throw new URIError();return 'x';}};
    const leaf={get y(){touch('y');if(mode==='y-throw')throw new EvalError();return 9;},
      get n(){touch('n');if(mode==='n-getter-throw')throw new RangeError();
        if(mode==='n-null')return null;if(mode==='n-noncallable')return 5;
        return function(arg){trace.push(['n-call',this===leaf,arg===a]);if(mode==='n-call-throw')throw new SyntaxError();};}};
    const result={get x(){touch('x');if(mode==='field-throw')throw new TypeError();
      return mode==='x-null' ? null : mode==='x-undefined' ? undefined : leaf;}};
    const object={get m(){touch('m');if(mode==='getter-throw')throw new RangeError();
      if(mode==='method-null')return null;if(mode==='method-undefined')return undefined;
      if(mode==='noncallable')return 3;
      return function(arg){trace.push(['call',this===object,arg===a]);if(mode==='call-throw')throw new SyntaxError();
        return mode==='result-null' ? null : mode==='result-undefined' ? undefined : result;};}};
    const input=mode==='null' ? null : mode==='undefined' ? undefined : object;
    let answer;
    try {const value=fn(input,a);answer=['return',value===leaf ? 'leaf' : value];}
    catch(error){answer=['throw',error.name];}
    rows.push([mode,trace,answer]);
  }
  return rows;
}
const original=await load(process.argv[2]);
const recovered=process.argv[3] ? await load(process.argv[3]) : undefined;
for(const kind of ['field','computed','nested','discarded']) {
  const expected=observe((o,a)=>model(kind,o,a));
  assert.deepEqual(observe(original[kind]),expected,`original ${kind}`);
  if(recovered)assert.deepEqual(observe(recovered[kind]),expected,`recovered ${kind}`);
}
const expected=observe((o,a)=>model('field',o,a));
const mutants=[
  (o,a)=>{try {const method=o?.m;return method?.(a)?.x;}catch(error){return error.name;}},
  (o,a)=>{try {if(o?.m===null || o?.m===undefined)return undefined;return o.m(a)?.x;}catch(error){return error.name;}},
  (o,a)=>{try {return (o?.m?.(a)).x;}catch(error){return error.name;}},
];
for(const mutant of mutants)assert.notDeepEqual(observe(mutant),expected);
console.log(JSON.stringify({cases:4*modes.length,mutants:mutants.length,decompiled:!!recovered}));
