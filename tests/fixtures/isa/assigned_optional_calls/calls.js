// Independent source oracle: optional calls whose object construction leaves
// the call result represented by a statement-level merged binding.
export function plain(o, a) { return o.m?.({value:a()}); }
export function nested(o, a) { return o.child?.m?.({value:a()}); }
export function closure(o, a) { return o.child?.m?.({callback:()=>a()}); }
export function computed(o, a) { return o.child?.[a()]?.({value:a()}); }
export function chained(o, a) { return o.child?.m?.({value:a()}).value; }
export function two(o, a) { return o.child?.m?.({value:a()}, {value:a()}); }
export function array(o, a) { return o.child?.m?.([{value:a()}]); }
export function statement(o, a) { o.child?.m?.({value:a()}); return 'done'; }
