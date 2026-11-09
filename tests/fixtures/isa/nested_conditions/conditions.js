export function deep(t, a, x, y) {
  if (x || (a && (y || t.f < a))) {
    return 1;
  }
  return 2;
}

export function twoSided(t, a, b) {
  if ((b > a && (t.f < a || t.f >= b)) || (b < a && (t.f > a || t.f <= b))) {
    return t.g;
  }
  return t.h;
}

export function rightOnly(t, a, b) {
  if ((b > a && t.g) || (b < a && (t.f > a || t.f <= b))) {
    t.h;
    return 1;
  }
  return 2;
}

export function statement(t, a, b) {
  let hits = 0;
  if ((a > b && (t.f > a || t.g > b)) || (a < b && (t.f < a || t.g < b))) {
    hits = hits + 1;
  } else {
    hits = hits + 2;
  }
  return hits;
}
