export function* delegate(iterable, hooks) {
  try {
    yield* iterable;
  } catch (error) {
    hooks.report(error);
  }
}
