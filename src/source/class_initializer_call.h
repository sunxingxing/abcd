// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CLASS_INITIALIZER_CALL_H_
#define ABCD_SOURCE_CLASS_INITIALIZER_CALL_H_
#include "abcd/analysis/value_ir.h"
namespace abcd::source {
// A class static-field initializer: its DEFINEMETHOD on the class and the
// single zero-argument call with the class as receiver. In phased graphs the
// receiver is the actual call operand, a pure register copy of the class.
struct ClassInitializerCall {
  analysis::OpId creation;
  analysis::OpId method;
  analysis::OpId call;
  analysis::ValueId receiver;
  bool operator==(const ClassInitializerCall&) const = default;
};
enum class ClassInitializerKind : std::uint8_t { kStatic, kInstance };
// The closure that supplies the fields and the enclosing class have distinct
// creation operations. Binding the closure does not prove initialization at
// either the static call or a later constructor activation.
struct ClassInitializerOccurrence {
  analysis::OpId creation;
  analysis::OpId method;
  ClassInitializerKind kind;
  // A committed write of this invocation's own class, in its original
  // Sendable head. Only the actual static initializer borrows this fact.
  std::optional<analysis::LexicalSlot> sendable_receiver;
  // Set only by the original class and stored instance-initializer resolver.
  // This is the class creation PC, not the initializer method's creation PC.
  std::optional<abc::CodeOffset> private_class;
  std::uint16_t private_field_count = 0;
};
}  // namespace abcd::source
#endif
