// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "ledger.h"

void credit(Balance* balance, Word amount) { balance->credits += amount; }
void debit(Balance* balance, Word amount) { balance->debits += amount; }
void rebate(Balance* balance, Word amount) {
  balance->credits += amount >> 2;
  balance->debits += amount;
}
Word net(const Account* account) {
  return account->balance.credits - account->balance.debits;
}
Word fingerprint(const Account* account) {
  return (account->id * 65537u + net(account)) ^ (account->balance.events * 8191u);
}
Word scan(const Ledger* ledger, Visitor visit) {
  Word total = 0;
  for (Word i = 0; i < 31; ++i)
    for (const Account* node = ledger->buckets[i]; node; node = node->next)
      total += visit(node);
  return total;
}
