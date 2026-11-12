export function mixed(o, a) {
  return o.m(a.x || (a.y && a.z) ? undefined : {value: a.arm}, {after: a.after});
}
export function opposite(o, a) {
  return o.m(a.x && (a.y || a.z) ? {value: a.arm} : undefined, {after: a.after});
}
export function compared(o, a) {
  return o.m(a.x == undefined || (a.f() == null && a.g() == null) ? undefined : {value: () => a.arm}, {after: a.after});
}
export function wrapped(o, a) {
  return o.m('before', a.x || (a.y && a.z) ? () => a.arm : null, a.after);
}
export function shared(o, a) {
  const value = a.x || (a.y && a.z);
  return o.m(value ? {value: a.arm} : undefined, value);
}
export function both(o, a) {
  return o.m(a.x || (a.y && a.z) ? {value: a.arm} : {value: a.other}, a.after);
}
