export function objectArgument(init, target, first, make) {
  let saved = init();
  try {
    target.field({first: first()}, saved = make());
    return saved;
  } catch (error) {
    return [error, saved];
  }
}

export function nestedArray(init, target, first, make) {
  let saved = init();
  try {
    target.field({first: [first(), first()]}, saved = make());
    return saved;
  } catch (error) {
    return [error, saved];
  }
}
