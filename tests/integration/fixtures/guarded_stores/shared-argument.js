// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function setup(initial, expose) {
  function apply(next) {
    try {
      receiver = next;
      return receiver.accept('notice', handler = next);
    } catch (error) {
      return error;
    }
  }
  function observe() {
    return handler;
  }
  let receiver = initial;
  expose(apply, observe);
  let handler;
  return apply;
}

export function named(receiver, target, value) {
  target.before = value;
  return receiver.accept('notice', target.after = value, value);
}

export function computed(receiver, target, key, value) {
  try {
    target.before = value;
    return receiver.accept('notice', target[key] = value, value);
  } catch (error) {
    return error;
  }
}
