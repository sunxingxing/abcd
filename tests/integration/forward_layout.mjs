// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';import {execFileSync} from 'node:child_process';
const rows=execFileSync(process.argv[2],{encoding:'utf8',maxBuffer:16*1024*1024}).trim().split('\n').filter(x=>x.startsWith('{')).map(JSON.parse);
let closedArms=0,cases=0,mutations=0,peakDepth=0,trees=0,guards=0,joins=0,mixed=0,localJoins=0;
for(const row of rows.filter(row => !row.nested)){let source='"use strict"; exit: {\n',depth=0;
 const local = new Map(row.local ?? []), deferred = new Set();
 const bodies = new Map(row.closedArms ?? []), resume = [];
 const ends = new Map(row.trees ?? []), follows = new Map(row.guards ?? []), cuts = new Map(row.joins ?? []);
 for(let i=0;i<row.order.length;++i){const n=row.order[i];
  while (resume.length && resume.at(-1).stop === i) {
    source += `}else{edge(${resume.pop().edge});}`;
  }
  if(row.targets[n]!==null){source+='}\n';--depth;}
  for(const scope of row.openings[i]){source+=`L${row.scopes[scope][1]}: {\n`;++depth;peakDepth=Math.max(peakDepth,depth);}
  if (bodies.has(i)) {
    const stop = bodies.get(i);
    const inverted = row.edges[n][1][1] === row.order[i+1];
    const body = row.edges[n][inverted ? 1 : 0];
    const other = row.edges[n][inverted ? 0 : 1];
    assert.equal(body[1], row.order[i+1]);
    assert.equal(other[1], row.order[stop]);
    assert(!resume.length || stop <= resume.at(-1).stop);
    resume.push({stop,edge:other[0]});
    source += `node(${n});if(${inverted ? '!' : ''}choose(${n})){edge(${body[0]});`;
    ++closedArms;
    continue;
  }
  if (ends.has(i)) {
    const end = ends.get(i), cut = cuts.get(i);
    if (cut !== undefined) {
      assert.equal(row.order[end], cut);
      ++joins;
      if (row.order.slice(i,end).some(id => !row.edges[id].length)) ++mixed;
    }
    const pending = [n], remaining = new Set(row.order.slice(i,end));
    ++trees;
    for (let j = i + 1; j < end; ++j) assert.deepEqual(row.openings[j], []);
    // Reconstruct the arms from original edge identities. Assert that
    // no interior vertex was duplicated, skipped or labelled.
    while (pending.length) {
      let item = pending.pop();
      if (typeof item === 'object') {
        item = item.resume;
        assert(deferred.delete(item));
      }
      if (typeof item === 'string') { source += item; continue; }
      // The incoming edge was already emitted. The continuation is
      // emitted by the outer sequence, exactly once after either arm.
      if (item === cut || deferred.has(item)) continue;
      if (local.has(item)) {
        const resume = local.get(item);
        assert(!follows.has(item) && !deferred.has(resume) && remaining.has(resume));
        deferred.add(resume);
        pending.push({resume});
        ++localJoins;
      }
      assert(remaining.delete(item));
      if (item !== n) {
        assert.equal(row.targets[item], null);
      }
      source += `node(${item});`;
      const arcs = row.edges[item];
      if (!arcs.length) source += 'break exit;';
      else if (arcs.length === 1) pending.push(arcs[0][1], `edge(${arcs[0][0]});`);
      else {
        assert.equal(arcs.length, 2);
        if (follows.has(item)) {
          ++guards;
          const after = arcs[0][1] === follows.get(item) ? 0 : 1;
          assert.equal(arcs[after][1], follows.get(item));
          const arm = arcs[1-after];
          pending.push(arcs[after][1], `}edge(${arcs[after][0]});`, arm[1],
                       `if(${after ? '' : '!'}choose(${item})){edge(${arm[0]});`);
        } else {
          pending.push('}', arcs[1][1], `}else{edge(${arcs[1][0]});`,
                       arcs[0][1], `if(choose(${item})){edge(${arcs[0][0]});`);
        }
      }
    }
    assert.equal(remaining.size, 0);
    assert.equal(deferred.size, 0);
    i = end - 1;
    continue;
  }
  source+=`node(${n});\n`;const arcs=row.edges[n];
  if(!arcs.length){source+='break exit;\n';continue;}
  const emit=([e,t])=>`edge(${e});`+(t===row.order[i+1]?'':`break L${t};`);
  if(arcs.length===1)source+=emit(arcs[0])+'\n';else{assert.equal(arcs.length,2);source+=`if(choose(${n})){${emit(arcs[0])}}else{${emit(arcs[1])}}\n`;}
 }assert.equal(resume.length,0);assert.equal(depth,0);source+='}';const compiled=Function('node','edge','choose',source),mutantSource=source.replace(/break L\d+;/,'');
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
assert(mutations>0 && closedArms>0);
assert(trees>0 && guards>0 && joins>0 && mixed>0 && localJoins>0);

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
console.log(JSON.stringify({graphs:rows.length,cases,nestedCases,trees,guards,closedArms,joins,localJoins,mixed,mutations,peakDepth,scope:'forward layout and original edge events; not decompiler integration'}));
