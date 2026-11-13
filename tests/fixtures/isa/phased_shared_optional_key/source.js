export function attempt(target, source, other, tail, first) {
  try {
    target.method(first ?? '', source?.items?.[0]?.name ?? '', tail.field);
    return other[0];
  } catch (error) { return error; }
}
