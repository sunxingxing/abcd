export function key(m, o, c) { return m.set('k', o[c.type ?? ''] ?? 'r'); }
export function sole(m, o, c) { return m.set(o[c ?? ''] ?? 'r'); }
export function deep(m, o, p, c) { return m.set(o[p[c ?? 'a'] ?? 'b'] ?? 'c'); }
export function sibling(m, x, o, c) { return m.set(x ?? 1, o[c ?? ''] ?? 'r', x); }
export function chained(m, o, c) { return m.set(o[c?.k ?? ''] ?? 'r'); }
export class Holder {
  constructor(m) { this.m = m; }
  put(o, c) { return this.m.set(o[c ?? ''] ?? this.fallback(c)); }
  fallback(c) { return [c]; }
}
