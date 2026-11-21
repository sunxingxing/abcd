export async function resume(choose, left, right, tail) {
  let value;
  try {
    if (choose) {
      value = await left();
    } else {
      value = await right();
    }
  } catch (error) {
    value = error;
  }
  return tail(value);
}
