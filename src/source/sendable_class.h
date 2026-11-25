#ifndef ABCD_SOURCE_SENDABLE_CLASS_H_
#define ABCD_SOURCE_SENDABLE_CLASS_H_
#include "class_tree.h"
namespace abcd::source {
// Instance GENERIC needs a checked type binding in addition to primitive bits.
// Local nominal references and NONE have no spelling from this projection.
[[nodiscard]] bool PrimitiveSendableType(abc::SendableTypeMask);
[[nodiscard]] bool GenericSendableType(abc::SendableTypeMask);
[[nodiscard]] std::optional<SendableFailure> VerifySendableClass(
    const ClassTree&, bool finished, analysis::SemanticBudget = {}, std::uint64_t* work = nullptr);
}
#endif
