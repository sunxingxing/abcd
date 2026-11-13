export function attempt(target, source, seed, other) {
  const saved = seed ?? '';
  try {
    let object;
    try { object = target.parse(); }
    catch (error) { object = target.fallback; }
    object.field = target.method(seed ?? '', source?.items?.[0]?.name ?? '', object.code);
    object.next = source?.items?.[0]?.name;
    return other[0];
  } catch (error) { return saved; }
}
