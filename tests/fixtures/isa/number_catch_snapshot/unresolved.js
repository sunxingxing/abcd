export async function observed(o, flag) {
 const t = typeof flag; let v = 0, i = 0;
 try { v = await o.start(); o.m(i++); return o.m(t ? i : 2); }
 catch(e) { return [v,e]; }
}
