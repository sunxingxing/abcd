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

export function checked(touch, initial, fallback) {
  const call = (receiver, value) => {
    try {
      return receiver.observe(value ?? fallback(), cell.tag);
    } catch (error) {
      return error;
    }
  };
  touch(call);
  let cell = initial;
  return call;
}

export function checkedFirst(touch, initial, fallback) {
  const call = (receiver, value) => {
    try {
      return receiver.observe(cell.tag, cell.name, value ?? fallback('fallback'));
    } catch (error) {
      return error;
    }
  };
  touch(call);
  let cell = initial;
  return call;
}

export function checkedBetween(touch, initial, fallback) {
  const call = (receiver, value, suffix) => {
    try {
      return receiver.observe(value ?? fallback('fallback'), cell.tag, suffix ?? fallback('tail'), cell.tail);
    } catch (error) {
      return error;
    }
  };
  touch(call);
  let cell = initial;
  return call;
}

export function checkedDirect(touch, initial, fallback) {
  const call = (receiver, value) => {
    try {
      return receiver.observe(cell, value ?? fallback('fallback'));
    } catch (error) {
      return error;
    }
  };
  touch(call);
  let cell = initial;
  return call;
}
