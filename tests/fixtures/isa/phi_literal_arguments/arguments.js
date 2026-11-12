export function f(o, a, c) {
  return c ? {bottom: o.m(a.y ?? 0)} : undefined;
}
export function g(o, a, c) {
  return c ? {bottom: o.m(a.y ?? 0), right: o.m(a.z ?? 1)} : undefined;
}
export function h(o, a, c) {
  return c ? [a?.y] : [];
}
