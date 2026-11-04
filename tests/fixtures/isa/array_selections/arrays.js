export function pair(o) {
  return [o.a, o.id ?? ''];
}
export function single(o) {
  return [o.id ?? 'none'];
}
export function choose(o, f) {
  const xs = [o.a ? o.b : o.c, f(o)];
  return xs;
}
export function many(o) {
  return [o.x || 0, o.y && o.z, o.w ?? null];
}
