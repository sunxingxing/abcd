import {probe} from "./dependency.mjs";

export function property(receiver, value) {
  try {
    return receiver.observe(value ?? "none", probe.tag);
  } catch (error) {
    return error;
  }
}

export function invoked(receiver, value) {
  try {
    return receiver.observe(value ?? "none", probe.target.read());
  } catch (error) {
    return error;
  }
}

export function constructed(receiver, value) {
  try {
    return receiver.observe(value ?? "none", new probe.Tag());
  } catch (error) {
    return error;
  }
}

export function capture(read, initial) {
  let cache = initial;
  return (receiver, value) => {
    try {
      return receiver.observe(value ?? "none", cache.tag + read());
    } catch (error) {
      return error;
    }
  };
}
