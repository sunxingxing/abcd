// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "ledger.h"

#ifdef __cplusplus
inline void* operator new[](Size, void* memory) noexcept { return memory; }
#endif

int open_ledger(Ledger* ledger, Word capacity) {
  void* memory = allocate_pages(sizeof(Account) * capacity);
  if (!memory) return 0;
#ifdef __cplusplus
  ledger->storage = new (memory) Account[capacity];
#else
  ledger->storage = (Account*)memory;
#endif
  ledger->used = 0;
  ledger->capacity = capacity;
  for (Word i = 0; i < 31; ++i) ledger->buckets[i] = 0;
  return 1;
}

void close_ledger(Ledger* ledger) {
  release_pages(ledger->storage, sizeof(Account) * ledger->capacity);
  ledger->storage = 0;
  ledger->used = ledger->capacity = 0;
}

Word bucket_for(Word id) {
  return (id * 2654435761u) % 31;
}

Account* lookup(Ledger* ledger, Word id) {
  Account** head = &ledger->buckets[bucket_for(id)];
  for (Account* node = *head; node; node = node->next)
    if (node->id == id) return node;
  if (ledger->used == ledger->capacity) return 0;
  Account* node = ledger->storage + ledger->used++;
  node->id = id;
  node->balance.credits = node->balance.debits = node->balance.events = 0;
  node->next = *head;
  *head = node;
  return node;
}

int post(Ledger* ledger, Word id, Word amount, Action action) {
  Account* account = lookup(ledger, id);
  if (!account) return 0;
  action(&account->balance, amount);
  ++account->balance.events;
  return 1;
}
