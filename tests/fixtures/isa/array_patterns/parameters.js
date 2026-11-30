export function swap(left, right, observe) {
  if (right > left) [left, right] = [right, left];
  return observe(left, right);
}

export async function swapAfter(read, left, right, observe) {
  await read();
  if (right > left) [left, right] = [right, left];
  return await observe(left, right);
}
