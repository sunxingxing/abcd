export function scan(items, visit, mode) {
  let rounds = 0;
  outer: while (rounds < 3) {
    rounds++;
    for (const item of items) {
      const copy = item;
      if (!copy) return copy;
      visit(copy);
      if (mode === 'inner') break;
      break outer;
    }
  }
  return rounds;
}
