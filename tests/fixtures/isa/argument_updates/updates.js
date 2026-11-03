export function pair(s, i) {
  return s.charCodeAt(++i) + i;
}
export function scan(s) {
  let i = 0, n = 0;
  while (i < s.length) {
    const c = s.charCodeAt(i);
    if (c === 92) n += s.charCodeAt(++i);
    i++;
  }
  return n;
}
export function both(o, a, b) {
  return o.f(++a, --b) + a * b;
}
export function keyed(o, k, i) {
  return o[k](++i) - i;
}
