// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

export function create(select) {
  class Base {
    get label() { return 'inherited'; }
  }
  class Item extends Base {
    [select('instance')] = 41;
    static [select('static')] = 17;
  }
  return Item;
}
