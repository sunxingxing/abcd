// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const [originalPath, emittedPath] = process.argv.slice(2);
let serial=0;
const load=source=>import('data:text/javascript;base64,'+Buffer.from(source+`\n// ${++serial}`).toString('base64'));
async function observe(source) {
  const mod=await load(source), observations=[];
  for(const name of ['invoke','factory','callFallback']) for(let fi=0;fi<4;++fi) for(let ni=0;ni<8;++ni)
  for(let ii=0;ii<5;++ii) for(let stage=0;stage<16;++stage) for(let ei=0;ei<4;++ei) {
    const trace=[],named={},faultObject={},fault=[undefined,0,faultObject,Symbol('fault')][ei];
    const flags=[false,true,null,{}],names=[undefined,null,false,0,'','named',named,Symbol('name')];
    const idObject={[Symbol.toPrimitive](hint){trace.push(['coerce',hint]);if(stage===7)throw fault;return 'id-object';}};
    const ids=[undefined,0,'id',idObject,Symbol('id')];
    const encode=v=>v===named?'named-object':v===idObject?'id-object':v===fault?'fault':v instanceof TypeError?'TypeError':typeof v==='symbol'?v.description:v;
    const touch=(label,point)=>{trace.push(label);if(stage===point)throw fault;};
    let selectedName=names[ni],selectedId=ids[ii],reads=0;
    const data={};
    Object.defineProperty(data,'name',{get(){touch('get-name',5);return selectedName;}});
    Object.defineProperty(data,'id',{get(){touch('get-id',6);return selectedId;}});
    const a={};
    Object.defineProperty(a,'data',{get(){touch('get-data',4);++reads;if(stage===12&&reads>1)throw fault;return data;}});
    Object.defineProperty(a,'f',{get(){touch('get-f',2);if(stage===10)selectedName='changed-name';return function(){touch('call-f',3);trace.push(['f-receiver',this===a]);if(stage===11)selectedId='changed-id';return flags[fi];};}});
    Object.defineProperty(a,'g',{get(){touch('get-g',13);return function(value){touch('call-g',14);trace.push(['g-receiver',this===a,encode(value)]);if(stage===15)Object.defineProperty(o,'m',{value(){throw new Error('callee reloaded');}});return value;};}});
    const o={};
    Object.defineProperty(o,'m',{configurable:true,get(){touch('get-m',1);if(stage===9)Object.defineProperty(o,'m',{value(){throw new Error('callee reloaded');}});return function(value){touch('call-m',8);trace.push(['m-receiver',this===o,encode(value)]);return value;};}});
    let result;
    try {const value=name==='factory'?mod.factory(o,a)():mod[name](o,a);result=['value',encode(value)];}
    catch(error){result=['throw',encode(error)];}
    observations.push([name,fi,ni,ii,stage,ei,result,trace]);
  }
  return observations;
}
const original=readFileSync(originalPath,'utf8'),expected=await observe(original);
assert.deepEqual(await observe(readFileSync(emittedPath,'utf8')),expected);
const mutations=[
  original.replaceAll('o.m(', '(0, o.m)('),
  original.replaceAll("return o.m(a.f() ? (a.data.name || 'prefix' + a.data.id + '') : a.data.id);", "const selected=a.f() ? (a.data.name || 'prefix'+a.data.id+'') : a.data.id; return o.m(selected);"),
  original.replaceAll('a.data.name ||', 'a.data.name ? a.data.name :'),
];
for(const mutation of mutations){assert.notEqual(mutation,original);assert.notDeepEqual(await observe(mutation),expected);}
async function observeArrays(source) {
  const mod=await load(source), observations=[];
  for(const name of ['update','value']) for(let bi=0;bi<4;++bi) for(let ri=0;ri<8;++ri)
  for(let stage=0;stage<6;++stage) for(let ei=0;ei<4;++ei) {
    const trace=[],token={},faultObject={},fault=[undefined,0,faultObject,Symbol('fault')][ei];
    const results=[undefined,null,false,0,'','script',token,Symbol('script')];
    const encode=v=>v===token?'token':v===fault?'fault':v instanceof TypeError?'TypeError':typeof v==='symbol'?v.description:v;
    const touch=(label,point)=>{trace.push(label);if(stage===point)throw fault;};
    const view={};let reads=0;
    Object.defineProperty(view,'getScript',{get(){touch('get-method',2);return function(){touch('call-method',3);trace.push(['receiver',this===view]);return results[ri];};}});
    const bases=[undefined,null,view,0],o={};let stored;
    Object.defineProperty(o,'webview',{get(){touch('get-webview',1);if(++reads>1)throw new Error('repeated webview');return bases[bi];}});
    Object.defineProperty(o,'scripts',{set(v){touch('set-scripts',4);trace.push(['setter-receiver',this===o]);stored=v;}});
    let result;
    try {
      const returned=name==='update'?mod.update(o):mod.value(bases[bi]);
      const array=name==='update'?stored:returned,element=array[0];
      const describe=(object,key)=>{const d=Object.getOwnPropertyDescriptor(object,key);return [d.enumerable,d.configurable,d.writable];};
      result=['value',name==='update'?encode(returned):'array',Array.isArray(array),array.length,
        Object.keys(element),encode(element.script),Array.isArray(element.rules),element.rules.length,element.rules[0],
        describe(array,'0'),describe(element,'script'),describe(element,'rules'),describe(element.rules,'0')];
    } catch(error){result=['throw',encode(error)];}
    observations.push([name,bi,ri,stage,ei,result,trace]);
  }
  const first=mod.value(null),second=mod.value(null);
  observations.push(['fresh',first!==second,first[0]!==second[0],first[0].rules!==second[0].rules]);
  return observations;
}
const arrays=await observeArrays(original);
assert.deepEqual(await observeArrays(readFileSync(emittedPath,'utf8')),arrays);
const arrayMutations=[
  original.replaceAll("getScript() || ''", "getScript() ?? ''"),
  original.replaceAll("o?.getScript()", "(o == null ? undefined : (0, o.getScript)())"),
  original.replaceAll("o.webview?.getScript()", "(o.webview == null ? undefined : o.webview.getScript())"),
];
for(const mutation of arrayMutations){assert.notEqual(mutation,original);assert.notDeepEqual(await observeArrays(mutation),arrays);}
console.log(JSON.stringify({cases:expected.length+arrays.length,mutants:mutations.length+arrayMutations.length,arrayCases:arrays.length}));
