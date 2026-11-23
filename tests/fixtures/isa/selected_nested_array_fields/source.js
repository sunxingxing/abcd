export function buildMap(owner, runtime, value) {
  return new Map([
    [0, 'fixed'],
    [1, owner.detail?.title ?? ''],
    [2, owner.header.extra?.title ?? ''],
    [3, runtime.get(value?.label ?? '') ?? ''],
  ]);
}

export function construct(owner, runtime, value) {
  return new owner.Factory(owner.first, [
    [0, 'fixed'],
    [1, owner.detail?.title ?? ''],
    [2, owner.header.extra?.title ?? ''],
    [3, runtime.get(value?.label ?? '') ?? ''],
  ], owner.last);
}
