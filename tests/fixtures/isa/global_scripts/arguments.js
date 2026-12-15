// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
"use strict";
function select(target, source) {
  return target.take(source.first, (checkpoint = source.next) === null || checkpoint === undefined ? undefined : checkpoint.item);
}
function direct(target, source) {
  return target.take(checkpoint = source.next, source.last);
}
