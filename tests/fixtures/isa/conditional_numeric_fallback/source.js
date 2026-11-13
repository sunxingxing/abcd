export function attempt(target, source) {
  return target.method(source?.flag ? {value: source.value ?? 0} : undefined);
}
