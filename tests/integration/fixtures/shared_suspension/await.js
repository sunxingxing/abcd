export async function resume(choose, left, right, tail) {
  let value;
  if (choose) {
    value = await left();
  } else {
    value = await right();
  }
  return tail(value);
}
