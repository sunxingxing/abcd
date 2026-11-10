export async function direct(o, p) {
  return o.m(wrap(p.a || p.b));
}

export async function optional(o, p) {
  return o.m(wrap(p.a?.size), 1);
}

export async function conditional(o, c, p) {
  return o.m(2, wrap(c ? p.a : p.b));
}

export async function nested(o, p) {
  return o.m(wrap(twice(p.a ?? p.b)));
}

export function guarded(o, p) {
  try {
    return o.m(wrap(p.a && p.b));
  } catch (e) {
    return 'caught ' + e.constructor.name;
  }
}

export async function awaited(o, p) {
  const v = await o.m(wrap(p.a || p.b));
  return v;
}
