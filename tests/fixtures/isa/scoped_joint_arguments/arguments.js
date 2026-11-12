export function f(o, a) {
  return o.m(a.x ? a.x?.y ?? "0" : undefined);
}
export function field(o, a) {
  return o.m({width: a.x ? a.x?.y ?? "0" : undefined, color: a.z});
}
export function statement(o, a) {
  if (o?.types.m(a?.x ?? "")) return 1;
  return 0;
}
