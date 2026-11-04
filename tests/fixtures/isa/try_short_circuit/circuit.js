export function both(s, L, W, E) {
  const o = {};
  try {
    if (s && s.length) { L(o); } else { W(o); }
  } catch (e) {
    E(e);
  }
  return o;
}
export function either(s, t, L, W, E) {
  try {
    if (s || t.ok) { L(s); } else { W(t); }
  } catch (e) {
    E(e);
  }
  return 1;
}
export function triple(a, b, c, L, W) {
  let r = 'none';
  try {
    if (a && b.x && c()) { r = L(); } else { r = W(); }
  } catch (e) {
    r = 'caught:' + e.message;
  }
  return r;
}
