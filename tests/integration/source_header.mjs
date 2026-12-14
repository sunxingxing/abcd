// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';

// A directive or import must still be the first statement after the header.
export function sourceBody(text) {
  const header = text.match(/^\/\/ Decompiled with: abcd [^\n]+\n\/\/ ABC version: \d+(?:\.\d+){3}\n(?:\/\/ [^\n]*\n)*\n/);
  assert.ok(header, text.slice(0, 300));
  return text.slice(header[0].length);
}

export function checkGeneratedPositions(text, spans) {
  const bytes = Buffer.from(text);
  const start = bytes.length - Buffer.byteLength(sourceBody(text));
  assert.ok(spans.length);
  for (const {begin, end} of spans) {
    assert.ok(begin[0] >= start && begin[0] <= end[0] && end[0] <= bytes.length);
    for (const [offset, line, column] of [begin, end]) {
      const lines = bytes.subarray(0, offset).toString().split('\n');
      assert.equal(line, lines.length);
      assert.equal(column, Buffer.byteLength(lines.at(-1)));
    }
  }
}
