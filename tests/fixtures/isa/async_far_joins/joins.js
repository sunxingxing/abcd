export async function arms(c, a, b) {
  let n = 0;
  if (c) { n = 1; await a(); } else { b(); }
  return n;
}
export async function cases(k, a) {
  switch (k) {
    case 1: await a(1); break;
    case 2: await a(2); break;
    default: a(0);
  }
  return k;
}
export async function nested(c, d, a) {
  let r = 'none';
  if (c) {
    if (d) { r = await a('cd'); } else { r = 'c'; }
  } else {
    await a('n');
  }
  return r;
}
