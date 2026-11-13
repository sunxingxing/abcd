export function attempt(target, source) {
  return target.method(source.a > 0
    ? (1 / source.a) * (source.b > 0 ? (source.b - 1) * 2 : 0) / 2
    : 0);
}
