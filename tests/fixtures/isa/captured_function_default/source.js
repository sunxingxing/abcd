export function attempt(a, b, c, f = () => a) {
  return next => { a = next; return f(a, b, c); };
}
