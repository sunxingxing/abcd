export function advance(n, keep, touch, step) {
  try {
    for (let i = 0; i < n; (touch(), i = step(i))) {
      keep(() => i, value => {
        i = value;
        return i;
      });
      if (i === 0) continue;
    }
  } catch (error) {
    keep(() => error);
  }
}
