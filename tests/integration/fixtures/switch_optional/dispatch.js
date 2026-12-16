// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function bind(events, ticker, update, history) {
  return change => {
    switch (change.kind) {
      case events.HIDE:
        ticker?.pause();
        break;
      case events.SHOW:
        history.info(change.items.length);
        break;
      case events.EDIT:
      case events.MOVE:
        if (change.items.length) history.info(change.items[0].id);
        break;
      default:
        return;
    }
    if (update) update(change.kind);
  };
}
