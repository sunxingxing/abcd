import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text=readFileSync(process.argv[2],'utf8');
assert.doesNotMatch(text,/INCOMPLETE|UNRECOVERED/);
const cart=text.includes('class SCShopCartConfigManager');
const code=text.replace(/^import .*;$/gm,'').replace(/^export .*;$/gm,'');
const utils={validateDictionary:x=>x!==null&&typeof x==='object'&&!Array.isArray(x)&&Object.keys(x).length>0,
 validateString:x=>typeof x==='string'&&x.trim().length>0,validateArray:x=>Array.isArray(x)&&x.length>0};
const make=cart?new Function('JDUtils','console',`"use strict"; ${code};return SCShopCartConfigManager;`):
 new Function('unused','console',`"use strict"; ${code};return PDProductDetailConfigManager;`);
for(const mode of ['null-route','null-config','route','params','mixed','miss','bad-values','warn-error','close-error']) {
 const trace=[],cause={};const Type=make(utils,{warn(){trace.push('warn');if(mode==='warn-error')throw cause;}});
 const route={routerName:'page',pageParams:{key:'prefix-value'}};
 let config={routeName:['other']};
 if(mode==='route')config={routeName:['page']};
 if(mode==='params')config={params:{key:['prefix']}};
 if(mode==='mixed')config={mixed:[{routeName:'page',params:{key:['prefix']}}]};
 if(['bad-values','warn-error'].includes(mode))config={params:{key:17}};
 if(mode==='close-error'){
  const mixed=[{routeName:'page',params:{key:['prefix']}}];
  mixed[Symbol.iterator]=function(){let n=0;return {next(){trace.push('next');return n++?{done:true}:{done:false,value:mixed[0]};},
   return(){trace.push('close');throw cause;}};};config={mixed};
 }
 const run=()=>Type.isHitBlack(mode==='null-route'?null:route,mode==='null-config'?null:config);
 if(mode==='warn-error'||mode==='close-error')assert.throws(run,e=>e===cause);
 else assert.equal(run(),['route','params','mixed'].includes(mode));
 assert.deepEqual(trace,mode==='close-error'?['next','close']:['bad-values','warn-error'].includes(mode)?['warn']:[]);
}
console.log(`${cart?'SCShopCart':'PDProductDetail'}ConfigManager: 9 ordinary-binding traces passed`);
