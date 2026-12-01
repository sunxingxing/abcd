export async function assign(o, a, input) {
  const value = await input;
  o.result = (value === "" ? a.left : value) === a.right ? true : false;
  return o.result;
}
export async function nestedRead(o, a, input) {
  const value = await input;
  o.result = (value === "" ? a.left : value) === a.holder.right ? true : false;
  return o.result;
}
export async function call(o, a, input) {
  const value = await input;
  o.result = (value === "" ? a.left : value) === a.rightCall() ? true : false;
  return o.result;
}
export async function and(o, a, input) {
  const value = await input;
  o.result = (a.first && (value === "" ? a.left : value) === a.right) ? true : false;
  return o.result;
}
export async function or(o, a, input) {
  const value = await input;
  o.result = (a.first || (value === "" ? a.left : value) === a.right) ? true : false;
  return o.result;
}
export function catchResult(o, a, value) {
  try {
    o.result = (value === "" ? a.left : value) === a.right ? true : false;
    return o.result;
  } catch (e) {
    return e.message;
  }
}
export function comparison(o, a, value) {
  o.result = (value === "" ? a.left : value) === a.right;
  return o.result;
}
export function separateCatch(o, a, value) {
  let right;
  try {
    right = a.right;
  } catch (e) {
    return e.message;
  }
  o.result = (value === "" ? a.left : value) === right ? true : false;
  return o.result;
}
