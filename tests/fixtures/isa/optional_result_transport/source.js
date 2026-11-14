export function field(o, a) {
  try { const value = o?.m?.(a)?.x; return value; }
  catch (error) { return error.name; }
}
export function computed(o, a) {
  try { const value = o?.m?.(a)?.[a.key]; return value; }
  catch (error) { return error.name; }
}
export function nested(o, a) {
  try { const value = o?.m?.(a)?.x?.y; return value; }
  catch (error) { return error.name; }
}
export function discarded(o, a) {
  try { o?.m?.(a)?.x?.n?.(a); return 'done'; }
  catch (error) { return error.name; }
}
