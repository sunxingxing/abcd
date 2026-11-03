// Logical selections whose left test es2abc emits as ISFALSE with the
// opposite jump (the same truth test as ISTRUE).
export function guard(o, a) { if (!a.q || (o[a.q] && a.d[a.q])) return 'early'; return 'late'; }
export function prefix(o, a) { return a.p && a.p.startsWith('h'); }
export function negated(o, a) { const v = !a.q && o.flag; return v ? 'yes' : 'no'; }
export function nested(o, a) { if (a.x && a.y.m(1) || o.z) return a.x; return 0; }
