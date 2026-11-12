export function format(o, a, b, x, args) {
  return o.m(a, b, [x, ...args].join(' '));
}

export async function later(o, a, b, x, args) {
  return o.m(a, b, [x, ...args].join(' '));
}

export function guarded(o, a, b, x, args) {
  try { return o.m(a, b, [x, ...args].join(' ')); }
  catch (e) { return e.name; }
}

export function direct(o, a, b, x, args) {
  return o.m(a, b, [x, ...args]);
}

export function nested(o, a, b, x, args) {
  return o.m(a, b, [x, ...args].slice(1).join('-'));
}

export function copied(o, a, b, x, args) {
  const items = [x, ...args];
  return o.m(a, b, items.join(' '));
}

export function shared(o, a, b, x, args) {
  const items = [x, ...args];
  o.mark(items);
  return o.m(a, b, items.join(' '));
}

export function stored(o, a, b, x, args) {
  o.target.value = [x, ...args];
  return 'result';
}

export async function storedLater(o, a, b, x, args) {
  o.target.value = [x, ...args];
  return 'result';
}

export function storedGuarded(o, a, b, x, args) {
  try {
    o.target.value = [x, ...args];
    return 'result';
  } catch (e) { return e.name; }
}
