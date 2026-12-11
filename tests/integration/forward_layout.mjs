// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';import {execFileSync} from 'node:child_process';
const rows=execFileSync(process.argv[2],{encoding:'utf8',maxBuffer:16*1024*1024}).trim().split('\n').filter(x=>x.startsWith('{')).map(JSON.parse);
let cases=0,mutations=0,peakDepth=0;
for(const row of rows.filter(row => !row.nested)){let source='"use strict"; exit: {\n',depth=0;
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
assert(mutations>0);

let nestedCases = 0;
for (const {order, anchor, openings, ends, continuations} of rows.filter(row => row.nested)) {
  const [early, middle, late] = continuations;
  for (const cleanup of [false, true]) {
    const protectedBody = `try {
      emit('body');
      if (route === 2) break L${late};
      if (route === 1) break L${middle};
      break L${early};
    } catch (error) {
      emit('handler', error);
      if (route === 3) break L${late};
      break L${middle};
    }`;
    const source = order.map((id, i) => {
      const prefix = (ends[i] ? '}\n' : '') + openings[i].map(target => `L${target}: {\n`).join('');
      if (id === anchor) return prefix + (cleanup ? `try {${protectedBody}} finally { emit('cleanup'); }\n` : protectedBody + '\n');
      if (id === late) return prefix + `return emit('suffix');\n`;
      if (id === middle) return prefix + `emit('middle');\n`;
      if (id === early) return prefix + `emit('early');\n`;
      return prefix + `emit('entry');\n`;
    }).join('');
    const execute = Function('route', 'emit', '"use strict";\n' + source);
    const lostExit = Function('route', 'emit', '"use strict";\n' + source.replace(`if (route === 2) break L${late};`, ''));
    const reference = (route, emit) => {
      emit('entry');
      let target;
      try {
        try {
          emit('body');
          target = route === 2 ? late : route === 1 ? middle : early;
        } catch (error) {
          emit('handler', error);
          target = route === 3 ? late : middle;
        }
      } finally {
        if (cleanup) emit('cleanup');
      }
      if (target === early) emit('early');
      if (target !== late) emit('middle');
      return emit('suffix');
    };
    for (const route of [0, 1, 2, 3]) {
      for (const first of [undefined, 'entry', 'body', 'handler', 'cleanup', 'early', 'middle', 'suffix']) {
        for (const second of [undefined, 'handler', 'cleanup', 'middle', 'suffix']) {
          const faults = new Map();
          if (first !== undefined) faults.set(first, undefined);
          if (second !== undefined) faults.set(second, {});
          const result = {};
          const observe = fn => {
            const trace = [];
            try {
              const value = fn(route, (name, payload) => {
                trace.push([name, payload]);
                if (faults.has(name)) throw faults.get(name);
                return result;
              });
              assert.equal(value, result);
              return {trace, returned: true};
            } catch (thrown) {
              assert.ok([...faults.values()].includes(thrown));
              return {trace, thrown};
            }
          };
          const expected = observe(reference);
          const actual = observe(execute);
          assert.deepEqual(actual, expected);
          assert.equal(actual.thrown, expected.thrown);
          ++nestedCases;
          if (route === 2 && first === undefined && second === undefined) {
            assert.notDeepEqual(observe(lostExit), expected);
            ++mutations;
          }
        }
      }
    }
  }
}
assert(nestedCases > 0);
console.log(JSON.stringify({graphs:rows.length,cases,nestedCases,mutations,peakDepth,scope:'forward layout and original edge events; not decompiler integration'}));
