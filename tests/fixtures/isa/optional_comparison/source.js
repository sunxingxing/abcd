export function different(a, b) {
  if (!a || !b) return false;
  return a.id !== b.id || a.size?.width !== b.size?.width || a.size?.height !== b.size?.height;
}

export function matches(a, b) {
  if (!a || !b) return false;
  return a.id === b.id && a.size?.width === b.size?.width && a.size?.height === b.size?.height;
}
