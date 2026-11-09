// Defaults whose tests es2abc compiled in a shape no proof can lift into the
// signature, such as a constant hoisted above the first test.
const log = [];
export function take() { return log.splice(0); }
const tick = (x) => { log.push(x); return x; };
export function sameConstant(a, b = 0, c = 0) { return [a, b, c]; }
export function sameString(a, b = 'x', c = 'x', d = 'x') { return [a, b, c, d]; }
export function firstOnly(a = 0, b = 0) { return [a, b]; }
export function callThenConstant(a, b = tick('b'), c = 0, d = 0) { return [a, b, c, d]; }
export function constantThenCall(a, b = 0, c = 0, d = tick('d')) { return [a, b, c, d]; }
export function trailing(a = 0, b = 0, c) { return [a, b, c]; }
export function usesEarlier(a, b = 0, c = 0, d = b + c) { return [a, b, c, d]; }
export function seenArguments(a, b = 0, c = 0) { return [arguments.length, a, b, c]; }
export function reassigned(a, b = 0, c = 0) { b = b + 1; return [a, b, c]; }
export function captured(a, b = 0, c = 0) { const read = () => b + c; b = 5; return read(); }
export function destructured(a, { x, y = 1 } = {}) { return [a, x, y]; }
export const arrow = (a, b = 0, c = 0) => [a, b, c];
export class Base {
  constructor(a, b = 0, c = 0) { this.v = [a, b, c]; }
  method(a, b = 0, c = 0) { return [a, b, c, this.v]; }
  static build(a, b = 0, c = 0) { return [a, b, c]; }
}
export class Derived extends Base {
  constructor(a, b = 0, c = 0) { super(a, b, c); this.d = [b, c]; }
}
