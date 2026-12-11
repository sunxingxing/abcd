// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SENDABLE_MODULE_BINDING_H_
#define ABCD_SOURCE_SENDABLE_MODULE_BINDING_H_

#include "abcd/source/source_tree.h"

namespace abcd::source {
// A source module identifier backed by an original module storage write.
// The entry tree must still prove a declaration at this creation before output.
struct SendableModuleBinding {
  analysis::OpId creation;
  analysis::OpId store;
  std::optional<ModuleSymbol> target;
  std::u16string_view name;
};
}  // namespace abcd::source
#endif
