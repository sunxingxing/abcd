export async function pure(o, make, flag) {
  const t = typeof flag;
  let v = 0;
  try { v = await make(); return o.m(t ? 1 : 2); }
  catch (e) { return [v, e]; }
}
export async function direct(o, make) {
  let v = 0;
  try { v = await make(); return o.m(this.q); }
  catch (e) { return [v, e]; }
}
export async function repeated(o, make, count) {
  let v = 0;
  try { for (let i = 0; i < count; i++) { v = await make(); o.m(v); } return v; }
  catch (e) { return [v, e]; }
}
