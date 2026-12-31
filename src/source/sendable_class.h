// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SENDABLE_CLASS_H_
#define ABCD_SOURCE_SENDABLE_CLASS_H_
#include "class_tree.h"
namespace abcd::source {
// Generic and reference storage bits are independent union members.
// The naming plan supplies an import or qualified alias for GENERIC,
// and ESObject or an unqualified erased alias for TYPE_REF.
[[nodiscard]] bool PrimitiveSendableType(abc::SendableTypeMask);
[[nodiscard]] bool GenericSendableType(abc::SendableTypeMask);
[[nodiscard]] bool ReferenceSendableType(abc::SendableTypeMask);
[[nodiscard]] std::optional<SendableFailure> VerifySendableClass(
    const ClassTree&, bool finished);
}
#endif
