export function either(o, a) {
  try { return o.m(a.x || (a.y && a.z) ? undefined : {value: 'arm'}, {after: 'after'}); }
  catch (e) { return 'caught:' + e.name; }
}
export function both(o, a) {
  try { return o.m(a.x && (a.y || a.z) ? {value: 'arm'} : undefined, {after: 'after'}); }
  catch (e) { return 'caught:' + e.name; }
}
export function callback(o, a) {
  try { return o.m(a.x || (a.y && a.z) ? () => a.arm : null, 1); }
  catch (e) { return 'caught:' + e.name; }
}
export async function asyncEither(o, a) {
  return o.m(a.x || (a.y && a.z) ? undefined : {value: 'arm'}, {after: 'after'});
}
export async function asyncBoth(o, a) {
  return o.m(a.x && (a.y || a.z) ? {value: 'arm'} : undefined, {after: 'after'});
}
export async function asyncCallback(o, a) {
  return o.m(a.x || (a.y && a.z) ? () => a.arm : null, 1);
}
export function calls(o, a) {
  try { return o.m(a.x == null || (a.f() == null && a.g() == null) ? undefined : 1, {after: 'after'}); }
  catch (e) { return 'caught:' + e.name; }
}
export async function asyncCalls(o, a) {
  return o.m(a.x == null || (a.f() == null && a.g() == null) ? undefined : 1, {after: 'after'});
}
// These retain statement bindings when an inner optional value lacks an
// expression certificate; discovering an outer candidate must not claim it.
export function statement(o, a) {
  try { return a?.x === o.left || a?.y === o.right ? 'left' : 'right'; }
  catch (e) { return 'caught:' + e.name; }
}
export function statementValue(o, a) {
  try { return a.x || a?.y === o.right ? 'left' : 'right'; }
  catch (e) { return 'caught:' + e.name; }
}
