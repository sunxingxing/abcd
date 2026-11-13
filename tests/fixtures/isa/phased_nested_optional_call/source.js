export function attempt(target, source, key, tail, first) {
  try {
    return target.method(first, source?.items?.[key]?.name ?? "", tail.field);
  } catch (error) {
    return error;
  }
}
