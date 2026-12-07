export function select(values, target, argument) {
  for (const item of values) {
    if (!item) continue;
    target.m?.(argument(item));
    return item;
  }
  return null;
}

export function reject(values, target, argument) {
  for (const item of values) {
    if (!item) continue;
    target.m?.(argument(item));
    throw item;
  }
  return null;
}

export function finish(item, target, argument, cleanup) {
  try {
    target.m?.(argument(item));
    return item;
  } finally {
    cleanup();
  }
}
