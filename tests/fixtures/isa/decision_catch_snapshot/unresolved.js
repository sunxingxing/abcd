export async function nested(o, flag) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); if (flag && (o.left.q || o.right.q)) return o.yes(v); return o.m(t ? 1 : 2); }
 catch (e) { return [v,e]; }
}
