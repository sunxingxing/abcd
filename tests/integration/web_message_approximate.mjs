import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text=readFileSync(process.argv[2],'utf8');
assert.doesNotMatch(text,/INCOMPLETE|UNRECOVERED/);
const code=text.replace(/^import .*;$/gm,'').replace(/^export .*;$/gm,'');
for(const mode of ['empty','busy','no-ack','ack','blocked','send-error','warn-error','timeout-error','priority']) {
 const trace=[],cause={};let timer;
 const Type=new Function('Logger','SafeJSON','setTimeout','clearTimeout',`"use strict"; ${code};return WebMessageScheduler;`)(
  {warn(){trace.push('warn');if(mode==='warn-error')throw cause;}},{stringify:()=> 'error'},
  (fn,delay)=>{assert.equal(delay,6000);trace.push('timeout');if(mode==='timeout-error')throw cause;timer=fn;return 7;},()=>trace.push('clear'));
 const instance=new Type();
 const item={data:'payload',priority:'normal',requiresAck:!['no-ack','send-error','warn-error'].includes(mode),
  port:{postMessageEvent(data){assert.equal(this,item.port);assert.equal(data,'payload');trace.push('send');if(['send-error','warn-error'].includes(mode))throw cause;}}};
 instance.messageQueue=mode==='empty'?[]:[item];
 if(mode==='priority')instance.messageQueue.push({...item,priority:'high',requiresAck:false,port:{postMessageEvent(){trace.push('high');}}});
 instance.isProcessing=mode==='busy';instance.canSendData=mode!=='blocked';
 if(mode==='warn-error')assert.throws(()=>instance.processQueue(),e=>e===cause);else instance.processQueue();
 const expected={empty:[],busy:[],'no-ack':['send'],ack:['send','timeout'],blocked:[],
 'send-error':['send','warn'],'warn-error':['send','warn'],'timeout-error':['send','timeout','warn'],priority:['high']};
 assert.deepEqual(trace,expected[mode]);
 assert.equal(instance.isProcessing,mode==='busy'||mode==='warn-error');
 assert.equal(instance.messageQueue.length,['busy','blocked','warn-error','priority'].includes(mode)?1:0);
 if(mode==='ack'){assert.equal(instance.canSendData,false);timer();assert.equal(instance.canSendData,true);assert.equal(trace.at(-1),'warn');}
}
console.log('WebMessageScheduler: 9 ordinary-binding traces passed');
