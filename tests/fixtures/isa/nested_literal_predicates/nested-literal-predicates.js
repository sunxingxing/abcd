export function nestedArray(o, a) {
  return o.f(a.first ? (a.data === {n: 1, v: [a.take()]} ? a.same : 2) : 3);
}
export function nestedObject(o, a) {
  return o.f(a.first ? (a.data === {n: 1, v: {...a.take()}} ? a.same : 2) : 3);
}
export function shortCircuit(o, a) {
  return o.f(a.first && a.data === {n: 1, v: [], other: {}} ? a.same : a.other);
}
export function callPredicate(o, a) {
  return o.f(a.first ? (a.test({n: 1, v: [a.take()]}) && a.follow() ? a.same : 2) : 3);
}
export function earlierLiteral(o, a) {
  const saved = {n: 1, v: [a.take()]};
  return o.f(a.first ? (a.data === saved ? a.same : 2) : 3);
}
