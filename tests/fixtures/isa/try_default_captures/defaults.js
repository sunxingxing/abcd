export function outer(p) {
  return function put(a, b = false) {
    try { if (p) return [a, b, p.tag]; return [a, b]; } catch (e) { return ['caught', e.message]; }
  };
}
export class Prefs {
  static put(key, value, flush = false) {
    try {
      if (Prefs.store !== undefined) Prefs.store.push([key, value]);
      if (flush) Prefs.store.flush();
      return [key, flush];
    } catch (e) { return ['caught', e.message]; }
  }
}
export function counter(start) {
  let n = start;
  return async function step(by = 1) {
    try { n += by; return n; } catch (e) { return -1; }
  };
}
