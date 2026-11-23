import { config } from "./dependency.js";

export function returnValue(input) {
  return !input.test()
    ? {}
    : input.mode == input.expected
      ? { matched: true }
      : { matched: false, width: input.extra ? 30 : 40 };
}

export function callWithModule(input, owner) {
  return owner.call(input.mode == config.expected
    ? { matched: true }
    : { matched: false, width: input.extra == config.preferred ? 30 : 40 });
}

export function callWithValue(input, owner) {
  return owner.call(!input.test()
    ? {}
    : input.mode == input.expected
      ? { matched: true }
      : { matched: false, width: input.extra ? 30 : 40 });
}
