// Member-call arguments reading a TDZ-checked binding before a selection, in
// functions compiled through the exception-phased route.
const log = [];
export function take() { return log.splice(0); }
const note = (x) => { log.push(x); return x; };

export function ternary(o, box, a) {
  let T = box;
  const keep = () => T;
  try { return o.p(T.q, a ? 1 : 2); } catch (e) { return e.name; } finally { keep(); }
}
export function either(o, box, a, b) {
  let T = box;
  const keep = () => T;
  try { return o.p(T.q, a(T.r) || b); } catch (e) { return e.name; } finally { keep(); }
}
export function nullish(o, box, a, b) {
  let T = box;
  const keep = () => T;
  try { return o.p(T.q, a ?? b); } catch (e) { return e.name; } finally { keep(); }
}
export function decorated(o, box, dec, d) {
  let T = box;
  const keep = () => T;
  try { return o.p(T.q, 's', dec(T.q, 's', d) || d); } catch (e) { return e.name; } finally { keep(); }
}
export async function later(o, box, a) {
  let T = box;
  const keep = () => T;
  await a;
  try { return o.p(T.q, a ? 1 : 2); } finally { keep(); }
}

let C = { q: note('C.q') };
export const readC = () => C;
export const moduleResults = [];
export function moduleCall(o, a) { return o.p(C.q, a ? 1 : 2); }
try { note('in try'); } catch (e) { note(e); }
const target = { p(...args) { note('target'); return args; } };
const mark = note('mark');
const desc = note('desc');
const dec = (x, k, d) => note(null);
const first = target.p(C.q, 's', dec(C.q, 's', desc) || desc);
moduleResults.push(first);
const second = target.p(C.q, mark ? 't' : 'f');
moduleResults.push(second);
