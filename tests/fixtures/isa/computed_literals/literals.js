export function only(k) { return { [k]: 1 }; }
export function mixed(k, x) { return { a: 1, [k]: 2, z: x }; }
export function indexed(k, x) { return { [k]: 1, 0: x, 7: 3 }; }
export function repeated(k, x) { return { [k]: x, [k]: 2 }; }
export function readKey(box, saved) { return { [box.key]: saved }; }
export function readKeys(box, saved) { return { first: 0, [box.a.key]: saved, [box.b.key]: saved }; }
export function selectedValue(box, flag) { const saved = flag ? 'left' : 'right'; return { [box.key]: saved }; }
export function caughtKey(box, saved) { try { return { [box.key]: saved }; } catch (error) { return error; } }
export function sendKey(target, box, saved) { return target.send(box.first, { [box.key]: saved }); }
export function sendSpread(target, box) { return target.send(box.first, { ...box.rest }); }
export function saveKey(target, box, saved) {
  const value = { [box.key]: saved };
  return target.send(box.first, value, value);
}
export function knownKey(box, flag) {
  const key = flag ? 'first' : '__proto__';
  return { [key]: box.value };
}
export function constantValue(box) { return { [box.key]: 'saved' }; }
