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
}  // namespace abcd::artifact
