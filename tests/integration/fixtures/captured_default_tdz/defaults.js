function read(input = state) {
  return input;
}

function update(input = state, end = limit) {
  state = input + end;
  return state;
}

export const early = globalThis.inspectCapturedDefaults(read, update);
let state = globalThis.seedCapturedDefaults(read, update, 0);
let limit = globalThis.seedCapturedDefaults(read, update, 1);
export {read, update};

export function make(inspect, seed) {
  function read(input = state) {
    return input;
  }

  function update(input = state, end = limit) {
    state = input + end;
    return state;
  }

  const early = inspect(read, update);
  let state = seed(read, update, 0);
  let limit = seed(read, update, 1);
  return {read, update, early};
}
