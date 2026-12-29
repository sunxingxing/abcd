// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <functional>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// Serialization vocabulary only. No callable facts flow back from the report.
struct BindingDescription {
  std::string_view source, owner, resolution, evidence, implementation, linkage;
  bool conflicting = false;
};
BindingDescription DescribeBinding(const ReadingCall& call);

// Visit only ordinary transfers in a partial reading. Null denotes a gap.
// Returned routes borrow the image and cannot authorize exception handling.
void DescribeCandidateRoutes(
    std::span<const ReadingCall> calls, const ExceptionLayout& layout,
    const std::function<void(std::size_t, const ExceptionRoute*)>& visit);

inline void DescribeCandidateRoutes(
    const CallSummary& summary, const ExceptionLayout& layout,
    const std::function<void(std::size_t, const ExceptionRoute*)>& visit) {
  if (summary.decoded && summary.reading_omits_handlers)
    DescribeCandidateRoutes(summary.calls, layout, visit);
}

// A file table suggests guard arms, never a resolved target. The prefix
// identifies the first request only. Later requests must test the register too.
bool IsOpenTableCall(const CallSummary& summary, const EntryStop& stop);

// Candidates may come from a prefix. Only a separately recovered body
// testing this same dynamic request on every visit can use them.
struct DispatchSite {
  std::size_t offset;
  unsigned target_register;

  bool Accepts(const GuardedDispatch& body) const {
    return !body.exhaustive && body.offset == offset && body.target_register == target_register;
  }
};

// Index into the same immutable summary. A prefix ends at its first transfer
// and says nothing about subsequent visits to that instruction.
struct CallbackSite {
  std::size_t index;
  unsigned argument;
  enum class Scope { kNormal, kPrefix, kPreservedFrame };
  Scope scope;
  std::string_view OriginScope() const {
    if (scope == Scope::kPrefix) return "entry_prefix";
    if (scope == Scope::kPreservedFrame) return "preserved_caller_frame";
    return "abi_normal_paths";
  }
  DispatchSite request;
};
std::optional<CallbackSite> BindCallbackSite(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops,
                                             std::optional<IndirectCallOrigin> frame_candidate);
}  // namespace abcd::artifact
