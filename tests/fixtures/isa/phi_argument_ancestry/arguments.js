export function f(o, s, a) {
  return o.m({
    x: s.mode === 2 ? (a?.value?.x ?? 0) / 2.2 - 5 : (a?.value?.x ?? 0) / 2,
    y: s.mode === 2 ? (a?.value?.y ?? 0) / 1.7 + 2 : (a?.value?.y ?? 0) / 2
  });
}
