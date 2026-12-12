// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function setup(initial, expose) {
  function apply(next) {
    try {
      receiver = next;
      return receiver.accept('notice', handler = globalThis.prepare(next));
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
