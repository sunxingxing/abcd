export function direct(o, i) {
  try {
    o.m(i++);
    return i;
  } catch (e) {
    return [i, e];
  }
}
export function indexed(o, a, i) {
  try {
    o.m(a[i++], a[i++]);
    return i;
  } catch (e) {
    return [i, e];
  }
}
export async function suspended(o, a, i) {
  await o.start();
  try {
    o.m(a[i++], a[i++]);
    return i;
  } catch (e) {
    return [i, e];
  }
}
