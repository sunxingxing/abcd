import assert from 'node:assert/strict';import {execFileSync} from 'node:child_process';
const rows=execFileSync(process.argv[2],{encoding:'utf8',maxBuffer:16*1024*1024}).trim().split('\n').filter(x=>x.startsWith('{')).map(JSON.parse);
let cases=0,mutations=0,peakDepth=0;
for(const row of rows){let source='"use strict"; exit: {\n',depth=0;
 for(let i=0;i<row.order.length;++i){const n=row.order[i];if(row.targets[n]!==null){source+='}\n';--depth;}
  for(const scope of row.openings[i]){source+=`L${row.scopes[scope][1]}: {\n`;++depth;peakDepth=Math.max(peakDepth,depth);}
  source+=`node(${n});\n`;const arcs=row.edges[n];
  if(!arcs.length){source+='break exit;\n';continue;}
  const emit=([e,t])=>`edge(${e});`+(t===row.order[i+1]?'':`break L${t};`);
  if(arcs.length===1)source+=emit(arcs[0])+'\n';else{assert.equal(arcs.length,2);source+=`if(choose(${n})){${emit(arcs[0])}}else{${emit(arcs[1])}}\n`;}
 }assert.equal(depth,0);source+='}';const compiled=Function('node','edge','choose',source),mutantSource=source.replace(/break L\d+;/,'');
 const mutant=mutantSource!==source?Function('node','edge','choose',mutantSource):null;let caught=false;
 for(let seed=0;seed<32;++seed)for(let point=0;point<8;++point)for(const undef of [false,true]){
  const choose=n=>Boolean(((Math.imul(n+1,1103515245)+Math.imul(seed+1,12345))>>>((n+seed)%16))&1);
  const observe=fn=>{const trace=[],fault={};let count=0,thrown=false;const event=x=>{trace.push(x);if(++count===point)throw undef?undefined:fault;};
   const node=n=>event(['node',n]),edge=e=>event(['edge',e]);
   try{if(fn)fn(node,edge,choose);else{let n=row.order[0];for(;;){node(n);const arcs=row.edges[n];if(!arcs.length)break;const [e,t]=arcs[arcs.length===1||choose(n)?0:1];edge(e);n=t;}}}catch(e){assert.equal(e,undef?undefined:fault);thrown=true;}return [trace,thrown];};
  const expected=observe(null);assert.deepEqual(observe(compiled),expected);++cases;
  if(mutant&&!caught){try{assert.deepEqual(observe(mutant),expected);}catch{caught=true;++mutations;}}
 }
}
assert(mutations>0);console.log(JSON.stringify({graphs:rows.length,cases,mutations,peakDepth,scope:'forward layout and original edge events; not decompiler integration'}));
