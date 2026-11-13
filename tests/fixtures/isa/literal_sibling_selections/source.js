export function attempt(target, source) {
  return target.method({value: (source.first?.read() ?? 0) - (source.second?.read() ?? 0) + 1});
}
