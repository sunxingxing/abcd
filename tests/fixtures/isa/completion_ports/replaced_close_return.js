export function replaceReturn(items, actions) {
  try {
    for (const item of items) {
      try {
        if (actions.stop(item)) return actions.result(item);
        actions.step(item);
      } catch (error) {
        return actions.recover(error);
      }
    }
    return actions.end();
  } finally {
    return actions.cleanup();
  }
}

export function replaceWithThrow(items, actions) {
  try {
    for (const item of items) {
      try {
        if (actions.stop(item)) return actions.result(item);
        actions.step(item);
      } catch (error) {
        return actions.recover(error);
      }
    }
    return actions.end();
  } finally {
    throw actions.cleanup();
  }
}
