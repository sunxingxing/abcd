import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text=readFileSync(process.argv[2],'utf8');
assert.doesNotMatch(text,/INCOMPLETE|UNRECOVERED/);
const code=text.replace(/^import .*;$/gm,'').replace(/^export .*;$/gm,'');
for(const mode of ['empty','unrequested','missing','success','empty-reason','resource-error','next-error','close-error','log-error']) {
 const trace=[],cause={code:7,message:'bad'},sink={};
 const log={Tag:{create(){return 'tag';}},error(tag,message){assert.equal(tag,'tag');trace.push('error');if(mode==='log-error')throw sink;}};
 const Type=new Function('HwLog',`"use strict"; ${code};return k14;`)(log),instance=new Type();
 let n=0;const names={ [Symbol.iterator](){return {next(){trace.push('next');if(mode==='next-error')throw cause;
  return mode==='empty'||n++?{done:true}:{value:'permission',done:false};},return(){trace.push('close');if(mode==='close-error')throw cause;return {done:true};}};}};
 const context={createModuleResourceManager(bundle,module){assert.equal(bundle,'bundle');assert.equal(module,'module');trace.push('resource');
  if(['resource-error','log-error'].includes(mode))throw cause;return {getStringSync(id){assert.equal(id,9);trace.push('string');return mode==='empty-reason'?'':'reason';}};}};
 const run=()=>instance.getReasonInner(names,new Set(mode==='unrequested'?[]:['permission']),context,
  {bundleName:'bundle',reqPermsDetails:mode==='missing'?[]:[{name:'permission',moduleName:'module',reasonId:9}]});
 if(mode==='next-error'||mode==='close-error')assert.throws(run,e=>e===cause);
 else if(mode==='log-error')assert.throws(run,e=>e===sink);
 else assert.equal(run(),mode==='success'?'reason':'');
 const expected={empty:['next'],unrequested:['next','next'],missing:['next','error','next'],
  success:['next','resource','string','close'],'empty-reason':['next','resource','string','next'],
  'resource-error':['next','resource','error','next'],'next-error':['next'],
  'close-error':['next','resource','string','close'],'log-error':['next','resource','error','close']};
 assert.deepEqual(trace,expected[mode]);
}
console.log('BasePermissionStrategy: 9 ordinary-binding traces passed');
