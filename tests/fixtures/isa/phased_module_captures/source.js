function late(value) {
  try {
    if (value < 0) throw new RangeError('negative');
    return forward(value);
  } catch (error) { return error.name; }
}
function forward(value) {
  try {
    if (value === 99) return late(2);
    return value + 11;
  } catch (error) { return error.name; }
}
export function run(value) {
  try { return late(value); } catch (error) { return error.name; }
}
export function replace(value) { late = value; }
try { run(0); } catch (error) { globalThis.__unexpectedCaptureError = error.name; }
