export async function single(m, x) {
  for (const v of x) {
    await m(v);
  }
}

export async function sum(m, x) {
  let s = 0;
  for (const v of x) {
    s = s + await m(v);
  }
  return s;
}

export async function twice(m, x) {
  for (const v of x) {
    await m(v);
    await m(v + 1);
  }
  return 1;
}

export async function stops(m, x) {
  for (const v of x) {
    if (v === 2) {
      break;
    }
    await m(v);
  }
}

export async function skips(m, x) {
  for (const v of x) {
    if (v === 2) {
      continue;
    }
    await m(v);
  }
}

export async function around(m, x) {
  await m(0);
  for (const v of x) {
    await m(v);
  }
  await m(9);
}

export async function early(m, x) {
  for (const v of x) {
    if (v === 2) {
      return v;
    }
    await m(v);
  }
  return 0;
}

export async function found(m, x) {
  for (const v of x) {
    const r = await m(v);
    if (r === 4) {
      return r;
    }
  }
  return 0;
}
