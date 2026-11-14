export function attempt(o, a, b, c, v) {
  const value = o.method(v?.field, 0);
  if (!a) {
    if (b || c) {
      if (o.choose()) o.shared();
      else return o.first();
    } else return o.second();
  }
  return o.after(value);
}
