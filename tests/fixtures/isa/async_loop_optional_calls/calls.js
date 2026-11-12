// Independent oracle: optional calls in programs sharing a loop continuation.
export function sync(o,a) { while(o.active) { const x=a(); o.m?.(o.f(x)); } }
export async function loop(o,a) { while(o.active) { const x=await a(); o.m?.(o.f(x)); } }
export async function value(o,a) { while(o.active) { const x=await a(); o.m?.(x); } }
export async function continued(o,a) { while(o.active) { const x=await a(); if(!x) continue; o.m?.(o.f(x)); } }
export async function after(o,a) { while(o.active) { const x=await a(); o.m?.(o.f(x)); o.end(); } }
export async function stopping(o,a) { while(o.active) { const x=await a(); if(o.stop) break; o.m?.(o.f(x)); } }
export async function breaking(o,a) { while(o.active) { const x=await a(); o.m?.(o.f(x)); break; } }
export async function outer(o,a) { outer: while(o.active) { const x=await a(); while(o.inner) { o.m?.(o.f(x)); continue outer; } } }
export async function computed(o,a) { while(o.active) { const x=await a(); o[o.key]?.(o.f(x)); } }
export async function constructed(o,a) { while(o.active) { const x=await a(); o.m?.({value:o.f(x)}); } }
