export function deferred(key, consume) {
  let length = key.length;
  if (!length) key = [length++];
  return consume(key, length);
}

export function eager(value, consume) {
  const array = [value++];
  return consume(array, value);
}
