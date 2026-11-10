export function mapped(o, a) {
  return o.m(new Map([['K', a ? 't' : 'f']]));
}

export function wrapped(o, a, b) {
  return o.m(wrap([[a ? 1 : 2], [b ?? 3]]));
}

export function merged(o, v, a) {
  return o.merge(v.ext(), new Map([['K', a.id ?? '']]));
}
