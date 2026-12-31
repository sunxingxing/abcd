// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/carried_lifetimes.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/capture_tree.h"
#include "../../../src/source/environment_renewal_binding.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/phased_body.h"
#include "../../../src/analysis/phased_value_import.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <type_traits>

#include "abcd/abc/call_type.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;

// A sealed owner can be moved into its immutable heap allocation. A borrowed
// owner cannot be copied into mutable storage with the seal still attached.
static_assert(!std::is_copy_constructible_v<EnvironmentRenewalEvidence>);
static_assert(!std::is_copy_assignable_v<EnvironmentRenewalEvidence>);
static_assert(std::is_move_constructible_v<EnvironmentRenewalEvidence>);
static_assert(std::is_move_assignable_v<EnvironmentRenewalEvidence>);

void CheckDeferredCarrier(const PhasedBody& phase) {
  const auto& graph = phase.Graph();
  const auto& plan = *phase.Cells();
  const auto carry = std::find_if(plan.renewals.begin(), plan.renewals.end(),
      [](const auto& row) { return std::holds_alternative<CarriedCellBinding>(row.binding); });
  test::Check(carry != plan.renewals.end());
  std::optional<OpId> store;
  for (std::uint32_t i = 0; i < plan.operations.size() && !store; ++i) {
    if (plan.operations[i] != carry->cell ||
        !std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation)) continue;
    const auto site = graph.origins[graph.ops[i].origin.value].site;
    if (graph.environment_renewal->proof.coverage[site.value] == EnvironmentRenewalRole::kOrdinary)
      store = OpId{i};
  }
  test::Check(store.has_value());

  // Model the narrow checked-source handoff using a true raw owner. The
  // declarations and store reference here are the tree verifier's inputs.
  constexpr ScopeId scope{0};
  constexpr SymbolId state{0}, pending{1};
  constexpr StmtId declaration{0}, block{1}, loop{2};
  constexpr ExprId value{0}, assignment{1};
  FunctionTree tree{};
  tree.identity = phase.Identity();
  tree.method = phase.Target();
  tree.value_revision = graph.revision;
  tree.cfg_revision = graph.cfg_revision;
  tree.symbols = {{scope, {}, BindingKind::kLocal, DeclarationKind::kLet},
                  {scope, {}, BindingKind::kLocal, DeclarationKind::kLet}};
  tree.statements = {{DeclarationStmt{state, value}, {}}, {BlockStmt{scope, 0, 1, {}}, {}},
                     {LoopStmt{block, {}}, {}}};
  tree.children = {declaration};
  tree.expressions = {{SymbolExpr{pending}, {}}, {AssignmentExpr{SymbolTarget{state}, value}, {}}};
  TreeFlow flow{};
  flow.value_revision = graph.revision;
  flow.cfg_revision = graph.cfg_revision;
  flow.cells.resize(carry->cell.value + 1);
  flow.cells[carry->cell.value] = state;
  flow.carried_accesses.resize(store->value + 1);
  flow.carried_accesses[store->value] = CarriedAccess{carry->cell, CarriedAccessKind::kStore, {}, {}};
  auto original = std::make_shared<OriginalFlow>();
  original->identity = tree.identity;
  original->method = tree.method;
  original->value_revision = graph.revision;
  original->cfg_revision = graph.cfg_revision;
  original->environment_renewal = graph.environment_renewal;
  original->carried_slots.push_back({carry->cell, pending, loop, declaration});
  original->cells.emplace();
  original->cells->bindings.resize(carry->cell.value + 1);
  original->cells->bindings[carry->cell.value] = {{carry->family, carry->slot}, state, scope, declaration, {}};
  original->cells->references.resize(store->value + 1);
  original->cells->references[store->value] = OriginalCellReference{carry->cell, CellAccessKind::kStore, assignment};
  original->operations.resize(store->value + 1);
  original->operations[store->value].life = ValueLife::kLive;
  original->operations[store->value].write = assignment;
  original->definitions = OriginalDefinitions<ExprId>(tree.expressions.size());
  original->definitions.Store(assignment, {OriginalSavedDefinition{ValueId{}, *store}, state, value});
  flow.original = std::move(original);
  CaptureCells request{tree.identity, tree.method, {}, graph.revision, graph.cfg_revision, {}, {}, {}, {}};
  request.deferred.push_back({carry->cell, *store});
  test::Check(!HasDeferredDeclaration({tree, flow}, carry->cell));
  test::Check(std::holds_alternative<std::uint64_t>(VerifyDeferredCaptureTree(request, {tree, flow})));
  std::get<AssignmentExpr>(tree.expressions[assignment.value].expression).target = SymbolTarget{pending};
  test::Check(std::get<CaptureTreeError>(VerifyDeferredCaptureTree(request, {tree, flow})) == CaptureTreeError::kTarget);
}

