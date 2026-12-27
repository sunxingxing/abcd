// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "ledger.h"

Word advance(Word state) { return state * 1664525u + 1013904223u; }

Word process(Word seed, Word count, Word capacity, Word* result) {
  Ledger ledger;
  if (!open_ledger(&ledger, capacity)) return 0;
  static const Action handlers[] = {credit, debit, rebate};
  Word dropped = 0;
  for (Word i = 0; i < count; ++i) {
    seed = advance(seed);
    Word id = (seed >> 16) % 1021;
    Word amount = (seed & 65535u) + 1;
    if (!post(&ledger, id, amount, handlers[seed % 3])) ++dropped;
  }
  result[0] = ledger.used;
  result[1] = dropped;
  result[2] = scan(&ledger, net);
  result[3] = scan(&ledger, fingerprint);
  close_ledger(&ledger);
  return 1;
}

void run(Word* results) {
  for (Word i = 0; i < 16; ++i) {
    Word* row = results + 5 * i;
    row[0] = process(i * 773u, i * 503u, i % 2 ? 73 : 1021, row + 1);
  }
}
