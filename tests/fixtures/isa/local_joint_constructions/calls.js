export function object(o, a, c) {
  return o.m(c ? {bottom: a?.y ?? "0"} : undefined);
}
export function nested(o, a, c) {
  return o.m({width: c ? {bottom: a?.y ?? "0"} : undefined, color: a.z});
}
export function array(o, a, c) {
  return o.m(c ? [a?.y ?? "0"] : []);
}
export function fields(o, a, c) {
  return o.m(c ? {bottom: a?.y ?? "0", right: a?.z ?? "1"} : undefined);
}
export function guarded(o, a, c) {
  return o.m({width: a?.x ? {bottom: a?.y ?? "0"} : undefined, color: a.z});
}
export function retained(o, a, c) {
  const fallback = a.z;
  return o.m(c ? {bottom: a?.y ?? fallback} : undefined);
}
export function directGuarded(o, a, c) {
  return o.m(a?.x ? {bottom: a?.y ?? "0"} : undefined);
}
export function partialKeep(o, a, c) {
  const value = c ? a.z : a?.y ?? undefined;
  return o.m(value ?? "");
}
export function snapshot(o, a, c) {
  return o.m(c ? {bottom: (a?.y || a.z)?.p} : undefined);
}
export function mixedDomains(o, a, c) {
  return o.m({width: c ? {bottom: a?.y ?? "0"} : undefined,
    color: c ? a.z : a?.z ?? ""});
}

export function callDependency(o,a,c) {
  return o.m({title:a.y||'', data:[a.z], selected:[Number(a.x||'0')||0], loop:false});
}