void CheckCarriedScope(const PhasedBody& phase, const abc::MethodBody& body) {
  const auto& graph = phase.Graph();
  const auto& environments = *phase.CellEnvironments();
  auto plan = *phase.Cells();
  const auto input = phase.TreeInput(body);
  const auto carry = std::find_if(plan.renewals.begin(), plan.renewals.end(),
      [](const auto& row) { return std::holds_alternative<CarriedCellBinding>(row.binding); });
  test::Check(carry != plan.renewals.end());
  std::optional<OpId> creation;
  for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
    if (!std::holds_alternative<ValueFunctionCreation>(graph.ops[i].operation)) continue;
    const CellDemand demand{{i}, {{0}, carry->slot}, CaptureDomain::kSourceAccess};
    if (FindDemandCell(graph, environments, plan, demand) != carry->cell) continue;
    creation = OpId{i};
    plan.demands.push_back(demand);
    break;
  }
  test::Check(creation.has_value());
  auto scopes = std::get<CellLifetimes>(BuildPhasedCellLifetimes(graph, environments, plan, input));
  std::optional<CellScopeEscape> escape;
  const auto build = [&] {
    return BuildCarriedLifetimes(graph, environments, plan, scopes, input, {}, &escape);
  };
  const auto valid = std::get<CarriedLifetimes>(build());
  const auto loop = valid.cells[carry->cell.value]->loop;
  test::Check(!escape);

  // Model the same closure on a side exit outside the loop. The invalid
  // placement is still refused, but now carries the exact retry demand.
  const auto block = graph.ops[creation->value].block;
  const auto original = scopes.blocks[block.value];
  scopes.blocks[block.value] = CellScopeId{0};
  test::Check(std::get<CarryPlacementFailure>(build()).kind == CarryPlacementError::kOwner);
  test::Check(escape && std::holds_alternative<LoopCellScopeEscape>(*escape));
  const auto retry = std::get<LoopCellScopeEscape>(*escape);
  test::Check(retry.access == *creation &&
      retry.loop_header.value == input.control.skeleton.loops[loop.value].header.value);
  test::Check(std::holds_alternative<ValueEnvironmentPush>(graph.ops[retry.allocation.value].operation));
  // Without an enclosing loop for the replacement, no retry can be proposed.
  const auto allocation = graph.ops[retry.allocation.value].block;
  const auto owner = scopes.blocks[allocation.value];
  scopes.blocks[allocation.value] = CellScopeId{0};
  test::Check(std::get<CarryPlacementFailure>(build()).kind == CarryPlacementError::kOwner && !escape);
  scopes.blocks[allocation.value] = owner;
  scopes.blocks[block.value] = original;
  test::Check(std::holds_alternative<CarriedLifetimes>(build()) && !escape);
}

