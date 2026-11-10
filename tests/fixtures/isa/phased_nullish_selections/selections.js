export async function short(o, p) {
  return o.m((p.a || p.b) ?? 'd');
}

export async function optional(o, p) {
  return o.m(1, p.a?.size ?? 'none');
}

export async function wrapped(o, p) {
  return o.m(String(p.a?.size ?? ''));
}

export async function literal(o, p) {
  return o.m('k', p.a ?? 1);
}

export async function parameter(o, p, d) {
  return o.m(p.b ?? d);
}
