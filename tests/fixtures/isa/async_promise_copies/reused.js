export async function f(a, b) {
  const t = 1 + a;
  const v = await b(t);
  return t + v;
}