void Run(const std::filesystem::path& path, std::optional<abc::EntityOffset> selected) {
  const auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  // The optional single-method corpus diagnostic uses abc_structure's
  // separate index allowance. Every method still uses the standard grant.
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(
      *file, header));
  bool covered = false;
  for (std::uint32_t i = 0; i < index.methods.size(); ++i) {
    const auto& method = index.methods[i];
    if (!method.code || (selected && method.offset != *selected)) continue;
    const auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method.code));
    if (body.tries.empty()) continue;
    test::Check(!covered);
    covered = true;
    const auto flags = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method.annotations));
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(
        method.code->registers, method.code->arguments, abc::DecodeCallFlags(flags.value)));
    // These bodies need no inherited module facts; the entry-shaped owner
    // isolates working preparation from actual file/creation publication.
    const FunctionContext context(EntryTreeContext(MakeRouteInputIdentity(hash, header), {i}, method.offset, frame));
    const auto default_route = PhasedBody::Build(context, body, nullptr,
        CapturedValues::kLanguage, ClosureWrites::kLanguage);
    const auto* refusal = std::get_if<PhasedFlowFailure>(&default_route);
    test::Check(refusal && refusal->renewal && refusal->renewal->kind == EnvironmentRenewalError::kSourceScope);
    auto prepared = PhasedBody::Build(context, body, nullptr,
        CapturedValues::kLanguage, ClosureWrites::kLanguage, {}, {}, {}, {}, nullptr, {},
        EnvironmentCarryMode::kTopologyOnly);
    if (!std::holds_alternative<PhasedBody>(prepared))
      std::cerr << path << " method " << method.offset.value << " phase preparation alternative " << prepared.index() << '\n';
    auto phases = std::get<PhasedBody>(std::move(prepared));
    CheckDeferredCarrier(phases);
    if (!selected) CheckCarriedScope(phases, body);
    const auto& graph = phases.Graph();
    const auto input = phases.TreeInput(body).input;
    const auto& owner = graph.environment_renewal;
    test::Check(owner && owner == input.environments.renewal &&
        owner->flow.get() == &input.flow && owner->ssa.get() == &input.ssa &&
        owner->CarriedTopology() && !owner->proof.carries.empty());
    test::Check(phases.CellEnvironments());
    test::Check(std::holds_alternative<std::uint64_t>(
        VerifyPhasedValueEnvironments(graph, *phases.CellEnvironments())));
    for (const auto& transfer : owner->proof.transfers) {
      test::Check(transfer.old_token != transfer.new_token);
      const auto working = [&](ExceptionNodeId raw) {
        const auto instruction = input.flow.nodes[raw.value].instruction;
        const auto op = graph.input.sites[instruction.value];
        test::Check(op.has_value());
        const auto& site = graph.ops[op->value];
        const auto& origin = graph.origins[site.origin.value];
        const auto& raw_instruction = input.flow.instructions[instruction.value];
        const bool projected = owner->proof.ResetTransport(instruction);
        test::Check(site.life == (projected ? ValueLife::kRemoved : ValueLife::kLive) &&
            origin.disposition == (projected ? OriginDisposition::kElidedResetTransport : OriginDisposition::kRetained) &&
            origin.site.value == instruction.value && origin.pc == raw_instruction.pc &&
            origin.original == raw_instruction.origin);
        return *op;
      };
      const auto load = working(transfer.read);
      const auto store = working(transfer.store);
      const auto& read = graph.ops[load.value];
      const auto& write = graph.ops[store.value];
      const auto saved = graph.input.values[transfer.saved.value];
      test::Check(std::holds_alternative<ValueLexicalLoad>(read.operation) &&
          std::holds_alternative<ValueLexicalStore>(write.operation) && read.result &&
          write.use_count == 1);
      const auto* stored = std::get_if<ValueId>(&graph.uses[write.first_use.value].operand);
      test::Check(stored && *stored == saved && graph.uses[write.first_use.value].life == write.life);
      if (selected) {
        const auto pc = [&](ExceptionNodeId node) {
          return input.flow.instructions[input.flow.nodes[node.value].instruction.value].pc.value;
        };
        std::cout << "slot " << transfer.old_slot << " PC " << pc(transfer.read)
                  << " -> " << pc(transfer.store) << " saves raw SSA " << transfer.saved.value << '\n';
      }
    }

    // A live store owes the environment proof. A projected store still
    // owes the import proof for its original transport and disposition.
    auto changed = graph;
    const auto restore = input.flow.nodes[owner->proof.transfers.front().store.value].instruction;
    const auto restore_op = *changed.input.sites[restore.value];
    if (owner->proof.ResetTransport(restore)) {
      auto& origin = changed.origins[changed.ops[restore_op.value].origin.value];
      origin.disposition = OriginDisposition::kRetained;
      test::Check(std::holds_alternative<ValueImportFailure>(VerifyImportedPhases(changed, input)));
      origin.disposition = OriginDisposition::kElidedResetTransport;
    } else {
      ++std::get<ValueLexicalStore>(changed.ops[restore_op.value].operation).address.slot.value;
      test::Check(std::holds_alternative<ValueEnvironmentError>(BuildPhasedValueEnvironments(changed)));
    }

    EnvironmentFlow projection{std::get<EnvironmentIndex>(EnvironmentIndex::Build(owner->proof.definitions))};
    projection.before = input.environments.before;
    projection.allocations = input.environments.allocations;
    projection.bindings = input.environments.bindings;
    const auto compared = std::get<std::uint64_t>(VerifyRenewedEnvironmentFlow(*owner, projection));
    const auto replay_work = std::get<std::uint64_t>(VerifyEnvironmentRenewal(input.flow, input.ssa, owner->proof));
    EnvironmentRenewalEvidence unsealed(owner->flow, owner->ssa, owner->proof);
    test::Check(std::get<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(unsealed, projection)).kind ==
        EnvironmentRenewalError::kSourceScope);
    ++projection.bindings.front().binding.slot.value;
    test::Check(std::get<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(*owner, projection)).kind ==
        EnvironmentRenewalError::kSlotMap);
    --projection.bindings.front().binding.slot.value;

    VerifyRenewalTopologyInput(graph);

    // A new owner assembled from the public raw facts has to replay them,
    // even when it shares the real flow and SSA objects with the sealed owner.
    ++unsealed.proof.transfers.front().saved.value;
    test::Check(std::get<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(unsealed, projection)).kind ==
        EnvironmentRenewalError::kCopyValue);
    changed.environment_renewal = std::make_shared<const EnvironmentRenewalEvidence>(std::move(unsealed));
    changed.ops[restore_op.value].operation = graph.ops[restore_op.value].operation;
    test::Check(!changed.environment_renewal->CarriedTopology());
    test::Check(std::get<ValueEnvironmentError>(BuildPhasedValueEnvironments(changed)) ==
        ValueEnvironmentError::kState);
    try {
      VerifyRenewalTopologyInput(changed);
      test::Check(false);
    } catch (TreeStructureError error) {
      test::Check(error == TreeStructureError::kOwnership);
    }

    OriginalFlow original;
    original.environment_renewal = owner;
    try {
      VerifyRenewalBindings(FunctionTree{}, original);
      test::Check(false);
    } catch (TreeStructureError error) {
      test::Check(error == TreeStructureError::kOwnership);
    }
    std::cout << path.filename() << " method " << method.offset.value << " retains "
              << owner->proof.transfers.size() << " raw transfers and "
              << owner->proof.restore_frontiers.size() << " restore frontiers; raw verification work "
              << replay_work << " -> " << compared << '\n';
  }
  test::Check(covered);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 3) {
    Run(argv[1], abcd::abc::EntityOffset{static_cast<std::uint32_t>(std::stoul(argv[2]))});
    return 0;
  }
  test::Check(argc == 2);
  for (const auto* name : {"writable-capture-O0.abc", "writable-capture-O2.abc",
                           "writable-update-O0.abc", "writable-update-O2.abc"})
    Run(std::filesystem::path(argv[1]) / name, {});
}
