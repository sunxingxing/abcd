export function ordinaryBefore(xs, ys, visit) {
  try { visit(); } catch (error) { visit(error); }
  for (const x of xs) for (const y of ys(x)) {
    if (visit(x, y)) return y;
  }
}

export function ordinaryAfter(xs, ys, visit) {
  outer: for (const x of xs) for (const y of ys(x)) {
    if (visit(x, y)) break outer;
  }
  try { return visit(); } catch (error) { return visit(error); }
}
