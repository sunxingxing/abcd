// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "concurrent_references.h"
#include "tree_checks.h"

namespace abcd::source {
ConcurrentReferenceProof::ConcurrentReferenceProof(abc::EntityOffset method, ModuleOwnerId owner,
    std::span<const abc::ModuleRequestId> original, std::span<const abc::ModuleRequestId> bindings,
    TreeCheckBudget& budget)
    : method_(method), owner_(owner), bindings_(bindings) {
  // OH7 MethodLiteral::GetConcurrentRequestedModules decodes the annotation
  // into a set. ModuleEvaluation visits the original module request table in
  // index order and selects by membership. Occurrence order and multiplicity
  // in the method annotation do not affect which module runs first.
  budget.Array(requests_, original.size());
  for (std::size_t i = 0; i < original.size(); ++i) {
    budget.Step();
    requests_[i] = {original[i], static_cast<std::uint32_t>(i)};
  }
  std::sort(requests_.begin(), requests_.end(), [&](const auto& a, const auto& b) {
    budget.Step();
    return a.request != b.request ? a.request < b.request : a.element < b.element;
  });
  const auto unique = std::unique(requests_.begin(), requests_.end(), [&](const auto& a, const auto& b) {
    budget.Step();
    return a.request == b.request;
  });
  requests_.erase(unique, requests_.end());
}

std::optional<ConcurrentFailure> ConcurrentReferenceProof::Observe(ModuleSymbol symbol, TreeCheckBudget& budget) {
  budget.Step();
  if (symbol.owner != owner_ || symbol.symbol.value >= bindings_.size()) return Failure();
  const auto request = bindings_[symbol.symbol.value];
  const auto found = std::lower_bound(requests_.begin(), requests_.end(), request, [&](const auto& use, auto key) {
    budget.Step();
    return use.request < key;
  });
  if (found == requests_.end() || found->request != request) {
    auto failure = Failure();
    failure.request = request.value;
    return failure;
  }
  found->observed = true;
  return {};
}

std::optional<ConcurrentFailure> ConcurrentReferenceProof::Finish(TreeCheckBudget& budget) const {
  const RequestUse* first_missing = nullptr;
  for (const auto& request : requests_) {
    budget.Step();
    if (!request.observed && (!first_missing || request.element < first_missing->element))
      first_missing = &request;
  }
  if (!first_missing) return {};
  auto failure = Failure();
  failure.element = first_missing->element;
  failure.request = first_missing->request.value;
  return failure;
}

std::size_t ConcurrentReferenceProof::AllocatedBytes() const {
  return requests_.capacity() * sizeof(RequestUse);
}

ConcurrentFailure ConcurrentReferenceProof::Failure() const {
  ConcurrentFailure failure;
  failure.kind = ConcurrentError::kRequestUses;
  failure.method = method_;
  failure.record = {owner_.value};
  return failure;
}
}
