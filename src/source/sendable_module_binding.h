// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SENDABLE_MODULE_BINDING_H_
#define ABCD_SOURCE_SENDABLE_MODULE_BINDING_H_

#include "abcd/analysis/value_ir.h"
#include "abcd/abc/method_lookup.h"
#include "abcd/source/source_tree.h"

namespace abcd::source {
struct SendableFunctionStore {
  analysis::LexicalSlot slot;
  analysis::OpId creation, store;
  abc::MethodPosition method;
};
// Identity of the unchanged entry graph and all native function stores owned
// by its sole Sendable head. Reader facts and source declarations use these
// same stores; a slot number independently carries no naming authority.
struct SendableFunctionStorage {
  std::span<const analysis::ValueOp> operations;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  analysis::OpId head;
  std::vector<SendableFunctionStore> stores;
  bool Matches(const analysis::ValueProgram& graph) const {
    return operations.data() == graph.ops.data() && operations.size() == graph.ops.size() &&
        revision == graph.revision && cfg_revision == graph.cfg_revision &&
        head.value < graph.ops.size() &&
        std::holds_alternative<analysis::PushSendableEnvironment>(graph.ops[head.value].operation);
  }
};
// A source module identifier backed by an original module storage write.
// The entry tree must still prove a declaration at this creation before output.
struct SendableModuleBinding {
  analysis::OpId creation;
  analysis::OpId store;
  std::optional<ModuleSymbol> target;
  std::u16string_view name;
  enum class Kind : std::uint8_t { kClass, kFunction };
  Kind kind = Kind::kClass;
};
}  // namespace abcd::source
#endif
