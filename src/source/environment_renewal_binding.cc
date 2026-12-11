// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "environment_renewal_binding.h"

#include <bit>
#include <tuple>

#include "carried_declarations.h"
#include "environment_carry_placement.h"
#include "original_flow.h"
namespace abcd::source {
void VerifyRenewalInput(const analysis::ValueProgram& graph,
                        TreeCheckBudget& budget) {
  if (!graph.environment_renewal) return;
  const auto checked = analysis::VerifyEnvironmentRenewalEvidence(
      *graph.environment_renewal, budget.Remaining());
  if (const auto* failure =
          std::get_if<analysis::EnvironmentRenewalFailure>(&checked))
    throw failure->kind == analysis::EnvironmentRenewalError::kResourceLimit
        ? TreeStructureError::kResourceLimit
    : failure->kind == analysis::EnvironmentRenewalError::kWorkLimit
        ? TreeStructureError::kWorkLimit
        : TreeStructureError::kOwnership;
  budget.Step(std::get<std::uint64_t>(checked));
}
void VerifyRenewalTopologyInput(const analysis::ValueProgram& graph,
                                TreeCheckBudget& budget) {
  const auto& owner = graph.environment_renewal;
  if (!owner || !owner->CarriedTopology()) return VerifyRenewalInput(graph, budget);
  budget.Step();
  RequireTree(owner->flow && owner->ssa && !owner->proof.carries.empty() &&
                  !graph.phases.empty() &&
                  graph.input.sites.size() == owner->flow->instructions.size(),
              TreeStructureError::kOwnership);
  // The working environment check independently rebinds the original
  // phases/operations. This admits that check under the topology-only premise.
}
analysis::EnvironmentRenewalRole CarriedTransferRole(const analysis::ValueProgram& graph,
                                                     analysis::OpId id) {
  using namespace analysis;
  using Role = EnvironmentRenewalRole;
  const auto& owner = graph.environment_renewal;
  if (!owner || !owner->CarriedTopology() || !owner->flow || !owner->ssa || id.value >= graph.ops.size())
    return Role::kOrdinary;
  const auto& op = graph.ops[id.value];
  if (op.origin.value >= graph.origins.size() || op.block.value >= graph.phases.size()) return Role::kOrdinary;
  if (op.exceptional != ExceptionalCompletion::kImpossible || op.before_throw != LanguageEffect::kNone)
    return Role::kOrdinary;
  const auto site = graph.origins[op.origin.value].site;
  if (site.value >= owner->proof.coverage.size()) return Role::kOrdinary;
  const auto role = owner->proof.coverage[site.value];
  if (role != Role::kTransferRead && role != Role::kTransferStore) return Role::kOrdinary;
  const auto access = role == Role::kTransferRead ? LanguageEffect::kLexicalRead : LanguageEffect::kLexicalWrite;
  if (op.normal != (LanguageEffect::kEnvironmentRead | access)) return Role::kOrdinary;
  const auto& before = graph.phases[op.block.value];
  if (before.input.value >= owner->flow->nodes.size()) return Role::kOrdinary;
  const auto& raw = owner->flow->nodes[before.input.value];
  if (raw.phase != ExceptionPhase::kBefore || raw.instruction.value != site.value ||
      raw.successor_count != 1 || raw.successors[0].kind != ExceptionArcKind::kNormal)
    return Role::kOrdinary;
  const auto commit = raw.successors[0].target;
  const auto working = CarriedWorkingOperation(graph, commit);
  if (!working || working->first != id) return Role::kOrdinary;
  if (role == Role::kTransferStore)
    return std::holds_alternative<ValueLexicalStore>(op.operation) ? role : Role::kOrdinary;
  const auto result = owner->ssa->Write(commit);
  return std::holds_alternative<ValueLexicalLoad>(op.operation) && result &&
      result->value < graph.input.values.size() && op.result == graph.input.values[result->value]
      ? role : Role::kOrdinary;
}
bool IsCarriedRestoreOperand(const analysis::ValueProgram& graph, analysis::OpId id,
                             const analysis::OperandUse& use) {
  using namespace analysis;
  if (CarriedTransferRole(graph, id) != EnvironmentRenewalRole::kTransferStore) return false;
  const auto& op = graph.ops[id.value];
  const auto& before = graph.phases[op.block.value];
  const auto reads = graph.environment_renewal->ssa->Reads(before.input);
  const auto* value = std::get_if<ValueId>(&use.operand);
  return reads.size() == 1 && reads[0].value.value < graph.input.values.size() && value &&
      *value == graph.input.values[reads[0].value.value] && use.input &&
      use.input->site == before.instruction && use.input->ordinal == reads[0].ordinal &&
      use.owner == decltype(use.owner){id} && use.role == OperandRole::kStoredValue &&
      use.purpose == ReadPurpose::kOperand && use.life == ValueLife::kLive && !use.incoming;
}
}  // namespace abcd::source

