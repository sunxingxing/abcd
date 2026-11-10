export async function chain(o, a) {
  return o.m(a?.b?.c);
}

export async function member(o, a) {
  return o.m(1, a?.b.c?.d);
}

export function guarded(o, a) {
  try {
    return o.m(a?.b?.c);
  } catch (e) {
    return 'caught ' + e.constructor.name;
  }
}
