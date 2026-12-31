// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MODULE_ALIASES_H_
#define ABCD_SOURCE_MODULE_ALIASES_H_

#include <functional>
#include "abcd/abc/method_body.h"
#include "abcd/source/exception_region_failure.h"
#include "evaluation_plan.h"
#include "function_syntax.h"
#include "function_values.h"
#include "module_reads.h"
#include "expression_constants.h"
#include "abcd/source/record_module_context.h"

namespace abcd::source {
struct ModuleWriteBinding {
  analysis::OpId operation;
  ModuleStoreConstant binding;
};
struct ModuleAliases {
  RouteInputIdentity identity;
  abc::EntityOffset method;
  abc::EntityOffset record;
  ModuleOwnerId owner;
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  std::vector<ModuleEvaluation> evaluations;
  std::vector<ModuleSyntax> aliases;
  // Append at first_name in the caller's FunctionSyntax name arena. Names are
  // metadata spellings or checked anonymous-slot spellings with Synthesized
  // evidence; never executable source. Guard names retain raw metadata.
  NameId first_name;
  std::vector<std::u16string> names;
  // Actual retained writes into bindings initialized at callable creation.
  // These are assignments only; declaration ownership stays in the record.
  std::vector<ModuleWriteBinding> writes;
  std::vector<ModuleEvaluation> signature_evaluations;
  // Bound for the record's module entry: its local aliases are entry-owned
  // declarations (local, mutable `let`), never references.
  bool entry = false;
  // First write relying on the record's provisional ambient storage.
  // The family must discharge this against the actual entry binding.
  std::optional<abc::CodeOffset> ambient_write;
};
enum class ModuleAliasError : std::uint8_t {
  kIdentity, kCoverage, kGuardName, kResourceLimit, kWorkLimit, kInitialization
};
struct ModuleAliasFailure {
  std::variant<ModuleAliasError, ModuleGuardError, ModuleReadFailure,
      abc::MetadataError> cause;
  std::optional<abc::CodeOffset> pc;
};
// Borrow the graph and its guards for this synchronous binding pass. Default
// expressions use the original graph, while the body owns the residual graph.
struct NormalModuleInput {
  const FunctionValues& owner;
  const analysis::ValueProgram& graph;
  const ModuleGuards& guards;
  NormalModuleInput(const FunctionValues& input)
      : owner(input), graph(input.graph), guards(input.modules) {}
  NormalModuleInput(const FunctionValues& input, const analysis::ValueProgram& original,
                    const ModuleGuards& checked)
      : owner(input), graph(original), guards(checked) {}
};
// Re-resolve the actual record table and guarded/initialized read proof. Source
// symbols use canonical record binding order: external slots, then local slots
// (NOT local-export rows). Thus siblings agree independently of which bindings
// they read. The caller owns the record->ModuleOwnerId assignment.
// ReadOnly requests bind reads (the record proves its own first stores).
// Mutable requests also bind actual callable writes; the request grants nothing.
// A local alias becomes mutable only for actual Language writes with an
// immutable initialized-entry premise. Metadata alone grants no writes.
// This binds metadata/name/evaluation obligations only. It is NOT a TDZ,
// cyclic-initialization, scope, dependency or executable-publication proof.
// File/index/input/verified working IR/context are unchanged and caller-admitted.
[[nodiscard]] std::variant<ModuleAliases, ModuleAliasFailure> BindModuleAliases(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const FunctionInput& input,
    NormalModuleInput source, const RecordModuleContext& context,
    ModuleOwnerId owner, NameId first_name = {},
    ModuleAccess access = ModuleAccess::kReadOnly);

struct PhasedModuleInput {
  const RouteInputIdentity& identity;
  abc::EntityOffset method;
  abc::EntityOffset record;
  const analysis::PhasedValueInput& phases;
  const analysis::ValueProgram& graph;
  const ModuleGuards& guards;
  const ModuleSlotSet* entry_modules = nullptr;
  // The record's module entry: its stores initialize the record's own
  // bindings. Each is bound as a candidate here; the family first-store
  // adapter proves which store declares and that it dominates the others.
  bool entry = false;
};
// Borrowed only during synchronous family reads. The family resolves a
// slot against the physical creators of this particular closure.
using CapturedRangeLookup = std::function<std::optional<FrameSlotRangeEvidence>(
    abc::CodeOffset, analysis::CapturedSlot)>;
// Caller-owned record table and file/index, reused across sibling methods.
// Do not rediscover packaging or scan every record for every method.
struct PhasedModuleBinding {
  const corpus::AbcFile& file;
  const abc::Header& header;
  const abc::MetadataIndex& index;
  const RecordModuleContext& record;
  ModuleOwnerId owner;
  CapturedRangeLookup lookup_range{};
  // Synchronous proof over the current class creator and one closure.
  std::function<bool(const abc::BodyInstruction&)> shifted_closure_out_of_range{};
};
// Same metadata binder, but original pair correspondence is phase-aware.
// Input identity/body/callable ownership and record publication remain owner
// obligations; this adapter neither fabricates a FunctionInput nor drops phases.
[[nodiscard]] std::variant<ModuleAliases, ModuleAliasFailure> BindPhasedModuleAliases(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const PhasedModuleInput& input,
    const RecordModuleContext& context, ModuleOwnerId owner, NameId first_name = {});

enum class ModuleAliasTreeError : std::uint8_t {
  kIdentity, kRevision, kCoverage, kTarget, kName, kAccess,
  kResourceLimit, kWorkLimit
};
// Like capture/tree correspondence, consumes fresh unchanged binding evidence
// and a tree/evaluation pair that passed shared structural/semantic checks.
// Checks the ACTUAL aliases and evaluation targets, not just their input syntax.
// Does not certify the record owner assignment or module initialization order.
[[nodiscard]] std::variant<std::uint64_t, ModuleAliasTreeError> VerifyModuleAliasTree(
    const ModuleAliases& bindings, const EvaluationPlan& evaluation,
    const FunctionTree& tree,
    std::span<const ModuleSyntax> additional = {});
}  // namespace abcd::source
#endif
