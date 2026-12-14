// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_FRAME_ENTRY_H_
#define ABCD_ANALYSIS_FRAME_ENTRY_H_

#include "abcd/abc/profile_capabilities.h"
#include "abcd/analysis/semantic_validation.h"

namespace abcd::analysis {
// Pinned v7 interpreter CALL_PUSH_UNDEFINED and AsmInterpreterCall::PushVregs
// initialize the fresh local window. The invocation accumulator and lexical
// cells are separate. A normalized continuation retains its SSA predecessors.
constexpr FrameLocalInitialization FreshFrameLocals(abc::ProfileId profile) {
  return abc::HasPinnedRuntimeSemantics(profile)
      ? FrameLocalInitialization::kUndefined : FrameLocalInitialization::kUnproved;
}

inline std::vector<EntryValueFact> FrameEntryFacts(std::span<const RegisterValue> values,
    std::uint32_t first_abi_register, FrameLocalInitialization frame_locals) {
  std::vector<EntryValueFact> entries;
  entries.reserve(values.size());
  for (std::size_t i = 0; i < values.size(); ++i) {
    const auto& value = values[i];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && std::holds_alternative<MethodEntry>(value.origin) &&
        (reg->value >= first_abi_register || frame_locals == FrameLocalInitialization::kUndefined))
      entries.push_back({SsaValueId{static_cast<std::uint32_t>(i)}, ValueKinds::Language()});
  }
  return entries;
}
}  // namespace abcd::analysis
#endif
