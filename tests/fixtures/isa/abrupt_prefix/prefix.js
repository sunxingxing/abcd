export function toBool(v, eq) {
  if (typeof v === 'boolean') return v;
  if (typeof v === 'number') return v === 1;
  if (typeof v === 'string') {
    if (v.length == 0) return null;
    if (eq('true', v)) return true;
    if (eq('false', v)) return false;
  }
  return null;
}
export function guard(v, g) {
  if (v.s) {
    if (v.n) return 'n';
    if (g(v)) return 'g';
  }
  return 'end';
}
export function chain(v) {
  if (v.a && v.b) return 1;
  if (v.a && (v.b ? v.c : v.d)) return 2;
  return 3;
}
export function loop(v, g) {
  let n = 0;
  while (v.s > 0) {
    if (v.n) break;
    if (g(v)) { v.s = v.s - 2; continue; }
    v.s = v.s - 1;
    n = n + 1;
  }
  return n;
}
