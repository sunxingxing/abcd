// for...of nested directly inside for...of: acquisition, advance and close
// order of both iterators, with the inner protocol's exits reaching the outer.
export function pairs(xs, visit) {
  for (const x of xs) { for (const y of x.ys) { visit(x, y); } }
}
export function threeDeep(xs, visit) {
  for (const x of xs) { for (const y of x.ys) { for (const z of y.zs) { visit(z); } } }
}
export function sequential(xs, visit) {
  for (const x of xs) {
    for (const y of x.ys) { visit('first', y); }
    for (const y of x.zs) { visit('second', y); }
  }
}
export function statementsAround(xs, visit) {
  for (const x of xs) {
    visit('before', x.id);
    for (const y of x.ys) { visit('item', y); }
    visit('after', x.id);
  }
}
export function innerOfOuterValue(xs, visit) {
  let total = 0;
  for (const x of xs) { for (const y of x.ys) { total += y; visit(total); } }
  return total;
}
export function closures(xs, visit) {
  const kept = [];
  for (const x of xs) { for (const y of x.ys) { kept.push(() => y); visit(y); } }
  return kept.map((read) => read()).join();
}
export function continued(xs, visit) {
  for (const x of xs) {
    for (const y of x.ys) {
      if (y % 2) { continue; }
      visit('even', y);
    }
  }
}
export function localInInner(xs, visit) {
  for (const x of xs) { for (const y of x.ys) { const twice = y * 2; visit(twice); } }
}
