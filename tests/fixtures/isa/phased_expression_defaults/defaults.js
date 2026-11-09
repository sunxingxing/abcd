// Default initializers that are not literals, in functions compiled through
// the exception-phased route (a user try, or async).
const log = [];
export function take() { return log.splice(0); }
const tick = (x) => { log.push(x); return x; };
const make = (x) => ({ x: tick(x) });
class Writer { static create() { log.push('create'); return new Writer(); } }

export function callDefault(a, w = tick('w')) {
  try { log.push('body'); return [a, w]; } catch (e) { return e; }
}
export function memberDefault(a, w = Writer.create()) {
  try { const made = w instanceof Writer; return [a, made]; } catch (e) { return e; }
}
export function earlier(a, b = a + 1, c = b * 2) {
  try { return [a, b, c]; } catch (e) { return e; }
}
export function literalThenCall(a, b = 7, c = tick(b)) {
  try { return [a, b, c]; } catch (e) { return e; }
}
export function callThenLiteral(a, b = tick('b'), c = 9) {
  try { return [a, b, c]; } catch (e) { return e; }
}
export function trailing(a = tick('a'), b) {
  try { return [a, b]; } catch (e) { return e; }
}
export function capturedDefault(a, b = tick('c')) {
  const read = () => b;
  try { b = read() + '!'; return [a, read()]; } catch (e) { return e; }
}
export function throwsOutsideTry(a, b = a.missing.deep) {
  try { return b; } catch (e) { return 'caught ' + e; }
}
export function objectDefault(a, b = { x: 1, y: [a] }) {
  try { return [a, b.x, b.y[0]]; } catch (e) { return e; }
}
export function arrowDefault(a, f = () => a * 3) {
  try { return f(); } catch (e) { return e; }
}
export function conditionalDefault(a, b = a ? tick('t') : tick('f')) {
  try { return b; } catch (e) { return e; }
}
export function reassigned(a, b = tick('r')) {
  try { b = b + a; return b; } catch (e) { return e; }
}
export function argumentsSeen(a, b = tick('z')) {
  try { return [arguments.length, a, b]; } catch (e) { return e; }
}
export function destructured(a, { x, y = 2 } = make('x')) {
  try { return [a, x, y]; } catch (e) { return e; }
}
export async function asyncCall(a, b = tick('async')) {
  log.push('async body');
  await a;
  return b;
}
export async function asyncThrows(a, b = a.missing.deep) {
  return b;
}
export const asyncArrow = async (a, b = tick('arrow')) => { await a; return b; };
export class Methods {
  constructor(a, b = tick('ctor')) { try { this.v = [a, b]; } catch (e) { this.v = e; } }
  run(a, b = this.v) { try { return [a, b]; } catch (e) { return e; } }
  static make(a, b = tick('static')) { try { return [a, b]; } catch (e) { return e; } }
  async later(a, b = this.v) { await a; return b; }
}
