// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// Serialization vocabulary only. No callable facts flow back from the report.
struct BindingDescription {
  std::string_view source, owner, resolution, evidence, implementation, linkage;
  bool conflicting = false;
};
BindingDescription DescribeBinding(const ReadingCall& call);

// Index into the same immutable summary. A prefix ends at its first transfer
// and says nothing about subsequent visits to that instruction.
struct CallbackSite {
  std::size_t index;
  unsigned argument;
  bool prefix_only;
};
std::optional<CallbackSite> BindCallbackSite(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops);
}  // namespace abcd::artifact
