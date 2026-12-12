// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function start(expose, initial) {
  function use(receiver) {
    try {
      return receiver.accept((payload, globalThis.step()));
    } catch (error) {
      return error;
    }
  }
  expose(use);
  let payload = initial;
  return use;
}
