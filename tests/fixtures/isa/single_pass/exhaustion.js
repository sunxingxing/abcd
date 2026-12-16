// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function stopOnEmpty(xs, rows, visit) {
  for (const x of xs) {
    for (const item of rows(x)) throw visit(item, x);
    break;
  }
}

export function observeEmpty(xs, rows, visit) {
  for (const x of xs) {
    for (const item of rows(x)) throw visit(item, x);
    visit(x);
    break;
  }
}
