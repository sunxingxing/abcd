import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text=readFileSync(process.argv[2],'utf8');
assert.doesNotMatch(text,/INCOMPLETE|UNRECOVERED/);
const code=text.replace(/^import .*;$/gm,'').replace(/^export .*;$/gm,'');
for(const mode of ['denied','protocol','rpc-error','unsuccessful','empty','updated','parse-error','iteration-error','close-error','save-error','log-error']) {
 const trace=[],cause={},sink={};
 const updates=[{seqId:'sequence',featureName:'feature',l1DomainCode:'domain'}];
 if(['iteration-error','close-error','log-error'].includes(mode)){
  Object.defineProperty(updates[0],'seqId',{get(){throw cause;}});
  updates[Symbol.iterator]=function(){let n=0;return {next(){return n++?{done:true}:{done:false,value:updates[0]};},
   return(){trace.push('close');if(mode==='close-error')throw sink;return {done:true};}};};
 }
 const logger={error(tag,message){assert.equal(tag,'AIXDecisionCloudFeatureAction');trace.push('error');if(mode==='log-error')throw sink;}};
 class Base{canDoAction(context){assert.equal(context.results,17);return mode!=='denied';}}
 const rpc={executeRPCJson(op,headers,request,callback){trace.push('rpc');assert.equal(op,'com.alipay.mobileufs.cloudfeature.queryCloudFeature');
  assert.ok(headers instanceof Map);assert.equal(request[0].input.uid,'user');
  if(mode==='rpc-error')callback.onError({rpcException:{mErrorCode:7,mErrorMsg:'bad'}});
  else callback.onSuccess({success:mode!=='unsuccessful',responseBodyStr:mode==='parse-error'?'invalid':JSON.stringify({cloudFeatureQueryInfos:mode==='empty'?[]:[{featureName:'feature',l1DomainCode:'domain'}]})});}};
 const manager={saveCloudFeatureDataArray(values){trace.push('save');assert.equal(values.length,1);assert.equal(values[0].get('seqId'),'sequence');if(mode==='save-error')throw cause;}};
 const Type=new Function('AIXLogger','AIXDecisionBaseAction','DeviceInfo','AntUserContext','RpcServiceFactory','JSON',
  'AIXRecordUtils','AIXCloudFeatureManager',`"use strict"; ${code};return AIXDecisionCloudFeatureAction;`)(logger,Base,
  {getInstance(){return {getApDid:()=> 'ap',getDeviceId:()=> 'device'};}},{userId:()=> 'user'},
  {getSimpleRpcService:()=>rpc},JSON,{convertMap2Record:()=>({totalList:mode==='protocol'?[]:[{}],updateList:updates}),
   convertRecord2Map:value=>new Map(Object.entries(value))},{sharedInstance:manager});
 const promise=new Type().doAction({results:17});
 if(mode==='log-error')await assert.rejects(promise,e=>e===sink);
 else assert.equal(await promise,['empty','updated'].includes(mode));
 const expected={denied:[],protocol:['error'],'rpc-error':['rpc','error'],unsuccessful:['rpc'],empty:['rpc'],
  updated:['rpc','save'],'parse-error':['rpc','error'],'iteration-error':['rpc','close','error'],
  'close-error':['rpc','close','error'],'save-error':['rpc','save','error'],'log-error':['rpc','close','error']};
 assert.deepEqual(trace,expected[mode]);
}
console.log('AIXDecisionCloudFeatureAction: 11 ordinary-binding traces passed');
