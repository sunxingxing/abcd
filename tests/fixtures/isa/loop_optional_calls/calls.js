// Independent oracle: optional calls in programs sharing a loop continuation.
export function sync(o,a) { while(o.active) { const x=a(); o.m?.(o.f(x)); } }
export function loop(o,a) { while(o.active) { const x=a(); o.m?.(o.f(x)); } }
export function value(o,a) { while(o.active) { const x=a(); o.m?.(x); } }
export function continued(o,a) { while(o.active) { const x=a(); if(!x) continue; o.m?.(o.f(x)); } }
export function after(o,a) { while(o.active) { const x=a(); o.m?.(o.f(x)); o.end(); } }
export function stopping(o,a) { while(o.active) { const x=a(); if(o.stop) break; o.m?.(o.f(x)); } }
export function breaking(o,a) { while(o.active) { const x=a(); o.m?.(o.f(x)); break; } }
export function outer(o,a) { outer: while(o.active) { const x=a(); while(o.inner) { o.m?.(o.f(x)); continue outer; } } }
export function computed(o,a) { while(o.active) { const x=a(); o[o.key]?.(o.f(x)); } }
export function constructed(o,a) { while(o.active) { const x=a(); o.m?.({value:o.f(x)}); } }
