// Conditions whose nested `||` / `&&` / `??` has an operand that is already
// available: its value selection has no evaluation block of its own.
export function andOr(a, b, c) { if (a && (b || c)) { return 1; } return 2; }
export function andOrMember(a, b, c) { if (a && (b.q || c)) { return 1; } return 2; }
export function memberAndOr(a, b, c) { if (a.p && (b || c)) { return 1; } return 2; }
export function andAnd(a, b, c) { if (a && (b.q && c)) { return 1; } return 2; }
export function orAnd(a, b, c) { if (a || (b.q && c)) { return 1; } return 2; }
export function nullishRight(a, b, c) { if (a.p && (b.q ?? c)) { return 1; } return 2; }
export function threeWay(a, b, c, d) { if (!a.p || !b.q || !(c.r || d)) { return 1; } return 2; }
export function compared(a, b, c, d) { if ((a > b && (b > c || d)) || a < c) { return 1; } return 2; }
export function loopCondition(a, b, c, body) {
  let n = 0;
  while (a.p && (b.q || c) && n < 3) { body(n); n += 1; }
  return n;
}
export function elseBranch(a, b, c) {
  if (a && (b.q || c)) { return 'then'; } else if (b.q && (a || c)) { return 'else-if'; }
  return 'else';
}
export function assigned(a, b, c) {
  let x = 0;
  if (a && (b.q || c)) { x = 1; }
  return x;
}
export function tryCondition(a, b, c) {
  try { if (a.p && (b.q || c)) { return 1; } return 2; } catch (e) { return e.name; }
}
export async function asyncCondition(a, b, c) {
  await a;
  if (a.p && (b.q || c)) { return 1; }
  return 2;
}
