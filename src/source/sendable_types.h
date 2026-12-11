// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SENDABLE_TYPES_H_
#define ABCD_SOURCE_SENDABLE_TYPES_H_
#include "class_tree.h"
namespace abcd::source {
struct SendableTypeCost { std::size_t allocated_bytes=0; std::uint64_t work=0; };
// Imported witnesses are optional recompilation spellings, derived from the
// actual assignment. Without one the module emitter can describe GENERIC via
// its separately planned erased type binding, without recovering a nominal type.
[[nodiscard]] std::variant<SendableTypeCost,SendableFailure> PrepareSendableTypes(ClassTree&,analysis::SemanticBudget={});
[[nodiscard]] std::variant<SendableTypeCost,SendableFailure> VerifySendableTypes(const ClassTree&,analysis::SemanticBudget={});
}
#endif
