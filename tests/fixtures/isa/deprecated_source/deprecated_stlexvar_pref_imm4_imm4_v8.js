export function f(a) {
  let x = a;
  const g = () => x;
  return g();
}
