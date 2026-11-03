// Conditional call operands followed by later observable operands of the same
// call, inside try bodies (explicit and the implicit async one).
export async function asyncCall(o, a) { return o.init(a.c ? 1 : 2, a.v); }
export async function asyncOptional(o, a) { o.init(a.c?.g(), a.v); return o.n; }
export async function asyncLogical(o, a) { return await o.init(a.c || 1, a.v, a.w); }
export async function asyncNested(o, a) { return o.p.init(a.c ? 1 : 2, o.q(a.v)); }
export function tryCall(o, a) { try { return o.init(a.c ? 1 : 2, a.v); } catch (e) { return e; } }
export function tryArray(o, a) { try { return [a.c ? 1 : 2, a.v]; } catch (e) { return e; } }
// Sibling conditional operands of one method call (normal and phased flow).
export function siblings(o, a) { return o.init(a.c ? 1 : 2, a.v ? 3 : 4); }
export function optionals(o, a) { return o.init(a.c?.g(), 0, a.w?.length); }
export async function asyncSiblings(o, a) { return o.init(a.c?.g(), a.v || 5); }
// Earlier observable operands before a selection (decorator lowering shape).
export async function asyncEarlier(o, a) { return o.init(a.v, a.w, a.c || 5); }
export function tryEarlier(o, a) { try { return o.init(a.v, a.c?.g()); } catch (e) { return e; } }
export async function asyncAround(o, a) { return o.init(a.v, a.c ? 1 : 2, a.w, a.c?.g()); }
