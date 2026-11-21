export function* resume(choose, left, right, tail) {
  let value;
  if (choose) {
    value = yield left();
  } else {
    value = yield right();
  }
  return tail(value);
}
