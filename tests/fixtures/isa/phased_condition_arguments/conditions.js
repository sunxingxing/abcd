export function either(o, a) {
  try { return o.m(a.x || a.y || a.z ? undefined : {value: 'arm'}, {after: 'after'}); }
  catch (e) { return 'caught:' + e.name; }
}
export function both(o, a) {
  try { return o.m(a.x && a.y && a.z ? {value: 'arm'} : undefined, {after: 'after'}); }
  catch (e) { return 'caught:' + e.name; }
}
export function callback(o, a) {
  try { return o.m(a.x || a.y ? () => a.arm : null, 1); }
  catch (e) { return 'caught:' + e.name; }
}
export async function asyncEither(o, a) {
  return o.m(a.x || a.y || a.z ? undefined : {value: 'arm'}, {after: 'after'});
}
export async function asyncBoth(o, a) {
  return o.m(a.x && a.y && a.z ? {value: 'arm'} : undefined, {after: 'after'});
}
export async function asyncCallback(o, a) {
  return o.m(a.x || a.y ? () => a.arm : null, 1);
}
