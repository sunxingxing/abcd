// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SENDABLE_CLASS_H_
#define ABCD_SOURCE_SENDABLE_CLASS_H_
#include "class_tree.h"
namespace abcd::source {
// Instance GENERIC needs a checked type binding in addition to primitive bits.
// The literal keeps only the storage mask for a local nominal reference.
// An unshadowed ESObject or an erased local type alias recompiles to that mask
// (AddFieldTypeForTypeReference). NONE and GENERIC combined with a reference
// have no spelling from this projection.
[[nodiscard]] bool PrimitiveSendableType(abc::SendableTypeMask);
[[nodiscard]] bool GenericSendableType(abc::SendableTypeMask);
[[nodiscard]] bool ReferenceSendableType(abc::SendableTypeMask);
[[nodiscard]] std::optional<SendableFailure> VerifySendableClass(
    const ClassTree&, bool finished, analysis::SemanticBudget = {}, std::uint64_t* work = nullptr);
}
#endif
