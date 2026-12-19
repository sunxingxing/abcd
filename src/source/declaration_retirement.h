// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_DECLARATION_RETIREMENT_H_
#define ABCD_SOURCE_DECLARATION_RETIREMENT_H_
#include "binding_initializer.h"
#include <span>
namespace abcd::source {
inline void RetireDeclaration(std::uint8_t& omitted, std::optional<DeclarationValue>& value,
                              std::optional<DeclarationCompletion>& completion) {
  // Retirement drops lexical completion only. Outlined RHS evaluation keeps
  // its original occurrence and handlers, in both a trial and its commit.
  if (completion) {
    if (completion->evaluation) {
      value = DeclarationValue{*completion->evaluation, {}};
      omitted = 0;
    } else omitted = 1;
    completion.reset();
  } else if (!value) omitted = 1;
}

// Empty storage borrows the parent column. Rebind exactly once, so later
// edits to the same row observe earlier retirements in this candidate.
template<class T, class Storage, class Row>
void WriteTrialRow(std::span<const T>& column, Storage& storage, std::size_t i, const Row& row) {
  if (column[i] == row) return;
  if (storage.empty()) {
    storage.assign(column.begin(), column.end());
    column = storage;
  }
  storage[i] = row;
}
}
#endif
