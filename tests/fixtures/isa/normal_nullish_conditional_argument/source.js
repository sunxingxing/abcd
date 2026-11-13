export function attempt(target, source, fallback, other, alternate) {
  return target.method((source.field ?? fallback.field) === other.field ? '' : alternate.field);
}
