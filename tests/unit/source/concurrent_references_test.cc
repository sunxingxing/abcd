// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/concurrent_references.h"
#include "../../../src/source/tree_checks.h"
#include "../../support/analysis/ssa_fixture.h"
#include <array>
#include <bit>

namespace {
using namespace abcd;
using namespace source;
using test::Check;

constexpr abc::EntityOffset kMethod{100};
constexpr ModuleOwnerId kRecord{200};
constexpr std::array<abc::ModuleRequestId, 5> kBindings{{{3}, {1}, {3}, {2}, {4}}};
constexpr std::array<abc::ModuleRequestId, 4> kRequests{{{3}, {3}, {1}, {2}}};

void CheckFailure(const std::optional<ConcurrentFailure>& failure) {
  Check(failure && failure->kind == ConcurrentError::kRequestUses &&
      failure->method == kMethod && failure->record.value == kRecord.value);
}
}

int main() {
  ConcurrentReferenceProof proof{kMethod, kRecord, kRequests, kBindings};
  Check(!proof.Observe({kRecord, {1}}));
  Check(!proof.Observe({kRecord, {3}}));
  Check(!proof.Observe({kRecord, {2}}));
  Check(!proof.Finish());
  for (unsigned slot : {0U, 2U, 1U, 1U}) Check(!proof.Observe({kRecord, {slot}}));
  Check(!proof.Finish());

  const auto extra = proof.Observe({kRecord, {4}});
  CheckFailure(extra);
  Check(extra->request == 4 && !extra->element);
  CheckFailure(proof.Observe({{kRecord.value + 1}, {0}}));
  CheckFailure(proof.Observe({kRecord, {kBindings.size()}}));

  ConcurrentReferenceProof partial{kMethod, kRecord, kRequests, kBindings};
  Check(!partial.Observe({kRecord, {1}}));
  const auto missing = partial.Finish();
  CheckFailure(missing);
  Check(missing->request == 3 && missing->element == 0);
  Check(!partial.Observe({kRecord, {0}}));
  const auto still_missing = partial.Finish();
  CheckFailure(still_missing);
  Check(still_missing->request == 2 && still_missing->element == 3);

  ConcurrentReferenceProof empty{kMethod, kRecord, {}, kBindings};
  Check(!empty.Finish());
  CheckFailure(empty.Observe({kRecord, {0}}));

  for (unsigned count : {200U, 201U, 400U, 800U}) {
    std::vector<abc::ModuleRequestId> requests(count);
    for (unsigned i = 0; i < count; ++i) requests[i] = {static_cast<std::uint16_t>(count - 1 - i)};
    ConcurrentReferenceProof large{kMethod, kRecord, requests, requests};
    for (unsigned i = count; i > 0; --i) Check(!large.Observe({kRecord, {i - 1}}));
    Check(!large.Finish());
  }
}
