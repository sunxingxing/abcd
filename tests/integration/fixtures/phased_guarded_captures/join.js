export function read(take) {
  let state = 13;
  try {
    if (take) state = value;
    globalThis.trace.push(state);
    if (state === 42) throw new RangeError();
    return state;
  } catch (error) {
    globalThis.trace.push(error.constructor.name);
    return state;
  } finally {
    globalThis.trace.push("finally");
  }
}

export const early = [read(false), read(true)];
let value = 42;
export const late = [read(false), read(true)];
