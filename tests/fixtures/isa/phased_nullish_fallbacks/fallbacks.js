export function sole(o, a, b) {
  try { return o.m(a ?? b); } catch (e) { return ['caught', e instanceof TypeError ? 'TypeError' : e.message]; }
}
export function second(o, a, b) {
  try { return o.m(1, a ?? b, 2); } catch (e) { return ['caught', e instanceof TypeError ? 'TypeError' : e.message]; }
}
export function both(o, a, b, c) {
  try { return o.m(a ?? b, b ?? c); } catch (e) { return ['caught', e instanceof TypeError ? 'TypeError' : e.message]; }
}
export async function later(o, a, b) { return o.m(a ?? b); }
export async function awaited(o, p, a, b) {
  const v = await p;
  return o.m(v, a ?? b);
}
export function assigned(a, b) {
  try { const v = a ?? b; return [v]; } catch (e) { return 0; }
}
