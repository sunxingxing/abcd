export function capture(head, ...items) {
  return () => [head, items];
}
