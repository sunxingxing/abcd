export function guarded(o) {
  try {
    throw o.m(T, `${X.p}${probe}`);
  } catch (e) {
    return e;
  }
}

export async function rejected(o) {
  throw o.m(T, X.q, probe);
}

export function plain(o) {
  try {
    o.m(T, X.p, probe);
    return 'ok';
  } catch (e) {
    return 'caught ' + e.constructor.name;
  }
}

try { guarded(null); } catch (e) {}
const T = 't';
class X { static p = 1; static q = null; }
