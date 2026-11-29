#ifndef ABCD_SOURCE_SENDABLE_CLASS_H_
#define ABCD_SOURCE_SENDABLE_CLASS_H_
#include "class_tree.h"
namespace abcd::source {
// Instance GENERIC needs a checked type binding in addition to primitive bits.
// A local nominal reference is spelled as the erased ESObject: the literal
// keeps only the storage mask, and ESObject recompiles to the same mask
// (AddFieldTypeForTypeReference). NONE and GENERIC combined with a reference
// have no spelling from this projection.
[[nodiscard]] bool PrimitiveSendableType(abc::SendableTypeMask);
[[nodiscard]] bool GenericSendableType(abc::SendableTypeMask);
[[nodiscard]] bool ReferenceSendableType(abc::SendableTypeMask);
[[nodiscard]] std::optional<SendableFailure> VerifySendableClass(
    const ClassTree&, bool finished, analysis::SemanticBudget = {}, std::uint64_t* work = nullptr);
}
#endif
