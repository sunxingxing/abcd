// Late selection without buffered-prefix cursor reads before the join.
export function optional(value) {
  return [...(value === undefined ? [] : value)];
}
export function chosen(flag, left, right, tail) {
  const selected = flag ? left() : right();
  return [0, ...selected, tail()];
}
