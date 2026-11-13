export async function nested(o, flag) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); if (flag && (o.left.q || o.right.q)) return o.yes(v); return o.m(t ? 1 : 2); }
 catch (e) { return [v,e]; }
}
export async function dual(o, flag) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); if (flag || (o.left.q && o.right.q)) return o.yes(v); return o.m(t ? 1 : 2); }
 catch (e) { return [v,e]; }
}
export async function composed(o, flag) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); if (flag && ((o.left.q + 1) || (o.right.q + 2))) return o.yes(v); return o.m(t ? 1 : 2); }
 catch (e) { return [v,e]; }
}
export async function optional(o, flag) {
 let v = 0;
 try { v = await o.start(); const target = o.target; v = target?.m(flag); o.after(v); return v; }
 catch (e) { return [v,e]; }
}
