export function attempt(target, first, make, read) {
  let saved;
  try {
    target.m(first(), saved = make());
  } catch (error) {
    return read(error, saved);
  }
  return saved;
}
