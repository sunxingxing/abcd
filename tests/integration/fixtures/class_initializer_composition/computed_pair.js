// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
export class C {
  [globalThis.key('instance')] = globalThis.event('own');
  static [globalThis.key('static')] = globalThis.event('shared');
}
