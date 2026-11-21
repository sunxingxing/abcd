export function* resume(choose, left, right, tail, cleanup) {
  let value;
  try {
    if (choose) {
      value = yield left();
    } else {
      value = yield right();
    }
  } finally {
    cleanup();
  }
  return tail(value);
}
