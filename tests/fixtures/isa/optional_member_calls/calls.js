// Optional member calls `o.m?.(...)`: the member read happens once, a nullish
// callee short-circuits to undefined, otherwise the call keeps receiver o.
export function plain(o, a) { return o.m?.(a); }
export function statement(o, a) { o.m?.(a, a); return 'done'; }
export function nested(o, a) { return o.p.m?.(a); }
export function computed(o, a) { return o[a.key]?.(a.v); }
export function chained(o, a) { return o.m?.(a).x; }
export function called(o, a) { return o.m?.(a)(1); }
export function method(o, a) { return o.m?.(a).n(2); }
export function list(o, a) { return [o.m?.(a), o.k?.()]; }
class Base { n(a) { return ['base', this.tag, a]; } }
export class Derived extends Base {
  constructor() { super(); this.tag = 'derived'; }
  viaSuper(a) { return super.n?.(a); }
  viaThis(a) { return this.n?.(a); }
}

// The optional call keeps the identity produced by the assignment/copy, even
// though its member base and suppressed receiver have different SSA results.
export function assigned(o, a) { return (o = o.p).m?.(a); }
export function retained(o, a) { const result = (o = o.p).m?.(a); return [o, result]; }
export function selected(o, a) { return (o = a.v ? o.p : o).m?.(a); }
