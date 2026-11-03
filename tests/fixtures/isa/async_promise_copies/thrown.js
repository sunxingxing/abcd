export async function f(a) {
  if (a === undefined) return 1;
  throw a;
}
