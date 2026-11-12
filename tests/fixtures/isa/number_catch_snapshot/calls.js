export async function loop(o, flag, count) {
 const t = typeof flag; let v = 0;
 try { v = await o.start(); for (let i = 0; i < count; i++) o.m(t ? i : 2); return v; }
 catch(e) { return [v,e]; }
}
export async function post(o, flag) {
 const t = typeof flag; let v = 0, i = 0;
 try { v = await o.start(); i++; return o.m(t ? i : 2); }
 catch(e) { return [v,e]; }
}
