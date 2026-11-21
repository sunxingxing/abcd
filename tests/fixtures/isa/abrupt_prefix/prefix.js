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
export function comparison(o) {
  if (o.a || (o.key === o.ref.tag && !(o.first === o.second && o.third === o.fourth && o.fifth === o.sixth))) {
    return o.yes();
  }
  return o.no();
}
export function comparedValue(o) {
  if (o.a || (o.b || o.c) || ((o.key === o.ref.tag && !(o.first === o.second && o.third === o.fourth && o.fifth === o.sixth)) === o.flag)) {
    return o.yes();
  }
  return o.no();
}
