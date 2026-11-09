export function f(x) {
  for (let i = x.items.length; --i >= 0;) {
    const a = x.items[i];
    let b = null;
    if (i < x.limit) {
      b = x.get(i);
    }
    if ((b == null && a != null) || (b != null && a != null && !a.eq(b))) {
      return false;
    }
  }
  if (x.done()) {
    return false;
  }
  return true;
}
