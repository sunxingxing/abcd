// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef unsigned Word;
typedef unsigned long Size;
typedef struct {
  Word credits, debits, events;
} Balance;
typedef struct Account {
  Word id;
  Balance balance;
  struct Account* next;
} Account;
typedef struct {
  Account* buckets[31];
  Account* storage;
  Word used, capacity;
} Ledger;
typedef void (*Action)(Balance*, Word);
typedef Word (*Visitor)(const Account*);
void* allocate_pages(Size bytes);
void release_pages(void* address, Size bytes);
int open_ledger(Ledger* ledger, Word capacity);
void close_ledger(Ledger* ledger);
Word bucket_for(Word id);
Account* lookup(Ledger* ledger, Word id);
int post(Ledger* ledger, Word id, Word amount, Action action);
void credit(Balance* balance, Word amount);
void debit(Balance* balance, Word amount);
void rebate(Balance* balance, Word amount);
Word net(const Account* account);
Word fingerprint(const Account* account);
Word scan(const Ledger* ledger, Visitor visit);
Word advance(Word state);
Word process(Word seed, Word count, Word capacity, Word* result);
void run(Word* results);
#ifdef __cplusplus
}
#endif