namespace abcd::source {
namespace {
using BindingError = TreeStructureError;
void VerifyCarriedRenewal(const FunctionTree& tree, const OriginalFlow& original,
                         const analysis::EnvironmentRenewalEvidence& owner,
                         TreeCheckBudget& budget) {
  using namespace analysis;
  constexpr auto kInvalid = BindingError::kOwnership;
  RequireTree(tree.identity == original.identity && tree.method == original.method &&
      tree.value_revision == original.value_revision && tree.cfg_revision == original.cfg_revision &&
      tree.identity.contract == SourceContract::kLanguageSourceV10 && owner.flow &&
      owner.CarriedTopology() && original.cells && original.environments &&
      original.environments->flow.renewal == original.environment_renewal, kInvalid);
  const auto& proof = owner.proof;
  const auto& flow = *owner.flow;
  const auto& bindings = original.cells->bindings;
  RequireTree(!proof.carries.empty() && original.carried_slots.size() == proof.carries.size() &&
      original.carried_accesses.size() == original.operations.size(), kInvalid);
  using Key = std::pair<EnvironmentId, std::uint16_t>;
  const auto key = [](const EnvironmentCarry& carry) { return Key{carry.family, carry.slot}; };
  std::vector<const OriginalCarriedSlot*> slots;
  std::vector<std::optional<CellId>> carried;
  std::vector<std::uint8_t> pending;
  budget.Array(slots, bindings.size());
  budget.Array(carried, proof.carries.size());
  budget.Array(pending, tree.symbols.size());
  const auto find = [&](const LexicalBinding& storage) -> std::optional<std::size_t> {
    const auto* family = std::get_if<EnvironmentId>(&storage.environment);
    if (!family) return {};
    budget.Step(1 + std::bit_width(proof.carries.size()));
    const auto searched = Key{*family, storage.slot.value};
    const auto it = std::lower_bound(proof.carries.begin(), proof.carries.end(), searched,
        [&](const EnvironmentCarry& row, Key value) { return key(row) < value; });
    if (it == proof.carries.end() || key(*it) != searched) return {};
    return static_cast<std::size_t>(it - proof.carries.begin());
  };
  for (const auto& slot : original.carried_slots) {
    budget.Step();
    RequireTree(slot.cell.value < bindings.size() && !slots[slot.cell.value] &&
        slot.pending.value < pending.size() && !pending[slot.pending.value], kInvalid);
    const auto& binding = bindings[slot.cell.value];
    const auto found = find(binding.storage);
    RequireTree(found && !carried[*found] && binding.declaration == slot.declaration &&
        !binding.activation && binding.binding.value < tree.symbols.size() &&
        binding.scope == tree.symbols[binding.binding.value].scope &&
        VerifyCarriedDeclaration(tree, slot.loop, slot.ordinal, slot.declaration,
            binding.binding, slot.pending), kInvalid);
    slots[slot.cell.value] = &slot;
    carried[*found] = slot.cell;
    pending[slot.pending.value] = 1;
  }

  std::vector<std::uint8_t> replacements;
  std::vector<std::uint32_t> expected_seeds;
  std::vector<std::optional<EnvironmentId>> initial_families;
  budget.Array(replacements, proof.allocations.size());
  budget.Array(expected_seeds, proof.families.size());
  budget.Array(initial_families, flow.instructions.size());
  for (const auto& event : proof.events) {
    budget.Step();
    replacements[event.new_environment.value] = 1;
  }
  for (const auto& allocation : proof.allocations) {
    budget.Step();
    const auto environment = allocation.environment;
    if (replacements[environment.value]) continue;
    const auto family = proof.families[environment.value];
    const auto site = flow.nodes[allocation.instruction].instruction;
    initial_families[site.value] = family;
    ++expected_seeds[family.value];
  }
  const auto site_of = [&](std::size_t op) {
    RequireTree(op < original.operations.size(), kInvalid);
    const auto& operation = original.operations[op];
    RequireTree(operation.origin.value < original.origins.size() && operation.life == ValueLife::kLive, kInvalid);
    const auto site = original.origins[operation.origin.value].site;
    RequireTree(site.value < flow.instructions.size(), kInvalid);
    return site;
  };
  std::vector<std::uint32_t> actual_seeds;
  std::vector<std::pair<CellId, InputSiteId>> seen;
  budget.Array(actual_seeds, bindings.size());
  budget.Array(seen, original.carried_seeds.size());
  std::size_t n = 0;
  for (const auto& seed : original.carried_seeds) {
    budget.Step();
    RequireTree(seed.cell.value < slots.size() && slots[seed.cell.value], kInvalid);
    const auto& slot = *slots[seed.cell.value];
    const auto site = site_of(seed.allocation.value);
    const auto family = initial_families[site.value];
    RequireTree(family && bindings[seed.cell.value].storage.environment == EnvironmentRef{*family} &&
        VerifyCarriedSeed(tree, seed.statement, slot.pending,
            {original.operations[seed.allocation.value].origin.value}), kInvalid);
    ++actual_seeds[seed.cell.value];
    seen[n++] = {seed.cell, site};
  }
  std::sort(seen.begin(), seen.end(), [&](const auto& a, const auto& b) {
    budget.Step(); return a < b;
  });
  for (std::size_t i = 1; i < seen.size(); ++i) {
    budget.Step(); RequireTree(seen[i - 1] < seen[i], kInvalid);
  }
  for (std::size_t i = 0; i < carried.size(); ++i) {
    budget.Step();
    RequireTree(carried[i] && actual_seeds[carried[i]->value] != 0 &&
        actual_seeds[carried[i]->value] == expected_seeds[proof.carries[i].family.value], kInvalid);
  }
  // Rebind each working lexical occurrence against immutable original roles.
  // No restore can masquerade as a write to the closure's retired generation.
  std::vector<std::uint8_t> matched;
  budget.Array(matched, original.operations.size());
  for (const auto& bound : original.environments->flow.bindings) {
    budget.Step();
    const auto cell = find(bound.binding);
    if (!cell) continue;
    const auto i = bound.instruction;
    const auto site = site_of(i);
    const auto& entry = original.carried_accesses[i];
    const auto& operation = flow.instructions[site.value].operation;
    const auto role = proof.coverage[site.value];
    if (original.operations[i].elided_carried_load) {
      RequireTree(!entry && !original.operations[i].expression && !matched[i] &&
          role == EnvironmentRenewalRole::kOrdinary && std::holds_alternative<LexicalLoad>(operation), kInvalid);
      matched[i] = 1;
      continue;
    }
    RequireTree(entry && carried[*cell] == entry->cell &&
        original.operations[i].expression == entry->expression && !matched[i], kInvalid);
    const auto kind = std::holds_alternative<LexicalLoad>(operation)
        ? (role == EnvironmentRenewalRole::kTransferRead ? OriginalCarriedAccessKind::kSnapshot : OriginalCarriedAccessKind::kLoad)
        : (role == EnvironmentRenewalRole::kTransferStore ? OriginalCarriedAccessKind::kRestore : OriginalCarriedAccessKind::kStore);
    RequireTree((std::holds_alternative<LexicalLoad>(operation) || std::holds_alternative<LexicalStore>(operation)) &&
        entry->kind == kind && (!entry->pending || role == EnvironmentRenewalRole::kOrdinary) &&
        entry->binding == (entry->pending || kind == OriginalCarriedAccessKind::kRestore
            ? slots[entry->cell.value]->pending : bindings[entry->cell.value].binding), kInvalid);
    matched[i] = 1;
  }
  for (std::size_t i = 0; i < matched.size(); ++i) {
    budget.Step();
    const auto& entry = original.carried_accesses[i];
    if (!entry) continue;
    RequireTree(entry->cell.value < slots.size(), kInvalid);
    if (!slots[entry->cell.value] || matched[i]) continue;
    const auto& checked = original.operations[i].initialized_guard;
    RequireTree(entry->kind == OriginalCarriedAccessKind::kGuard && !entry->name && checked &&
        entry->load == checked->load && checked->load.value < original.carried_accesses.size(), kInvalid);
    const auto& source = original.carried_accesses[checked->load.value];
    RequireTree(source && source->kind == OriginalCarriedAccessKind::kLoad &&
        source->cell == entry->cell && source->binding == entry->binding &&
        source->expression == entry->expression && source->pending == entry->pending, kInvalid);
  }
}
}  // namespace

void VerifyRenewalBindings(const FunctionTree& tree,
                           const OriginalFlow& original,
                           TreeCheckBudget& budget) {
  if (!original.environment_renewal) return;
  const auto& owner = *original.environment_renewal;
  if (owner.CarriedTopology()) {
    VerifyCarriedRenewal(tree, original, owner, budget);
  } else {
    RequireTree(original.carried_slots.empty() && original.carried_seeds.empty(), BindingError::kOwnership);
    const auto checked =
      analysis::VerifyEnvironmentRenewalEvidence(owner, budget.Remaining());
    if (const auto* failure =
            std::get_if<analysis::EnvironmentRenewalFailure>(&checked))
      throw failure->kind == analysis::EnvironmentRenewalError::kResourceLimit
          ? TreeStructureError::kResourceLimit
      : failure->kind == analysis::EnvironmentRenewalError::kWorkLimit
          ? TreeStructureError::kWorkLimit
          : TreeStructureError::kOwnership;
    budget.Step(std::get<std::uint64_t>(checked));
  }
  RequireTree(original.cells.has_value(), TreeStructureError::kOwnership);
  if (owner.proof.resets.empty()) return;
  std::vector<std::uint32_t> loop_depth;
  budget.Array(loop_depth, tree.scopes.size());
  for (const auto& statement : tree.statements) {
    budget.Step();
    std::optional<StmtId> body;
    if (const auto* l = std::get_if<LoopStmt>(&statement.statement))
      body = l->body;
    if (const auto* l = std::get_if<ForOfStmt>(&statement.statement))
      body = l->body;
    if (const auto* l = std::get_if<ForInStmt>(&statement.statement))
      body = l->body;
    if (body) {
      const auto* block =
          std::get_if<BlockStmt>(&tree.statements[body->value].statement);
      RequireTree(block, TreeStructureError::kOwnership);
      loop_depth[block->scope.value] = 1;
    }
  }
  std::vector<std::uint32_t> heads, next, pending;
  budget.Array(heads, tree.scopes.size());
  budget.Array(next, tree.scopes.size());
  budget.Array(pending, tree.scopes.size());
  std::fill(heads.begin(), heads.end(), UINT32_MAX);
  std::fill(next.begin(), next.end(), UINT32_MAX);
  std::size_t count = 0;
  for (std::uint32_t s = 0; s < tree.scopes.size(); ++s) {
    budget.Step();
    if (const auto parent = tree.scopes[s].parent) {
      RequireTree(parent->value < tree.scopes.size(),
                  TreeStructureError::kOwnership);
      next[s] = heads[parent->value];
      heads[parent->value] = s;
    } else
      pending[count++] = s;
  }
  for (std::size_t cursor = 0; cursor < count; ++cursor) {
    const auto s = pending[cursor];
    for (auto child = heads[s]; child != UINT32_MAX; child = next[child]) {
      budget.Step();
      RequireTree(count < pending.size(), TreeStructureError::kOwnership);
      loop_depth[child] += loop_depth[s];
      pending[count++] = child;
    }
  }
  RequireTree(count == tree.scopes.size(), TreeStructureError::kOwnership);
  using Key = std::tuple<std::uint32_t, std::uint16_t, std::uint32_t>;
  std::vector<Key> cells;
  budget.Admit(original.cells->bindings.size(), sizeof(Key));
  cells.reserve(original.cells->bindings.size());
  budget.Admit(cells.capacity() - original.cells->bindings.size(), sizeof(Key));
  for (std::uint32_t c = 0; c < original.cells->bindings.size(); ++c) {
    const auto& b = original.cells->bindings[c];
    if (const auto* e =
            std::get_if<analysis::EnvironmentId>(&b.storage.environment))
      cells.emplace_back(e->value, b.storage.slot.value, c);
  }
  std::sort(cells.begin(), cells.end(), [&](auto a, auto b) {
    budget.Step();
    return a < b;
  });
  for (const auto& reset : owner.proof.resets) {
    budget.Step(1 + std::bit_width(cells.size()));
    const auto it = std::lower_bound(cells.begin(), cells.end(),
                                     Key{reset.family.value, reset.slot, 0});
    RequireTree(it != cells.end() && std::get<0>(*it) == reset.family.value &&
                    std::get<1>(*it) == reset.slot,
                TreeStructureError::kOwnership);
    const auto& cell = original.cells->bindings[std::get<2>(*it)];
    RequireTree(cell.declaration && cell.scope.value < loop_depth.size() &&
                    loop_depth[cell.scope.value] > 0,
                TreeStructureError::kOwnership);
    const auto& d = tree.statements[cell.declaration->value];
    const auto* declaration = std::get_if<DeclarationStmt>(&d.statement);
    RequireTree(declaration && declaration->symbol == cell.binding &&
                    declaration->initializer &&
                    tree.symbols[cell.binding.value].scope == cell.scope &&
                    tree.symbols[cell.binding.value].declaration ==
                        DeclarationKind::kLet,
                TreeStructureError::kOwnership);
    // The original initialization operation, not an allocation anchor or a
    // later copy, owns this declaration's successful binding Commit.
    const auto instruction =
        owner.flow->nodes[reset.initializer.value].instruction.value;
    RequireTree(
        instruction < original.operations.size() &&
            original.operations[instruction].statement == cell.declaration,
        TreeStructureError::kOwnership);
  }
}
}  // namespace abcd::source
