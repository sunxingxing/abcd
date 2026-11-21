export function choose(iterable, stop, log, first, second, third) {
  const captured = () => first;
  let a = first;
  let b = second;
  let c = third;
  for (const key of iterable) {
    if (stop(key)) {
      a = key;
      b = second;
      c = third;
      break;
    }
    if (key === second) {
      c = key;
      a = third;
      break;
    }
    const old = a;
    a = b;
    b = c;
    c = old;
    log(key);
  }
  log(a, b, c, captured());
  return a;
}
