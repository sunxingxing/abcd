export async function single(o, x) {
  return o.m(await x.f());
}

export async function later(o, x) {
  return o.m(1, await x);
}

export async function first(o, x) {
  return o.m(await x, 2);
}

export async function guarded(o, x) {
  try {
    return o.m(await x.f());
  } catch (e) {
    return "caught " + e.constructor.name;
  }
}

export async function nested(o, x) {
  o.k(o.m(await x));
  return 1;
}

export async function store(o, x) {
  o.target.value = await x;
  return 1;
}
