export function truthy(a) { return !!a; }
export function negate(a) { return !a; }
export function branch(a, b) { if (a) return 1; if (!b) return 2; return a && b ? 3 : 4; }
export function scan(a) { let n = 0; while (!a[n]) n++; do { n++; } while (n < 3 && a); return n; }
export class C { x = 1; y = this.x + 1; static s = 3; z; }
