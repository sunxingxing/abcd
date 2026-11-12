export async function multiple(o, flag) {
 const t = typeof flag; let v = 0, w = 0;
 try { v = await o.start(); w = await o.start(); if (flag && o.left.q) return o.yes(v + w); return o.m(t ? 1 : 2); }
 catch (e) { return [v,w,e]; }
}
