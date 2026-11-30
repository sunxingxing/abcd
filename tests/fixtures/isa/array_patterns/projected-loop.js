export function read(rows, consume) {
  for (const row of rows) {
    const [first, second] = row.split(row.key);
    consume(first, second);
  }
}

export function choose(rows, predicate) {
  for (const row of rows) {
    const [first, second] = row.split(',');
    if (predicate(first, second)) return true;
  }
  return false;
}
