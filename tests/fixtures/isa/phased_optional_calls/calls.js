export async function direct(o, v) {
  o.cb?.(v);
  return 1;
}

export async function value(o, a, b) {
  return o.cb?.(a, b);
}

export function guarded(o, v) {
  try {
    return o.p.cb?.(v);
  } catch (e) {
    return 'caught ' + e.constructor.name;
  }
}

export async function computed(o, k, v) {
  const r = o[k]?.(v);
  return r;
}

export async function argument(o, p) {
  return g(o.cb?.(p.x));
}

export async function twice(o, v) {
  o.cb?.(v);
  o.cb?.(v);
}
