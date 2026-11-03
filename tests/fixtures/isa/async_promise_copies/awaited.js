export async function f(a, b) {
  const v = await a();
  if (v === undefined) return b;
  return v;
}
