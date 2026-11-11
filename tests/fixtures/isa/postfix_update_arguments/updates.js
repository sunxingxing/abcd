export function increment(o, i) {
  o.m(i++);
  return i;
}

export function decrement(o, i) {
  o.m(i--);
  return i;
}

export function indexed(o, a, i) {
  o.m(a[i++]);
  return i;
}

export function twice(o, i) {
  o.m(i++);
  o.k(i++);
  return i;
}

export function sum(o, i) {
  o.m(i++ + 1);
  return i;
}

export function loop(o, a) {
  let i = 0;
  while (i < a.length) {
    o.m(a[i++]);
  }
  return i;
}

export function copy(a, s, i, j, n) {
  while (n--) {
    a[i++] = s.charCodeAt(j++);
  }
  return [i, j];
}

export function captured(o, i) {
  const read = () => i;
  o.m(i++);
  return [i, read()];
}

export function capturedDown(o, i) {
  const read = () => i;
  o.m(i--);
  return [i, read()];
}

export function counter(o, a) {
  var i = 0;
  const next = () => o.m(a[i++]);
  next();
  next();
  return i;
}

export function pack(o, s, a, n) {
  let i = 0, j = 0;
  while (i < n) {
    a[j++] = s.charCodeAt(i++);
    a[j++] = s.charCodeAt(i++);
    if (!o.m(a[i++])) break;
  }
  return [i, j];
}
