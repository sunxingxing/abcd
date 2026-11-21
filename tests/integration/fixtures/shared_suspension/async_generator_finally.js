export async function* resume(choose, left, right, tail, cleanup) {
  let value;
  try {
    if (choose) {
      value = yield await left();
    } else {
      value = yield await right();
    }
  } finally {
    cleanup();
  }
  return tail(value);
}
