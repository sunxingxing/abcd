import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text=readFileSync(process.argv[2],'utf8');
assert.doesNotMatch(text,/UNRECOVERED|INCOMPLETE/);
const method=/(async function queryFusionSearch\([\s\S]*?\n\});/.exec(text) ??
 /\{\["queryFusionSearch"\]: (async function\([\s\S]*?\n\})\}\["queryFusionSearch"\];/.exec(text);
assert.ok(method);
const make=new Function('uuid','Logger','globalContext','globalContextKey','ModulationTable',
 'CardEnums','FusionSearchService','getHistoryFilterClause',`"use strict"; return (${method[1]});`);
for(const mode of ['empty','skip','match','miss','no-data','table-error','search-error','close-error','log-error']) {
 const trace=[],cause={},sink={},item={cardName:mode==='skip'?'other':'apps',entityId:'old',userQuery:'query'};
 const fail=['search-error','close-error','log-error'].includes(mode);
 const items=mode==='empty'?[]:[item];
 if(mode==='close-error')items[Symbol.iterator]=function(){let n=0;return {
  next(){return n++?{done:true}:{value:item,done:false};},return(){trace.push('close');throw sink;}};};
 const logger={info(){},error(tag,message,error){assert.equal(this,logger);assert.equal(tag,'[AppHistoryDataUtil]');
  assert.equal(message,'flush history data error:');assert.equal(error,cause);trace.push('error');if(mode==='log-error')throw sink;}};
 const table={async getModulationDataByCardName(name){assert.equal(name,'apps');trace.push('table');if(mode==='table-error')throw cause;return items;},
  updateModulationDataByTimeStamp(value){assert.equal(value,item);assert.equal(value.entityId,'bundle_type_shortcut_2');trace.push('update');}};
 const fn=make(()=>42,logger,{setObject(key,value){assert.equal(key,'context');assert.equal(value,17);trace.push('context');}},
  {applicationContext:'context'},{getInstance(){return table;}},{IndexName:{Apps:'apps'}},
  {async searchAggregate(query,requests,id){assert.equal(query,'query');assert.equal(id,42);
    assert.equal(requests[0].filterClause,'filter');trace.push('search');if(fail)throw cause;
    return mode==='no-data'?{}:{data:[{records:[{entityId:mode==='miss'?'different':'old',bundleName:'bundle',typeId:'type',shortcutId:'shortcut',appIndex:2}]}]};}},
  (key,value)=>{assert.equal(key,'entityId');assert.equal(value,'old');return 'filter';});
 assert.equal(fn.length,1);
 if(mode==='log-error')await assert.rejects(fn(17),e=>e===sink);
 else assert.equal(await fn(17),!['miss','table-error','search-error','close-error'].includes(mode));
 const expected={empty:['context','table'],skip:['context','table'],match:['context','table','search','update'],
  miss:['context','table','search'],'no-data':['context','table','search'],'table-error':['context','table','error'],
  'search-error':['context','table','search','error'],'close-error':['context','table','search','close','error'],
  'log-error':['context','table','search','error']};assert.deepEqual(trace,expected[mode]);
}
console.log('AppHistoryDataUtil: 9 ordinary-binding traces passed');
