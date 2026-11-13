export function before(o, x) {
  const result = o.m(x = x + 1);
  return [x + result.length, result];
}
export function after(o, x) {
  const result = o.m(x = x + 1);
  return [result.length + x, result];
}
export function nested(o, x) {
  const result = o.m(o.arg, x = x + 1);
  const length = x + result.length;
  return [o.n(length, result), x, result];
}
export function internal(o, x) {
  const result = o.m(x = x + 1, x);
  return [result.length, result];
}
export function compound(o, x) {
  const first = o.m(x = x + 1);
  const second = o.n(x, first.length);
  return [x + second.length, first, second];
}
