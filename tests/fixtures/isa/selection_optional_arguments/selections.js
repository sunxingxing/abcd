export function direct(o, c, a, b) {
  return o.m((c ? a : b)?.size);
}

export function deep(o, a, b) {
  return o.m(1, (a || b)?.x.size);
}

export function method(o, a, b) {
  return o.m((a && b)?.f(2));
}

export function element(o, a, b, k) {
  return o.m([3, (a || b)?.[k]]);
}

export function negated(o, c, a, b) {
  return o.m(!(c ? a : b)?.x);
}

export function chosen(o, a, b) {
  return o.m((a || b)?.x ? 4 : 5);
}

export function chained(o, a, b, d, e) {
  return o.p.m((a || b)?.x).n((d ?? e)?.size);
}

export function plain(a, b) {
  return (a || b)?.size;
}

export async function directAsync(o, c, a, b) {
  return o.m((c ? a : b)?.size);
}

export function methodTry(o, a, b) {
  try {
    return o.m((a || b)?.f(6));
  } catch (e) {
    return 'caught ' + e.constructor.name;
  }
}

export async function chainedAsync(o, a, b, d, e) {
  return o.p.m((a || b)?.x).n((d || e)?.size);
}

export function negatedTry(o, c, a, b) {
  try {
    return o.m(!(c ? a : b)?.x);
  } catch (e) {
    return 'caught ' + e.constructor.name;
  }
}
