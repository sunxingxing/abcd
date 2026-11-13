export function attempt(left, right, flag) {
  let object;
  try { object = left(); }
  catch (error) { object = right; }
  return object.method(left, right, flag, 4);
}
