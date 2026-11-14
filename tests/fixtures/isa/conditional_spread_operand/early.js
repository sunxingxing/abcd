// Equivalent values, with the selection evaluated before the private array.
export function optional(value) {
  const selected = value === undefined ? [] : value;
  return [...selected];
}
export function chosen(flag, left, right, tail) {
  const selected = flag ? left() : right();
  return [0, ...selected, tail()];
}
