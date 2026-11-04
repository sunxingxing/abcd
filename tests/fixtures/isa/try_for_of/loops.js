export function collect(src) {
  const out = [];
  try {
    for (const x of src.codes) out.push(x * 2);
  } catch (e) {
    return 'caught:' + e.message;
  }
  return out.join(',');
}
export function sum(src, limit) {
  let total = 0;
  try {
    for (const x of src) {
      if (x > limit) return 'over';
      total += x;
    }
  } catch (e) {
    return 'caught:' + e.message;
  }
  return total;
}
export function evens(src) {
  let count = 0;
  try {
    for (const x of src) {
      if (x % 2) continue;
      count += x.valueOf();
    }
  } catch (e) {
    count = -1;
  }
  return count;
}
