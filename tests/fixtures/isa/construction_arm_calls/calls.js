export function f(o, a, c) {
  return o.m(c ? {bottom: a.y ?? "0"} : undefined);
}
export function g(o, a, c) {
  return o.m({width: c ? {bottom: a.y ?? "0"} : undefined, color: a.z});
}
export function i(o, a, c) {
  return o.m({width: a.x ? {bottom: a.y ?? "0", right: a.z ?? "1"} : undefined});
}
export function j(o, a, c) {
  return o.m(c ? {first: a.y ? {bottom: a.z ?? "0"} : undefined} : undefined);
}
export function k(o, a, c) {
  return o.m(c ? {bottom: a.y ?? a.z} : undefined);
}
export function l(o, a, c) {
  const fallback = a.z;
  return o.m(c ? {bottom: a.y ?? fallback} : undefined);
}
// Expanding the outer field route must not publish the still-staged inner arm.
export function retainedConditionalFields(o, a, c) {
  const n = a.y?.p;
  return {width: a.x?.p ? {bottom: n ?? "1", right: a.z} : undefined};
}
