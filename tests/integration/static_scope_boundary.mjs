// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import fs from 'node:fs';import assert from 'node:assert/strict';let serial=0;
const load=s=>import('data:text/javascript;base64,'+Buffer.from(s+`\n// ${++serial}`).toString('base64'));
const [a,b]=process.argv.slice(2);
for(const value of [null,undefined,false,0,'',7,{}])for(const throwing of [false,true]) {
 const fault={};async function run(path){const trace=[];globalThis.foo=()=>{trace.push('foo');if(throwing)throw fault;return value;};try{const {C}=await load(fs.readFileSync(path,'utf8'));return [trace,C.x,C.y];}catch(e){return [trace,e===fault?'fault':e instanceof ReferenceError?'ReferenceError':e];}}
 assert.deepEqual(await run(b),await run(a));
}delete globalThis.foo;
