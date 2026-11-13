export function capture(head, ...items) {
  return () => [head, items];
}

export function captureTry(head, ...items) {
  try {
    return () => [head, items];
  } catch (error) {
    throw error;
  }
}
