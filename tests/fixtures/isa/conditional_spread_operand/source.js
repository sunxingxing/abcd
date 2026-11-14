export function optional(value) {
  return [...(value === undefined ? [] : value)];
}
export function chosen(flag, left, right, tail) {
  return [0, ...(flag ? left() : right()), tail()];
}
