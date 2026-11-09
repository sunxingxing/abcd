export function sum(o, a, b) { return o.m(a?.p + b?.q); }
export function text(o, a, c) { return o.m('s' + (a?.p ?? 'x') + 't' + (c ?? 'y')); }
export function either(o, a) { return o.m(a.l?.p || a.r?.q); }
export function pair(o, a, b) { return o.m(a?.p ?? 1, b?.q + a?.r); }
export function chained(o, a, b) { return o.m(a?.p ?? b?.q); }
