import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const text=readFileSync(process.argv[2],'utf8');
assert.doesNotMatch(text,/UNRECOVERED|INCOMPLETE/);
const start=text.indexOf('APPROXIMATE'); assert.ok(start>=0);
const method=/(?:(async function [\w$]+\([\s\S]*?\n\});|\{\["([^"]+)"\]: (async function\([\s\S]*?\n\})\}\["\2"\];)/.exec(text.slice(start));
assert.ok(method);
const make=new Function('ResourceUtil','DeviceConfig','AccountHelper','LogUtil','StringUtil',
  'local10','local22','local24','local25',`return (${method[1] ?? method[3]});`);
let checked=0;
for(const mode of ['empty','resource','sequence','query','close','warn-get','warn-call','existing','no-host','insert','signatures']) {
 const trace=[], cause={code:7,message:'failed'}, sink={};
 const record={mEmailAddress:'a@b',mId:-1,mSignature:'custom',mIsDefault:true};
 const logger={info(){trace.push('info');},get warn(){trace.push('get warn');if(mode==='warn-get')throw sink;
  return function(tag,message){assert.equal(this,logger);assert.equal(tag,'tag');
   assert.equal(message,'onRestore updateAccRecord err, code: 7, msg: failed');trace.push('warn');if(mode==='warn-call')throw sink;};}};
 const api={async getMaxSequence(){trace.push('sequence');if(mode==='sequence')throw cause;return 3;},
  async queryAccount(email){assert.equal(email,'a@b');trace.push('query');
   if(['query','close','warn-get','warn-call'].includes(mode))throw cause;return mode==='existing';},
  async insert(account){assert.equal(account,record);trace.push('insert');return 42;}};
 const recover=make({getStringByResourceStr(){trace.push('resource');if(mode==='resource')throw cause;return 'default';}},
  {getInstance(){return {config:{signature:'signature'}};}},{getInstance(){return api;}},logger,
  {isEmpty(value){return !value;}},'tag',-1,'sync',(name,email,defaultValue)=>{
   assert.equal(email,'a@b');trace.push('signature');return {_sign:{name,defaultValue}};});
 assert.equal(recover.length,5);
 const items={ [Symbol.iterator](){let n=0;return {
  next(){return mode==='empty'||n++?{done:true}:{done:false,value:record};},
  get return(){trace.push('close');if(mode==='close')throw sink;return ()=>({done:true});},
 };}};
 const hosts=new Map(mode==='no-host'?[]:[['a@b',{recv:11,send:12}]]);
 const signatures=new Map(mode==='signatures'?[['a@b',[{_sign:{name:'saved'}}]]]:[]);
 let error;
 try{assert.equal(await recover(items,hosts,[{}],signatures,{}),undefined);}catch(value){error=value;}
 if(['warn-get','warn-call'].includes(mode))assert.equal(error,sink);else assert.equal(error,undefined);
 const expected={
  empty:['resource','sequence'],resource:['resource','get warn','warn'],
  sequence:['resource','sequence','get warn','warn'],
  query:['resource','sequence','query','close','get warn','warn'],
  close:['resource','sequence','query','close','get warn','warn'],
  'warn-get':['resource','sequence','query','close','get warn'],
  'warn-call':['resource','sequence','query','close','get warn','warn'],
  existing:['resource','sequence','query','info'],
  'no-host':['resource','sequence','query','info'],
  insert:['resource','sequence','query','info','insert','signature','signature','info'],
  signatures:['resource','sequence','query','info','insert','info'],
 }[mode];
 assert.deepEqual(trace,expected,mode);
 if(['insert','signatures'].includes(mode)){
  assert.deepEqual([record.mId,record.mSequence,record.mHostAuthKeyRecv,record.mHostAuthKeySend,record.mSyncKey,record.mIsDefault],
    [42,4,11,12,'sync',false]);
  const rows=signatures.get('a@b');assert.equal(rows.length,mode==='insert'?2:1);
  for(const row of rows)assert.deepEqual([row._sign.mId,row._sign.accountKey],[-1,42]);
 }
 ++checked;
}
console.log(`${checked} CloneRecoverBase ordinary-binding traces passed`);
