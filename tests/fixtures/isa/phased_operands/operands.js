// Conditional call operands followed by later observable operands of the same
// call, inside try bodies (explicit and the implicit async one).
export async function asyncCall(o, a) { return o.init(a.c ? 1 : 2, a.v); }
export async function asyncOptional(o, a) { o.init(a.c?.g(), a.v); return o.n; }
export async function asyncLogical(o, a) { return await o.init(a.c || 1, a.v, a.w); }
export async function asyncNested(o, a) { return o.p.init(a.c ? 1 : 2, o.q(a.v)); }
export function tryCall(o, a) { try { return o.init(a.c ? 1 : 2, a.v); } catch (e) { return ['caught', e.constructor.name, e.message]; } }
export function tryArray(o, a) { try { return [a.c ? 1 : 2, a.v]; } catch (e) { return ['caught', e.constructor.name, e.message]; } }
// Sibling conditional operands of one method call (normal and phased flow).
export function siblings(o, a) { return o.init(a.c ? 1 : 2, a.v ? 3 : 4); }
export function optionals(o, a) { return o.init(a.c?.g(), 0, a.w?.length); }
export async function asyncSiblings(o, a) { return o.init(a.c?.g(), a.v || 5); }
