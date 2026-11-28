export async function nullishReceiver(outer, source, fallback) {
  return await outer.f((source.value ?? fallback).inner());
}

export function caughtReceiver(outer, source, fallback) {
  try {
    return outer.f((source.value ?? fallback).inner());
  } catch (error) {
    return error;
  }
}

export async function computedReceiver(outer, source, fallback, key) {
  return await outer.f((source.value ?? fallback)[key()]());
}

export async function distinctFallbacks(outer, source, fallback, other) {
  const value = source.value;
  return await outer.f((value === null ? fallback : value === undefined ? other : value).inner());
}

export async function threeOutcomes(outer, source, fallback) {
  const value = source.value;
  return await outer.f((value === null || value === undefined || value === false ? fallback : value).inner());
}
