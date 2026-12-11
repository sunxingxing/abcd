// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FAMILY_PRINT_H_
#define ABCD_SOURCE_FAMILY_PRINT_H_

#include "function_family.h"
#include "abcd/source/tree_printer.h"

namespace abcd::source {
class ClassTreeContext;
class ConcurrentReferenceProof;
struct ClassNames;
// A computed header belongs to the creator's expression tree. The member
// printer lends an exact output position and the remaining shared budget.
struct ClassKeyOutput {
  std::size_t bytes, allocated_bytes;
  std::uint64_t work;
};
struct ClassKeyWriter {
  analysis::UseId use;
  void* context;
  ClassKeyOutput (*write)(void*, std::size_t, EmitBudget, analysis::SemanticBudget);
};
// Borrowed from the declarations of the exact enclosing class.
struct PrivateFieldPrintScope {
  std::pair<abc::EntityOffset, abc::CodeOffset> owner;
  std::span<const std::uint16_t> ordinals;
};
struct PrintedFamilyDraft {
  std::vector<PrintedFunction> members;
  std::vector<GeneratedRange> functions;
  std::size_t bytes = 0;
  std::size_t allocated_bytes = 0;
  std::size_t retained_bytes = 0;
  // A computed member key runs on the enclosing printer. Its charge follows
  // the caller until that printer returns.
  std::size_t enclosing_key_bytes = 0;
  std::uint64_t work = 0;
  HostOperationSet host_operations;
};
enum class FamilyPositionRetention { kRetain, kWhilePrinting };
// Internal diagnostic syntax only, NOT executable publication. Requires fresh
// unchanged shared family/tree/capture products. Root/global/module enclosure,
// strictness and transitive premises remain unresolved. Inferred names use
// native destination naming or computed-property NamedEvaluation when needed,
// never an invented lexical self binding.
// Trees lacking name evidence remain anonymous diagnostic syntax. Uses
// the SAME iterative printer as verified members, with per-owner event ranges.
// Every range uses absolute UTF-8 byte offsets within this entire draft.
// Realm expressions additionally require an actual destination scope even for
// drafts: there is no diagnostic placeholder spelling for a VM realm identity.
[[nodiscard]] std::variant<PrintedFamilyDraft, TreePrintFailure> PrintFamilyDraft(
    const ConstructedFamily& family, std::ostream& output,
    EmitBudget output_budget = {}, analysis::SemanticBudget scratch = {},
    const GlobalScope* scope = nullptr,
    FamilyPositionRetention positions = FamilyPositionRetention::kRetain);
// Print an entry body in native module scope, with actual nested functions.
// Only the root drops its synthetic module block. Native callable tails may
// omit pure undefined completion; other returns/receiver/coroutines remain.
// This does not establish module bindings
// or class/capture completeness; callers retain those construction obligations.
[[nodiscard]] std::variant<PrintedFamilyDraft, TreePrintFailure> PrintModuleFamilyDraft(
    const ConstructedFamily& family, std::ostream& output,
    EmitBudget output_budget = {}, analysis::SemanticBudget scratch = {},
    const GlobalScope* scope = nullptr,
    std::optional<ModuleDefaultExport> default_export = {});
std::variant<PrintedFamilyDraft, TreePrintFailure> PrintScriptFamilyDraft(
    const ConstructedFamily&, std::ostream&, EmitBudget = {}, analysis::SemanticBudget = {},
    const GlobalScope* = nullptr);
// Root is an actual class-body member; descendants remain ordinary/arrow
// expressions. This is not an object-literal method or standalone function.
// The nearest concurrent proof is borrowed for this synchronous print. Only
// emitted references are observed, after the ordinary destination checks.
[[nodiscard]] std::variant<PrintedFamilyDraft, TreePrintFailure> PrintClassFamilyDraft(
    const ConstructedFamily& family, const ClassTreeContext& context, std::ostream& output,
    EmitBudget output_budget = {}, analysis::SemanticBudget scratch = {},
    const GlobalScope* scope = nullptr, std::size_t indent = 0,
    const ClassNames* prepared = nullptr, const ClassKeyWriter* key = nullptr,
    ConcurrentReferenceProof* concurrent = nullptr, const PrivateFieldPrintScope* private_fields = nullptr);
}  // namespace abcd::source
#endif
