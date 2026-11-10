export async function short(o, p) {
  return o.m((p.a || p.b) ?? 'd');
}

export async function optional(o, p) {
  return o.m(1, p.a?.size ?? 'none');
}

export async function wrapped(o, p) {
  return o.m(String(p.a?.size ?? ''));
}
