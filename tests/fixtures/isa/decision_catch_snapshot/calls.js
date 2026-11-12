export async function and(o, flag) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); if (flag && o.left.q) return o.yes(v); return o.m(t ? 1 : 2); }
 catch (e) { return [v,e]; }
}
export async function or(o, flag) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); if (flag || o.left.q) return o.yes(v); return o.m(t ? 1 : 2); }
 catch (e) { return [v,e]; }
}
