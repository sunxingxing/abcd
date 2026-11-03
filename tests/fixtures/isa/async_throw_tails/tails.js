export async function check(svc, a, b) {
  if (svc != null) {
    const r = svc.r("check", a, b);
    if (r.invoked) return r.result;
  }
  throw new Error("not implemented");
}
export async function rethrow(x) {
  const v = await x;
  if (v > 1) return v * 2;
  throw new Error("small " + v);
}
export async function swallow(a, b, c) {
  try { await a(); await b(c); } catch {}
}
export async function recover(a, b) {
  let n = 0;
  try { n = await a(); await b(n); } catch { n = -1; }
  return n;
}
