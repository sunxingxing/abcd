// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function project(sink, source) {
  try {
    return sink?.put(Number((source.entry?.row).amount));
  } catch (error) {
    return error;
  }
}

export function deferred(sink, entry) {
  return async () => {
    try {
      return sink?.put(String((entry?.row).amount));
    } catch (error) {
      return error;
    }
  };
}

export function continuous(sink, source) {
  try {
    return sink?.put(Number(source.entry?.row.amount));
  } catch (error) {
    return error;
  }
}
