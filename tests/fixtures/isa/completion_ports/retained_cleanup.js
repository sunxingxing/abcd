export function run(items, actions) {
  try {
    for (const item of items) {
      if (actions.test(item)) return actions.value(item);
    }
    actions.exhausted();
  } finally {
    actions.cleanup();
  }
  return actions.done();
}
