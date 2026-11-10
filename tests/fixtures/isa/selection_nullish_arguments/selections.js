export function direct(o, c, a, b) {
  return o.m((c ? a : b) ?? 'fallback');
}

export function readArms(o, c, a, b) {
  return o.m(1, (c ? a.x : b.y) ?? 2);
}

export function callArm(o, c, a) {
  return o.m((c ? a() : null) ?? 3, 4);
}

export function nestedCall(o, g, c, a, b) {
  return o.m(g((c ? a : b) ?? 5));
}

export function plain(c, a, b) {
  return (c ? a : b) ?? 6;
}
