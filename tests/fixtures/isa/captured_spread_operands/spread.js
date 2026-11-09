// Array and call spreads of a captured, initialized binding: the TDZ check is
// paired with its read, and closures may rebind the variable between uses.
export function arraySpread(b, change) { let T = b; const set = (v) => { T = v; }; change(set); return [1, ...T]; }
export function middleSpread(b, change, f) { let T = b; const set = (v) => { T = v; }; change(set); return [f(1), ...T, f(2)]; }
export function twoSpreads(b, change) { let T = b; const set = (v) => { T = v; }; change(set); return [...T, 9, ...T]; }
export function callSpread(o, b, change) { let T = b; const set = (v) => { T = v; }; change(set); return o.m(...T); }
export function argsAround(o, b, change, f) { let T = b; const set = (v) => { T = v; }; change(set); return o.m(f(1), ...T, f(2)); }
export function memberOfBinding(o, b, change) { let T = b; const set = (v) => { T = v; }; change(set); return o.m(...T.items); }
export function reassignedInBetween(b, c, f) { let T = b; const set = () => { T = c; }; return [f(set), ...T]; }
export function plainCall(g, b, change) { let T = b; const set = (v) => { T = v; }; change(set); return g(...T); }
