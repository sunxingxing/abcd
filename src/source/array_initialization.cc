// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "array_initialization.h"
#include "cell_evaluation.h"
#include "effect_order.h"
#include "phase_corridor.h"
#include "evaluation_liveness.h"
#include "literal_plan.h"
#include "../analysis/value_phi.h"
#include "../analysis/value_edits.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <charconv>
#include <limits>
#include <new>
#include <stdexcept>
#include <tuple>
namespace abcd::source {
ArrayLengthAccess ArrayLengthOperation(const analysis::ValueOp& op,
    const ExpressionConstant& constant, std::span<const std::u16string> names) {
  using namespace analysis;
  const auto* name = std::get_if<NameId>(&constant);
  if (!name || name->value >= names.size() || names[name->value] != u"length")
    return ArrayLengthAccess::kNone;
  if (const auto* read = std::get_if<ValueNamedRead>(&op.operation);
      read && read->lookup == PropertyLookup::kObject) return ArrayLengthAccess::kRead;
  if (const auto* write = std::get_if<ValueOwnWrite>(&op.operation);
      write && write->kind == OwnWriteKind::kStore && write->name_setting == PropertyNameSetting::kNone)
    return ArrayLengthAccess::kWrite;
  return ArrayLengthAccess::kNone;
}
namespace {
using namespace analysis;
using Error = ArrayInitializationError;
void Require(bool ok, Error error) { if (!ok) throw error; }
template<class Record>
void VisitMetadata(const ValueProgram& graph, ExpressionConstants constants,
    std::span<const std::u16string> names, Record record) {
  Require(constants.operations.size() == graph.ops.size(), Error::kCorrespondence);
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive) {
      record(i, std::nullopt, ArrayLengthAccess::kNone);
      continue;
    }
    std::optional<std::uint32_t> count;
    if (const auto* allocation = std::get_if<ValueArrayAllocation>(&op.operation); allocation && allocation->literal) {
      const auto* buffer = std::get_if<AggregateConstant>(&constants.operations[i]);
      Require(buffer && buffer->kind == AggregateKind::kArray && buffer->first <= constants.properties.size() &&
          buffer->count <= constants.properties.size() - buffer->first, Error::kDefinition);
      // The pool adapter materializes a dense array prefix, not object keys.
      // Recheck its textual boundary here; index identity stays numeric below.
      for (std::uint32_t p = 0; p < buffer->count; ++p) {
        const auto key = constants.properties[buffer->first + p].key;
        Require(key.value < names.size(), Error::kDefinition);
        constexpr auto kIndexDigits = std::numeric_limits<std::uint32_t>::digits10 + 1;
        char digits[kIndexDigits]; const auto text = std::to_chars(digits, digits + kIndexDigits, p);
        Require(text.ec == std::errc{} && names[key.value].size() == static_cast<std::size_t>(text.ptr - digits), Error::kDefinition);
        for (std::size_t n = 0; n < names[key.value].size(); ++n) {
          Require(names[key.value][n] == static_cast<char16_t>(digits[n]), Error::kDefinition);
        }
      }
      count = buffer->count;
    }
    record(i, count, ArrayLengthOperation(op, constants.operations[i], names));
  }
}
ArrayInitializationMetadata Metadata(const ValueProgram& graph, ExpressionConstants constants,
    std::span<const std::u16string> names) {
  Require(constants.operations.size() == graph.ops.size(), Error::kCorrespondence);
  ArrayInitializationMetadata result;
  result.buffers.resize(graph.ops.size()); result.lengths.resize(graph.ops.size());
  VisitMetadata(graph, constants, names, [&](std::size_t i, std::optional<std::uint32_t> count, ArrayLengthAccess length) {
    result.buffers[i] = count;
    result.lengths[i] = length;
  });
  return result;
}
void CheckMetadata(const ValueProgram& graph, const ArrayInitializationPlan& plan,
    SourceContract contract, ExpressionConstants constants, std::span<const std::u16string> names) {
  Require(IsSourceContract(contract), Error::kContract);
  Require(plan.contract == contract && plan.revision == graph.revision &&
      plan.cfg_revision == graph.cfg_revision && plan.metadata.buffers.size() == graph.ops.size() &&
      plan.metadata.lengths.size() == graph.ops.size(), Error::kCorrespondence);
  VisitMetadata(graph, constants, names, [&](std::size_t i, std::optional<std::uint32_t> count, ArrayLengthAccess length) {
    Require(plan.metadata.buffers[i] == count && plan.metadata.lengths[i] == length,
        Error::kCorrespondence);
  });
}
}  // namespace
std::variant<std::vector<std::optional<std::uint32_t>>, ArrayInitializationError>
ArrayBufferCounts(const ValueProgram& graph, ExpressionConstants constants, std::span<const std::u16string> names) {
  try {
    auto metadata = Metadata(graph, constants, names);
    return std::move(metadata.buffers);
  } catch (ArrayInitializationError error) { return error;
  } catch (const std::bad_alloc&) { return ArrayInitializationError::kResourceLimit;
  } catch (const std::length_error&) { return ArrayInitializationError::kResourceLimit; }
}
namespace {
class Construction {
 public:
  Construction(const ValueProgram& graph, SourceContract contract, const ArrayInitializationMetadata& metadata, const EvaluationPlan* phases, EvaluationInputSite* failure = nullptr,
      const PrepareLiteralFields* prepare_fields = nullptr)
      : g_(graph), contract_(contract), metadata_(metadata), evaluation_(phases), failure_(failure),
        prepare_fields_(prepare_fields), fields_(phases && phases->literals ? &*phases->literals : nullptr) {}
  ArrayInitializationPlan Run(const ArrayInitializationPlan* supplied) {
    Require(IsSourceContract(contract_), Error::kContract);
    Require(metadata_.buffers.size() == g_.ops.size() && metadata_.lengths.size() == g_.ops.size(), Error::kCorrespondence);
    if (evaluation_ && !g_.phases.empty()) {
      const auto live = VerifyElidedPureEvaluations(g_, *evaluation_);
      if (const auto* error = std::get_if<EvaluationFailure>(&live))
        throw *error == EvaluationError::kResourceLimit ? Error::kResourceLimit :
            *error == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kCorrespondence;
    }
    auto flow = BuildEffectOrder(g_);
    if (const auto* error = std::get_if<ValueAvailabilityError>(&flow))
      throw *error == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit :
          *error == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit : Error::kCorrespondence;
    effects_ = std::get<EffectOrder>(std::move(flow));
    auto identities = AnalyzeValueIdentities(g_);
    if (const auto* error = std::get_if<ValueSimplifyError>(&identities))
      throw *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit :
          *error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit : Error::kCorrespondence;
    identity_ = std::get<ValueIdentities>(std::move(identities));
    auto storage = DiscoverStorage();
    ArrayInitializationPlan result{g_.revision, g_.cfg_revision, contract_};
    result.metadata = std::move(storage.metadata);
    result.owners = std::move(storage.owners);
    result.selection_order.resize(Operands(result));
    std::vector<ExecutionAnchor> anchors; anchors.resize(g_.ops.size());
    std::size_t steps = 0, arrays = 0;
    for (std::size_t i = 0; i < g_.ops.size(); ++i) {
      if (arrays_[i]) { ++arrays; anchors[i] = ExecutionAnchor::kRequired; }
      if (result.owners[i] && !arrays_[result.owners[i]->value]) result.owners[i].reset();
      if (result.owners[i]) { ++steps; anchors[i] = ExecutionAnchor::kRequired; }
    }
    // Within one array, each successful definition must dominate the next.
    // Group all writes using one dominance index, then prove must-execute and
    // effect order for the composed expression in Replay. Another array's
    // allocation between two writes is not part of this array's cursor.
    std::vector<OpId> storage_order; storage_order.resize(steps);
    std::size_t storage_size = 0;
    for (std::uint32_t i = 0; i < result.owners.size(); ++i) {
      if (result.owners[i]) storage_order[storage_size++] = OpId{i};
    }
    const auto key = [&](OpId id) {
      const auto& op = g_.ops[id.value];
      return std::tuple{*result.owners[id.value], effects_->Dominators().nodes[op.block.value].begin, op.order};
    };
    std::sort(storage_order.begin(), storage_order.end(), [&](OpId left, OpId right) {
      return key(left) < key(right);
    });
    result.arrays.resize(arrays); result.steps.resize(steps);
    array_indices_.resize(g_.ops.size());
    std::size_t group = 0, step = 0;
    for (std::size_t i = 0; i < arrays_.size(); ++i) {
      if (!arrays_[i]) continue;
      const OpId allocation{static_cast<std::uint32_t>(i)};
      const auto prefix = Prefix(allocation);
      array_indices_[i] = group;
      auto& array = result.arrays[group++];
      array = {allocation, static_cast<std::uint32_t>(step), 0, prefix};
      ArrayCursor current{{}, prefix}, represented = current;
      auto previous = allocation;
      while (step < steps && result.owners[storage_order[step].value] == allocation) {
        const auto next = storage_order[step];
        const auto& op = g_.ops[next.value];
        Require(effects_.Before(g_, previous, op.block, op.order), Error::kOrder);
        ArrayInitializationStep item{next, ArrayStepKind::kElement, current, current, {}};
        if (std::holds_alternative<ValueArraySpread>(op.operation)) {
          const auto* input = std::get_if<ValueId>(&Input(op, 1));
          const auto canonical = input ? Canonical(*input) : ValueId{};
          const auto* producer = input ? std::get_if<OpResult>(&g_.values[canonical.value].origin) : nullptr;
          const bool dynamic = producer && std::holds_alternative<ValueInvoke>(g_.ops[producer->op.value].operation);
          if (dynamic) {
            const auto& start = g_.ops[allocation.value];
            Require(contract_ == SourceContract::kLanguageSourceV10 && !prefix && !array.count &&
                !std::get<ValueArrayAllocation>(start.operation).literal &&
                (step + 1 == steps || result.owners[storage_order[step + 1].value] != allocation ||
                 (LengthRead(storage_order[step + 1]) &&
                  (step + 2 == steps || result.owners[storage_order[step + 2].value] != allocation))) &&
                g_.values[canonical.value].domain.IsLanguage() &&
                ValueAvailableAt(g_, effects_->Dominators(), canonical, start.block, start.order), Error::kCursor);
            item.kind = ArrayStepKind::kOffsetSpread;
          } else {
            const auto index = Cursor(Input(op, 1));
            (void)Elisions(current, index);
            item.elisions_before = Elisions(represented, index);
            item.kind = ArrayStepKind::kSpread;
          }
          array.has_spread = true;
          item.value = UseId{op.first_use.value + 2};
          current = {next, 0}; cursors_[Canonical(*op.result).value] = current;
        } else if (LengthRead(next)) {
          Require(op.use_count == 1 && op.result, Error::kDefinition);
          Role(op, 0, OperandRole::kBase); item.kind = ArrayStepKind::kLength;
          cursors_[Canonical(*op.result).value] = current;
        } else if (LengthWrite(next)) {
          const auto& write = std::get<ValueOwnWrite>(op.operation);
          Require(write.kind == OwnWriteKind::kStore && write.name_setting == PropertyNameSetting::kNone &&
              op.use_count == 2 && !op.result, Error::kDefinition);
          Role(op, 0, OperandRole::kBase); Role(op, 1, OperandRole::kStoredValue);
          const auto length = Cursor(Input(op, 1));
          (void)Elisions(current, length);
          // A relative length can overflow the VM's uint32 bound. Preserve
          // the final setter's throw order; an intermediate bound check would
          // need an upper bound on the preceding iteration count.
          if (length.spread && length != current)
            Require(step + 1 == steps || result.owners[storage_order[step + 1].value] != allocation,
                Error::kCursor);
          item.kind = ArrayStepKind::kExtend;
          current = length;
        } else if (const auto* unary = std::get_if<ValueUnary>(&op.operation)) {
          Require(unary->op == UnaryOperator::kIncrement && op.use_count == 1 && op.result, Error::kCursor);
          item.kind = ArrayStepKind::kAdvance;
          auto advanced = Cursor(Input(op, 0)); Require(advanced.offset < UINT64_MAX, Error::kCursor);
          ++advanced.offset; cursors_[Canonical(*op.result).value] = advanced;
        } else {
          const auto* indexed = std::get_if<ValueIndexedWrite>(&op.operation);
          Require(indexed || std::holds_alternative<ValueComputedOwnWrite>(op.operation), Error::kDefinition);
          Require(!indexed || indexed->kind == IndexedDefinition::kOwnStore, Error::kDefinition);
          Require(!op.result && op.use_count == (indexed ? 2U : 3U), Error::kDefinition);
          Role(op, 0, OperandRole::kBase);
          if (indexed) {
            auto element = IndexedArrayElement(g_, next, current, ArrayIndexPlacement::kElisions);
            if (const auto* error = std::get_if<Error>(&element)) throw *error;
            item = std::get<ArrayInitializationStep>(element);
            item.elisions_before = Elisions(represented, {current.spread, item.after.offset - 1});
            current = item.after;
          } else {
            const auto index = Cursor(Input(op, 1));
            (void)Elisions(current, index);
            item.elisions_before = Elisions(represented, index);
            Role(op, 1, OperandRole::kKey);
            item.value = UseId{op.first_use.value + 2};
            Require(
                g_.uses[item.value->value].role == OperandRole::kStoredValue,
                Error::kDefinition);
            Require(index.offset < UINT32_MAX, Error::kCursor);
            current = {index.spread, index.offset + 1};
          }
        }
        if (item.value) represented = current;
        item.after = current;
        result.steps[step++] = item; ++array.count; previous = next;
      }
      array.trailing_elisions = Elisions(represented, current);
      finals_[i] = previous;
    }
    std::optional<PhaseCorridors> corridors;
    if (!g_.phases.empty()) {
      Require(evaluation_ != nullptr, Error::kCatch);
      corridors.emplace(g_, *evaluation_, PhaseLiteralIntervals::kExclude);
    }
    for (std::uint32_t i = 0; i < g_.ops.size(); ++i) {
      if (result.Mutation(OpId{i})) anchors[i] = ExecutionAnchor::kRequired;
      if (operand_arrays_[i] && (!corridors || !StablePhiRead({i}, result, *corridors)))
        anchors[i] = ExecutionAnchor::kRequired;
    }
    // Receiver proofs discharge the VM checks as language effects. A check
    // explicitly paired with an owned read still has its original anchor.
    const auto receiver_guards = evaluation_ ? std::span<const OpId>{evaluation_->receiver_guards} :
        std::span<const OpId>{};
    auto ordered = BuildEffectOrder(g_, {}, anchors, receiver_guards);
    if (const auto* error = std::get_if<ValueAvailabilityError>(&ordered))
      throw *error == ValueAvailabilityError::kResourceLimit ? Error::kResourceLimit :
          *error == ValueAvailabilityError::kWorkLimit ? Error::kWorkLimit : Error::kOrder;
    effects_ = std::get<EffectOrder>(std::move(ordered));
    BindArrayMutationPorts(g_, *effects_.operator->(), result);
    std::vector<std::size_t> component;
    if (!result.selection_inputs.empty()) component.resize(result.arrays.size());
    std::size_t selections = 0;
    for (auto& array : result.arrays) {
      if (!result.nested[array.allocation.value]) Replay(array, result, component,
          corridors ? &*corridors : nullptr, anchors, selections);
    }
    Require(selections == result.selection_order.size(), Error::kCorrespondence);
    Census(result);
    // The conversion now owns the syntax. The read has already replayed
    // its original event and guard and is absorbed by the native update.
    for (const auto& cell : postfix_) if (cell) {
      result.nested[cell->load.value].reset();
      result.guards[cell->load.value].reset();
    }
    if (supplied) {
      Require(supplied->revision == g_.revision && supplied->cfg_revision == g_.cfg_revision &&
          supplied->contract == contract_ && supplied->arrays == result.arrays &&
          supplied->steps == result.steps && supplied->owners == result.owners &&
          supplied->mutations == result.mutations && supplied->mutation_events == result.mutation_events &&
          supplied->nested == result.nested && supplied->guards == result.guards &&
          supplied->repeated_immediates == result.repeated_immediates &&
          supplied->selection_inputs == result.selection_inputs &&
          supplied->selection_order == result.selection_order, Error::kCorrespondence);
    }
    return result;
  }
 private:
  // Discovery owns storage/cursor identity only. In particular, a phi iterable
  // is neither rejected nor authorized here. Operand execution, event order,
  // catch state and the final escape census remain mandatory in Run before an
  // ArrayInitializationPlan can leave this builder.
  struct StorageCandidates {
    ArrayInitializationMetadata metadata;
    std::vector<std::optional<OpId>> owners;
  };
  enum class CursorUse { kAdvance, kIndex, kValue };
  CursorUse ClassifyCursorUse(const OperandUse& use, OpId array,
      std::span<const std::optional<OpId>> owners) const {
    const auto* id = std::get_if<OpId>(&use.owner);
    if (!id || owners[id->value] != array) return CursorUse::kValue;
    const auto& operation = g_.ops[id->value].operation;
    if ((std::holds_alternative<ValueArraySpread>(operation) && use.role == OperandRole::kIndex) ||
        (std::holds_alternative<ValueComputedOwnWrite>(operation) && use.role == OperandRole::kKey) ||
        (LengthWrite(*id) && use.role == OperandRole::kStoredValue))
      return CursorUse::kIndex;
    if (std::holds_alternative<ValueUnary>(operation) && use.role == OperandRole::kInput)
      return CursorUse::kAdvance;
    return CursorUse::kValue;
  }
  bool TransportsOrErases(const OperandUse& use, ValueId canonical) const {
    if (const auto* id = std::get_if<OpId>(&use.owner)) {
      const auto& op = g_.ops[id->value];
      return op.life != ValueLife::kLive || Elided(*id) ||
          (op.result && std::holds_alternative<ValueCopy>(op.operation) && Canonical(*op.result) == canonical);
    }
    const auto* phi = std::get_if<ValueId>(&use.owner);
    return phi && Canonical(*phi) == canonical;
  }
  void ExcludeObservedLengths(StorageCandidates& storage,
      std::span<const OpId> cursors, std::span<const std::optional<OpId>> roots) {
    // A length result can be used to observe the finished array. Classify the
    // whole cursor rooted at that read, including any increment descendants.
    // A value also used as a constructor index still requires the cursor proof
    // and its private-use census. Only value-only components stay independent.
    struct Uses { bool index = false, value = false; };
    std::vector<Uses> uses; uses.resize(g_.ops.size());
    for (const auto& use : g_.uses) {
      if (use.life != ValueLife::kLive) continue;
      const auto* input = std::get_if<ValueId>(&use.operand); if (!input) continue;
      const auto canonical = Canonical(*input);
      const auto owner = cursor_owners_[canonical.value]; if (!owner) continue;
      const auto* origin = std::get_if<OpResult>(&g_.values[canonical.value].origin);
      Require(origin && roots[origin->op.value], Error::kCursor);
      if (TransportsOrErases(use, canonical)) continue;
      auto& root = uses[roots[origin->op.value]->value];
      switch (ClassifyCursorUse(use, *owner, storage.owners)) {
        case CursorUse::kIndex: root.index = true; break;
        case CursorUse::kValue: root.value = true; break;
        case CursorUse::kAdvance: break;
      }
    }
    for (const auto cursor : cursors) {
      const auto root = *roots[cursor.value];
      if (!uses[root.value].value || uses[root.value].index || !LengthRead(root)) continue;
      storage.owners[cursor.value].reset();
      cursor_owners_[Canonical(*g_.ops[cursor.value].result).value].reset();
    }
  }
  StorageCandidates DiscoverStorage() {
    StorageCandidates result;
    result.metadata.buffers.resize(g_.ops.size()); result.metadata.lengths.resize(g_.ops.size());
    std::copy(metadata_.buffers.begin(), metadata_.buffers.end(), result.metadata.buffers.begin());
    std::copy(metadata_.lengths.begin(), metadata_.lengths.end(), result.metadata.lengths.begin());
    result.owners.resize(g_.ops.size());
    arrays_.resize(g_.ops.size()); cursor_owners_.resize(g_.values.size());
    cursors_.resize(g_.values.size()); finals_.resize(g_.ops.size());
    if (evaluation_ && evaluation_->indexed_array_trial) {
      const auto root = *evaluation_->indexed_array_trial;
      Require(!g_.phases.empty() && evaluation_->phase_prefix_domain == PhasePrefixDomain::kSelection &&
          root.value < g_.ops.size() && g_.ops[root.value].result &&
          Allocation(ValueOperand{*g_.ops[root.value].result}) == root, Error::kCorrespondence);
      arrays_[root.value] = 1;
    }
    // Only the expanded selection retry needs to discover an indexed
    // array constructed inside a spread's conditional arm.
    std::vector<std::optional<OpId>> spread_choices;
    // Seed construction at spreads and explicit writes to an array's length.
    // The same cursor and private-storage proof owns either construction.
    for (std::size_t i = 0; i < g_.ops.size(); ++i) {
      const auto& op = g_.ops[i];
      if (op.life != ValueLife::kLive) continue;
      if (std::holds_alternative<ValueArraySpread>(op.operation)) {
        Require(op.use_count == 3 && op.result.has_value(), Error::kDefinition);
        Role(op, 0, OperandRole::kDestination); Role(op, 1, OperandRole::kIndex); Role(op, 2, OperandRole::kSource);
        const auto allocation = Destination(Input(op, 0)); arrays_[allocation.value] = 1;
        if (evaluation_ && !g_.phases.empty() &&
            evaluation_->phase_prefix_domain == PhasePrefixDomain::kSelection) {
          if (const auto phi = SelectedInput(UseId{op.first_use.value + 2}, allocation)) {
            if (spread_choices.empty()) spread_choices.resize(g_.values.size());
            spread_choices[phi->value] = allocation;
          }
        }
      } else if (LengthWrite({static_cast<std::uint32_t>(i)})) {
        if (const auto allocation = Allocation(Input(op, 0))) arrays_[allocation->value] = 1;
      }
    }
    std::vector<OpId> pending; pending.resize(g_.ops.size()); std::size_t count = 0;
    std::vector<std::optional<OpId>> roots; roots.resize(g_.ops.size());
    for (std::size_t i = 0; i < g_.ops.size(); ++i) {
      const auto& op = g_.ops[i]; if (op.life != ValueLife::kLive) continue;
      const OpId id{static_cast<std::uint32_t>(i)};
      const bool spread = std::holds_alternative<ValueArraySpread>(op.operation);
      const bool indexed = std::holds_alternative<ValueIndexedWrite>(op.operation);
      const bool computed = std::holds_alternative<ValueComputedOwnWrite>(op.operation);
      const bool length = LengthRead(id);
      if (spread || indexed || computed || length || LengthWrite(id)) {
        const auto owner = Allocation(Input(op, 0));
        if (owner && (arrays_[owner->value] || indexed || computed)) {
          result.owners[i] = *owner;
          if (spread || length) {
            Require(op.result.has_value(), Error::kDefinition);
            roots[i] = id;
            cursor_owners_[Canonical(*op.result).value] = *owner; pending[count++] = id;
          }
        } else if (spread) throw Error::kDestination;
      }
    }
    if (!spread_choices.empty()) {
      // An arm with its own selected element cannot be checked as a linear
      // literal. Keep its allocation independent of the outer spread: its
      // only external observation must still pass the literal-arm census.
      // The inner array replays its own cursor, event and catch proofs.
      std::vector<std::uint8_t> arms;
      for (const auto& use : g_.uses) {
        if (use.life != ValueLife::kLive || use.role != OperandRole::kPhiInput) continue;
        const auto* phi = std::get_if<ValueId>(&use.owner);
        if (!phi || !spread_choices[phi->value]) continue;
        const auto inner = Allocation(use.operand);
        const auto outer = *spread_choices[phi->value];
        if (!inner || arrays_[inner->value] || Early(use.operand, outer)) continue;
        const auto& at = g_.ops[inner->value];
        if (!ValueAvailableAt(g_, effects_->Dominators(), *g_.ops[outer.value].result,
                              at.block, at.order)) continue;
        if (arms.empty()) arms.resize(g_.ops.size());
        arms[inner->value] = 1;
      }
      if (!arms.empty()) {
        // A selected element may sit below one or more indexed children.
        // Propagate only discovery back to arm roots, leaving child adoption
        // and the checks on every use to Operands.
        std::vector<std::optional<OpId>> parents(g_.ops.size()), next(g_.ops.size());
        std::vector<std::uint8_t> marked(g_.ops.size());
        std::vector<OpId> work;
        const auto mark = [&](OpId id) {
          if (marked[id.value]) return;
          marked[id.value] = 1;
          work.push_back(id);
        };
        // A private indexed element may be an object with a selected
        // property or spread. Discover that demand before the array forest
        // exists. Operands still needs the independently owned object fields,
        // and the array must replay every event and original occurrence.
        std::vector<std::uint8_t> selected_objects;
        for (const auto& field : g_.ops) {
          if (field.life != ValueLife::kLive || !IsLiteralDefinition(field.operation) ||
              field.use_count < 2 || g_.uses[field.first_use.value].role != OperandRole::kBase) continue;
          const auto* value = std::get_if<ValueId>(&g_.uses[field.first_use.value].operand);
          if (!value) continue;
          const auto* base = std::get_if<OpResult>(&g_.values[Canonical(*value).value].origin);
          if (!base || !std::holds_alternative<ValueObjectAllocation>(g_.ops[base->op.value].operation)) continue;
          for (std::uint32_t n = 1; n < field.use_count; ++n) {
            if (!SelectedInput(UseId{field.first_use.value + n}, base->op)) continue;
            if (selected_objects.empty()) selected_objects.resize(g_.ops.size());
            selected_objects[base->op.value] = 1;
          }
        }
        for (std::uint32_t i = 0; i < g_.ops.size(); ++i) {
          const auto owner = result.owners[i];
          if (!owner || arrays_[owner->value] ||
              !std::holds_alternative<ValueIndexedWrite>(g_.ops[i].operation)) continue;
          const auto operand = ArrayInitializationOperand(g_, OpId{i});
          if (!operand) continue;
          if (SelectedInput(*operand, *owner)) {
            mark(*owner);
            continue;
          }
          if (!selected_objects.empty()) {
            const auto* value = std::get_if<ValueId>(&g_.uses[operand->value].operand);
            const auto* object = value ? std::get_if<OpResult>(&g_.values[Canonical(*value).value].origin) : nullptr;
            if (object && selected_objects[object->op.value]) {
              const auto& at = g_.ops[object->op.value];
              if (ValueAvailableAt(g_, effects_->Dominators(), *g_.ops[owner->value].result,
                                   at.block, at.order)) mark(*owner);
              continue;
            }
          }
          const auto child = Allocation(g_.uses[operand->value].operand);
          if (!child || *child == *owner || arrays_[child->value]) continue;
          const auto& at = g_.ops[child->value];
          if (!ValueAvailableAt(g_, effects_->Dominators(), *g_.ops[owner->value].result,
                                at.block, at.order)) continue;
          next[i] = parents[child->value];
          parents[child->value] = OpId{i};
        }
        for (std::size_t i = 0; i < work.size(); ++i) {
          const auto id = work[i];
          if (arms[id.value]) arrays_[id.value] = 1;
          for (auto edge = parents[id.value]; edge; edge = next[edge->value])
            mark(*result.owners[edge->value]);
        }
      }
    }
    // Index unary cursor dependencies once. Multiple advances are retained in
    // a use adjacency list below; no per-cell or per-array scans.
    std::vector<std::optional<OpId>> head, next;
    head.resize(g_.values.size()); next.resize(g_.ops.size());
    for (std::size_t i = 0; i < g_.ops.size(); ++i) {
      const auto& op = g_.ops[i]; const auto* unary = std::get_if<ValueUnary>(&op.operation);
      if (op.life != ValueLife::kLive || !unary || unary->op != UnaryOperator::kIncrement || op.use_count != 1 || !op.result) continue;
      if (const auto* input = std::get_if<ValueId>(&Input(op, 0))) {
        const auto value = Canonical(*input); next[i] = head[value.value]; head[value.value] = OpId{static_cast<std::uint32_t>(i)};
      }
    }
    for (std::size_t at = 0; at < count; ++at) {
      const auto producer = pending[at]; const auto value = Canonical(*g_.ops[producer.value].result);
      for (auto child = head[value.value]; child; child = next[child->value]) {
        Require(!result.owners[child->value], Error::kCursor);
        result.owners[child->value] = cursor_owners_[value.value];
        cursor_owners_[Canonical(*g_.ops[child->value].result).value] = cursor_owners_[value.value];
        roots[child->value] = roots[producer.value];
        Require(count < pending.size(), Error::kCursor); pending[count++] = *child;
      }
    }
    ExcludeObservedLengths(result, std::span(pending).first(count), roots);
    return result;
  }
  ValueId Canonical(ValueId value) const { return evaluation_ ? ResolveEvaluationValue(*evaluation_, value) : identity_.canonical[value.value]; }
  const ValueOperand& Input(const ValueOp& op, std::uint32_t i) const {
    Require(i < op.use_count && std::size_t(op.first_use.value) + i < g_.uses.size(), Error::kDefinition);
    return g_.uses[op.first_use.value + i].operand;
  }
  void Role(const ValueOp& op, std::uint32_t i, OperandRole role) const {
    (void)Input(op, i); Require(g_.uses[op.first_use.value + i].role == role &&
        g_.uses[op.first_use.value + i].purpose == ReadPurpose::kOperand, Error::kDefinition);
  }
  std::optional<OpId> Allocation(const ValueOperand& input) const {
    const auto* value = std::get_if<ValueId>(&input); if (!value) return {};
    const auto canonical = Canonical(*value);
    const auto* origin = std::get_if<OpResult>(&g_.values[canonical.value].origin);
    if (!origin) return {};
    const auto& op = g_.ops[origin->op.value];
    if (op.life != ValueLife::kLive || !std::holds_alternative<ValueArrayAllocation>(op.operation) ||
        op.result != canonical || op.use_count) return {};
    return origin->op;
  }
  OpId Destination(const ValueOperand& input) const {
    const auto allocation = Allocation(input); Require(allocation.has_value(), Error::kDestination); return *allocation;
  }
  bool LengthRead(OpId id) const {
    return metadata_.lengths[id.value] == ArrayLengthAccess::kRead &&
        std::holds_alternative<ValueNamedRead>(g_.ops[id.value].operation);
  }
  bool LengthWrite(OpId id) const {
    return metadata_.lengths[id.value] == ArrayLengthAccess::kWrite &&
        std::holds_alternative<ValueOwnWrite>(g_.ops[id.value].operation);
  }
  std::uint32_t Elisions(ArrayCursor first, ArrayCursor last) const {
    Require(first.spread == last.spread && first.offset <= last.offset && last.offset <= UINT32_MAX,
        Error::kCursor);
    return static_cast<std::uint32_t>(last.offset - first.offset);
  }
  std::uint32_t Prefix(OpId id) const {
    const auto& allocation = std::get<ValueArrayAllocation>(g_.ops[id.value].operation);
    if (!allocation.literal) return 0;
    Require(metadata_.buffers[id.value].has_value(), Error::kDefinition);
    return *metadata_.buffers[id.value];
  }
  ArrayCursor Cursor(const ValueOperand& operand) const {
    const ValueOperand* input = &operand;
    if (const auto* id = std::get_if<ValueId>(input)) {
      const auto value = Canonical(*id);
      if (cursors_[value.value]) return *cursors_[value.value];
      const auto* origin = std::get_if<OpResult>(&g_.values[value.value].origin);
      Require(origin && std::holds_alternative<ValueCopy>(g_.ops[origin->op.value].operation), Error::kCursor);
      input = &Input(g_.ops[origin->op.value], 0);
    }
    if (const auto* integer = std::get_if<analysis::IntegerLiteral>(input)) {
      Require(integer->value >= 0, Error::kCursor); return {{}, static_cast<std::uint64_t>(integer->value)};
    }
    if (const auto* bits = std::get_if<Float64Bits>(input)) {
      const auto value = std::bit_cast<double>(bits->value);
      Require(std::isfinite(value) && value >= 0 && value <= UINT32_MAX && std::floor(value) == value, Error::kCursor);
      return {{}, static_cast<std::uint64_t>(value)};
    }
    throw Error::kCursor;
  }
  bool Early(const ValueOperand& input, OpId allocation, ArrayInitializationPlan* plan = nullptr) {
    if (const auto* id = std::get_if<ValueId>(&input)) {
      const auto value = Canonical(*id); const auto& at = g_.ops[allocation.value];
      if (g_.values[value.value].domain.IsLanguage() &&
          ValueAvailableAt(g_, effects_->Dominators(), value, at.block, at.order)) return true;
      const auto* origin = std::get_if<OpResult>(&g_.values[value.value].origin);
      if (!origin || !ImmediateCopyOperand(g_, origin->op)) return false;
      if (plan) {
        if (plan->repeated_immediates.empty()) plan->repeated_immediates.resize(g_.ops.size());
        plan->repeated_immediates[origin->op.value] = 1;
      }
    }
    return true;
  }
  bool Elided(OpId id) const { return evaluation_ && !g_.phases.empty() && evaluation_->operations[id.value].kind == EvaluationKind::kElidedPure; }
  bool Receiver(UseId use) const {
    // A selected base and its VM receiver can be distinct copies of the
    // same phi. Replay the selection once, at the property lookup.
    return evaluation_ && IsArrayMemberReceiver(g_, *evaluation_, g_.uses[use.value], identity_.canonical);
  }
  std::optional<ValueId> SelectedInput(UseId use, OpId array) {
    if (!evaluation_) return {};
    const auto resolved = ResolveEvaluationOperand(*evaluation_, g_.uses[use.value].operand);
    const auto* input = std::get_if<ValueId>(&resolved);
    if (!input) return {};
    auto value = *input;
    // Alias resolution leaves the first read of mutable phi storage in place.
    // Discover its actual operand, so the selection proof can own that copy
    // and its eager use without also assigning it to the literal forest.
    if (const auto* origin = std::get_if<OpResult>(&g_.values[value.value].origin)) {
      const auto& copy = g_.ops[origin->op.value];
      if (!std::holds_alternative<ValueCopy>(copy.operation) || copy.use_count != 1 ||
          !CanErasePureOp(copy)) return {};
      const auto carried = ResolveEvaluationOperand(*evaluation_, g_.uses[copy.first_use.value].operand);
      const auto* phi = std::get_if<ValueId>(&carried);
      if (!phi) return {};
      value = *phi;
    }
    if (!std::holds_alternative<PhiDefinition>(g_.values[value.value].origin) ||
        !g_.values[value.value].domain.IsLanguage() || Early(ValueOperand{value}, array)) return {};
    return value;
  }
  [[noreturn]] void SharedOperand(EvaluationInputCheck check, UseId use, ValueId value) const {
    if (failure_) {
      const auto* owner = std::get_if<OpId>(&g_.uses[use.value].owner);
      *failure_ = {check, owner ? std::optional{*owner} : std::nullopt, use, value};
    }
    throw Error::kSharedOperand;
  }
  const ObjectInit* ObjectFields(OpId allocation) {
    if (!fields_) return nullptr;
    Require(fields_->revision == g_.revision && fields_->cfg_revision == g_.cfg_revision &&
        (fields_->nested.empty() || fields_->nested.size() == g_.ops.size()), Error::kCorrespondence);
    const auto found = std::lower_bound(fields_->objects.begin(), fields_->objects.end(), allocation,
        [&](const ObjectInit& object, OpId id) { return object.allocation < id; });
    return found != fields_->objects.end() && found->allocation == allocation ? &*found : nullptr;
  }
  std::span<const OpId> Definitions(const ObjectInit& object) const {
    auto definitions = std::span(fields_->definitions);
    Require(object.first <= definitions.size() && object.count <= definitions.size() - object.first,
        Error::kCorrespondence);
    return definitions.subspan(object.first, object.count);
  }
  std::size_t Operands(ArrayInitializationPlan& plan) {
    plan.nested.resize(g_.ops.size()); plan.guards.resize(g_.ops.size());
    guard_reads_.resize(g_.ops.size()); operand_arrays_.resize(g_.ops.size());
    stack_.resize(g_.ops.size() + g_.uses.size());
    if (evaluation_) for (const auto& module : evaluation_->modules) {
      plan.guards[module.pair.read.value] = module.pair.guard;
    }
    if (evaluation_) for (const auto& read : evaluation_->guarded_reads) {
      Require(read.read.value < g_.ops.size() && read.guard.value < g_.ops.size(), Error::kCorrespondence);
      plan.guards[read.read.value] = read.guard;
    }
    // A proved initialized receiver check belongs to its original read.
    // Keep it in the ordered replay without counting its VM operand as
    // a second source observation of the captured receiver.
    if (evaluation_) for (const auto guard : evaluation_->receiver_guards) {
      Require(guard.value < g_.ops.size(), Error::kCorrespondence);
      const auto& op = g_.ops[guard.value];
      const auto* check = std::get_if<ValueSuperCheck>(&op.operation);
      if (!check || check->kind != SuperCheckKind::kRequireInitialized) continue;
      const auto* value = std::get_if<ValueId>(&Input(op, 0));
      const auto* source = value ? std::get_if<OpResult>(&g_.values[Canonical(*value).value].origin) : nullptr;
      if (source && !plan.guards[source->op.value]) plan.guards[source->op.value] = guard;
    }
    // A cell read's TDZ check, already proved satisfied, pairs with its read
    // exactly as a module read's guard does.
    if (evaluation_ && evaluation_->cells) for (std::uint32_t i = 0; i < g_.ops.size(); ++i) {
      const auto input = InitializedCellGuardInput(g_, *evaluation_->cells, OpId{i});
      if (!input) continue;
      const auto* read = std::get_if<OpResult>(&g_.values[Canonical(*input).value].origin);
      if (read && std::holds_alternative<ValueLexicalLoad>(g_.ops[read->op.value].operation)) plan.guards[read->op.value] = OpId{i};
    }
    // Discover only values unavailable at allocation. Ownership is one-use,
    // independent of physical blocks, register names, and instruction order.
    std::vector<OpId> pending; pending.resize(g_.ops.size());
    std::size_t count = 0, selections = 0;
    const auto own = [&](UseId use, OpId array) {
      const auto& input = g_.uses[use.value].operand;
      if (Early(input, array, &plan)) return;
      if (const auto selected = SelectedInput(use, array)) {
        if (plan.selection_inputs.empty()) plan.selection_inputs.resize(g_.uses.size());
        Require(!plan.selection_inputs[use.value], Error::kCorrespondence);
        plan.selection_inputs[use.value] = selected;
        ++selections;
        return;
      }
      const auto* value = std::get_if<ValueId>(&input);
      Require(value != nullptr, Error::kOperand);
      const auto canonical = Canonical(*value);
      const auto* origin = std::get_if<OpResult>(&g_.values[canonical.value].origin);
      Require(origin && origin->op != array && !plan.owners[origin->op.value], Error::kOperand);
      const auto id = origin->op; const auto& op = g_.ops[id.value];
      const auto shape = DescribeEvaluation(op.operation);
      Require(shape && shape->expression && shape->inputs == InputEvaluation::kEager &&
          shape->Count() == op.use_count && op.result && op.life == ValueLife::kLive &&
          (g_.values[canonical.value].domain.IsLanguage() || plan.guards[id.value]) &&
          effects_.Before(g_, array, op.block, op.order), Error::kOperand);
      switch (shape->source) {
        case SourceEvaluation::kPure: Require(CanErasePureOp(op), Error::kOperand); break;
        case SourceEvaluation::kDirect: case SourceEvaluation::kSnapshotInputs: break;
        case SourceEvaluation::kSuspending:
          // The phased graph keeps original resume and abrupt-completion
          // edges. The ordered construction proof below must consume the
          // suspension once, with unchanged dispatch and staging boundaries.
          Require(evaluation_ && !g_.phases.empty(), Error::kOperand);
          break;
        case SourceEvaluation::kInvocation:
        case SourceEvaluation::kUnsupported: throw Error::kOperand;
      }
      if (plan.nested[id.value]) SharedOperand(EvaluationInputCheck::kArrayOperandNesting, use, canonical);
      plan.nested[id.value] = use; operand_arrays_[id.value] = array;
      if (plan.guards[id.value]) {
        const auto guard = *plan.guards[id.value];
        Require(!guard_reads_[guard.value], Error::kOperand);
        guard_reads_[guard.value] = id; operand_arrays_[guard.value] = array;
      }
      Require(count < pending.size(), Error::kOperand); pending[count++] = id;
    };
    const auto own_definition = [&](std::size_t i) {
      if (const auto operand = ArrayInitializationOperand(g_, {static_cast<std::uint32_t>(i)}))
        own(*operand, *plan.owners[i]);
    };
    // Index candidates once. A late array adopted by an eager operand brings
    // its own definitions along, before the shared-use census. Its definitions
    // still have to pass the same cursor, escape, effect and catch proofs.
    std::vector<std::optional<OpId>> writes, next;
    for (std::uint32_t i = 0; i < g_.ops.size(); ++i) {
      if (!plan.owners[i]) continue;
      const auto owner = *plan.owners[i];
      if (arrays_[owner.value]) { own_definition(i); continue; }
      if (writes.empty()) {
        writes.resize(g_.ops.size()); next.resize(g_.ops.size());
      }
      next[i] = writes[owner.value]; writes[owner.value] = OpId{i};
    }
    for (std::size_t at = 0; at < count; ++at) {
      const auto id = pending[at]; const auto& op = g_.ops[id.value];
      if (!writes.empty() && writes[id.value]) {
        arrays_[id.value] = 1;
        for (auto write = writes[id.value]; write; write = next[write->value]) {
          own_definition(write->value);
        }
      }
      if (std::holds_alternative<ValueObjectAllocation>(op.operation)) {
        if (!fields_ && prepare_fields_ && *prepare_fields_) {
          fields_ = &(*prepare_fields_)(plan.owners, plan.metadata.buffers);
        }
        if (const auto* object = ObjectFields(id)) for (const auto field : Definitions(*object)) {
          Require(field.value < g_.ops.size() && !operand_arrays_[field.value] && !plan.owners[field.value],
              Error::kCorrespondence);
          const auto& definition = g_.ops[field.value];
          Role(definition, 0, OperandRole::kBase);
          const auto* base = std::get_if<ValueId>(&Input(definition, 0));
          Require(base && IsLiteralDefinition(definition.operation) &&
              Canonical(*op.result) == Canonical(*base), Error::kCorrespondence);
          // Field bases are internal uses only under LiteralPlan's ownership.
          // Borrow its exact operand occurrences and replay the whole object.
          operand_arrays_[field.value] = id;
          for (std::uint32_t i = 1; i < definition.use_count; ++i) {
            const UseId use{definition.first_use.value + i};
            // Availability at the inner object is insufficient: a producer
            // can lie between the outer allocation and that object. Recheck
            // against the array anchor, including independently owned nested
            // arrays. Early inputs stay external and Replay checks the order.
            own(use, *operand_arrays_[id.value]);
          }
        }
      }
      const auto shape = *DescribeEvaluation(op.operation);
      for (std::uint32_t n = 0; n < op.use_count; ++n) {
        const UseId use{op.first_use.value + n};
        Require(!CheckEvaluationUse(g_, g_.uses[use.value], shape, n), Error::kOperand);
        if (Receiver(use)) continue;
        // The template proof owns the raw, cooked and carrier arrays. Their
        // construction may interleave, so do not nest the carrier alone.
        if (evaluation_ && IsTemplateObject(op)) {
          if (const auto* site = TemplateSite(*evaluation_, id)) {
            Require(op.use_count == 1 && plan.nested[id.value] == site->argument &&
                use.value < evaluation_->templates->hidden.size() && TemplateHidden(*evaluation_, use),
                Error::kCorrespondence);
            continue;
          }
        }
        Require((!shape.NeedsSnapshot(g_.uses[use.value].role) &&
            !PredicateSnapshot(g_, op, g_.uses[use.value].operand)) ||
            Early(g_.uses[use.value].operand, *operand_arrays_[id.value]), Error::kOperand);
        own(use, *operand_arrays_[id.value]);
      }
    }
    // Only a nested arithmetic value or a converted old number can be
    // shared with a member store. Keep the census off unrelated arrays.
    if (evaluation_ && std::ranges::any_of(std::span(pending).first(count), [&](OpId id) {
          const auto& operation = g_.ops[id.value].operation;
          return std::holds_alternative<ValueUnary>(operation) || std::holds_alternative<ValueBinary>(operation);
        })) {
      try {
        IndexArrayMutations(g_, *evaluation_, plan);
      } catch (MemberUpdateError) {
        throw Error::kOperand;
      }
    }
    // A captured postfix conversion has two readers, but only the old
    // number is a source operand. Its increment/decrement feeds the write
    // to the same cell. Require an exact private wire for the new number.
    std::vector<std::optional<UseId>> cell_writes;
    if (evaluation_ && evaluation_->cells && evaluation_->flow == EvaluationFlow::kNormal) {
      for (const auto id : std::span(pending).first(count)) {
        const auto cell = CellPostfixAt(g_, *evaluation_, id);
        if (!cell || plan.nested[cell->load.value] != g_.ops[id.value].first_use) continue;
        if (cell_writes.empty()) {
          cell_writes.resize(g_.ops.size());
          postfix_.resize(g_.ops.size());
        }
        Require(!plan.nested[cell->update.value] && !plan.Mutation(cell->update) &&
            !plan.owners[cell->update.value] && !cell_writes[cell->update.value], Error::kSharedOperand);
        postfix_[id.value] = *cell;
        cell_writes[cell->update.value] = g_.ops[cell->store.value].first_use;
        // CellPostfixAt has proved a single block with only aliases,
        // discharged guards or elided reads between the four events.
        for (auto i = id.value + 1; i <= cell->store.value; ++i) {
          if (g_.ops[i].life != ValueLife::kLive) continue;
          if (evaluation_->operations[i].kind == EvaluationKind::kAlias) continue;
          Require(!operand_arrays_[i], Error::kSharedOperand);
          operand_arrays_[i] = operand_arrays_[id.value];
        }
      }
    }
    // Original canonical use chains include catch/phi observations. Never
    // duplicate a getter/call or silently absorb storage seen by a handler.
    for (std::size_t u = 0; u < g_.uses.size(); ++u) {
      const auto& use = g_.uses[u]; if (use.life != ValueLife::kLive) continue;
      const auto* value = std::get_if<ValueId>(&use.operand); if (!value) continue;
      const auto canonical = Canonical(*value);
      const auto* origin = std::get_if<OpResult>(&g_.values[canonical.value].origin);
      if (!origin) continue;
      const auto write = cell_writes.empty() ? std::nullopt : cell_writes[origin->op.value];
      if (!write && !plan.nested[origin->op.value] && !plan.Mutation(origin->op)) continue;
      const auto* user = std::get_if<OpId>(&use.owner);
      if (user) {
        const auto& op = g_.ops[user->value]; if (op.life != ValueLife::kLive || Elided(*user)) continue;
        if (op.result && std::holds_alternative<ValueCopy>(op.operation) && Canonical(*op.result) == canonical) continue;
        if (write) {
          if (write->value == u) continue;
          SharedOperand(EvaluationInputCheck::kArrayOperandUse, UseId{static_cast<std::uint32_t>(u)}, canonical);
        }
        if (!postfix_.empty() && postfix_[origin->op.value] &&
            *user == postfix_[origin->op.value]->update && u == op.first_use.value) continue;
        if (plan.guards[origin->op.value] == *user) continue;
        if (const auto* mutation = plan.Mutation(*user)) {
          // Only the proven reference wires can be shared. All unrelated
          // users of the conversion or arithmetic result remain observable.
          if (*user == mutation->write) continue;
          if (*user == mutation->calculation && mutation->conversion == origin->op &&
              u == op.first_use.value) continue;
        }
        if (plan.owners[user->value] == origin->op && u == op.first_use.value) continue;
        if (operand_arrays_[user->value] == origin->op && u == op.first_use.value &&
            use.role == OperandRole::kBase && IsLiteralDefinition(op.operation)) continue;
        if (plan.nested[user->value] && Receiver({static_cast<std::uint32_t>(u)})) continue;
      } else if (const auto* phi = std::get_if<ValueId>(&use.owner); phi && Canonical(*phi) == canonical) continue;
      const UseId observation{static_cast<std::uint32_t>(u)};
      if (plan.nested[origin->op.value] != observation)
        SharedOperand(EvaluationInputCheck::kArrayOperandUse, observation, canonical);
    }
    // Store only actually consumed guard peers in the certificate.
    for (std::size_t i = 0; i < plan.guards.size(); ++i) { if (!plan.nested[i]) plan.guards[i].reset(); }
    return selections;
  }
  bool StablePhiRead(OpId id, const ArrayInitializationPlan& plan, const PhaseCorridors& corridors) {
    // The first Phi copy reads mutable source storage. Its precise SSA use
    // stays in the forest, but its register move need not order sibling
    // effects if the stored Phi version cannot change through the interval.
    // Ownership proves allocation dominates the copy. Earlier elements
    // can branch before this read. Only the copy-to-use interval must
    // exclude alternate entries and writes to the invocation-local slot.
    const auto& copy = g_.ops[id.value];
    const auto use = plan.nested[id.value];
    if (!use || plan.guards[id.value] || !std::holds_alternative<ValueCopy>(copy.operation) ||
        !CanErasePureOp(copy) || copy.use_count != 1) return false;
    const auto* input = std::get_if<ValueId>(&Input(copy, 0));
    const auto* consumer = std::get_if<OpId>(&g_.uses[use->value].owner);
    if (!input || !consumer) return false;
    const auto value = Canonical(*input);
    const auto allocation = *operand_arrays_[id.value];
    return std::holds_alternative<PhiDefinition>(g_.values[value.value].origin) &&
        RetainedEvaluationLifetime(g_, *evaluation_, value) == EvaluationStorageLifetime::kInvocation &&
        Early(ValueOperand{value}, allocation) &&
        corridors.BeforeInSequence(id, *consumer);
  }
  struct InitializationOrder {
    OpId previous;
    std::optional<OpId> throwing;
  };
  void Event(OpId id, InitializationOrder& sequence, PhaseCorridors* corridors, bool selected = false) {
    Require(selected || (effects_->after[sequence.previous.value] == id &&
        effects_->before[id.value] == EffectPredecessor{sequence.previous}), Error::kOrder);
    if (corridors && g_.ops[id.value].exceptional == ExceptionalCompletion::kMayThrow) {
      if (sequence.throwing)
        Require(corridors->SameCatch(*sequence.throwing, id),
            corridors->HasCatchCopies(id) ? Error::kCatchStaging : Error::kCatch);
      else sequence.throwing = id;
    }
    sequence.previous = id;
  }
  void Replay(ArrayInitialization& root, ArrayInitializationPlan& plan,
      std::span<std::size_t> component, PhaseCorridors* corridors,
      std::span<const ExecutionAnchor> anchors, std::size_t& selections) {
    // A buffered allocation can itself throw. Include it in the same
    // handler and snapshot proof as every later initializer event.
    InitializationOrder sequence{root.allocation, {}};
    if (g_.ops[root.allocation.value].exceptional != ExceptionalCompletion::kImpossible)
      sequence.throwing = root.allocation;
    std::size_t size = 0;
    std::size_t nested_count = 0;
    const auto schedule = [&](Visit visit) {
      Require(size < stack_.size(), Error::kResourceLimit);
      stack_[size++] = visit;
    };
    const auto push = [&](UseId input) {
      if (!plan.selection_inputs.empty() && plan.selection_inputs[input.value]) {
        schedule(input);
        return;
      }
      const auto* value = std::get_if<ValueId>(&g_.uses[input.value].operand); if (!value) return;
      const auto* origin = std::get_if<OpResult>(&g_.values[Canonical(*value).value].origin);
      if (!origin || plan.nested[origin->op.value] != input) return;
      schedule(Enter{origin->op});
    };
    const auto push_steps = [&](const ArrayInitialization& array) {
      for (std::uint32_t n = array.count; n-- > 0;) {
        const auto& step = plan.steps[array.first + n];
        schedule(Commit{step.operation});
        if (step.value) push(*step.value);
      }
    };
    // Every owned producer has one use and is dominated by its containing
    // allocation. Replay each event once across the whole nested expression.
    bool selected = false;
    const auto replay = [&](OpId id) {
      // A selected operand owns the original interval ending at its join.
      // Its first following event may evaluate a sibling before the consumer.
      // Composition checks the exact gap and the original incoming edges.
      if (anchors[id.value] == ExecutionAnchor::kNone && plan.nested[id.value]) return;
      Event(id, sequence, corridors, selected);
      selected = false;
    };
    push_steps(root);
    while (size) {
      const auto item = stack_[--size];
      if (const auto* input = std::get_if<UseId>(&item)) {
        Require(selections < plan.selection_order.size(), Error::kCorrespondence);
        if (!root.selected_inputs) root.first_selection = static_cast<std::uint32_t>(selections);
        plan.selection_order[selections++] = *input;
        ++root.selected_inputs;
        selected = true;
        continue;
      }
      if (const auto* commit = std::get_if<Commit>(&item)) {
        if (evaluation_ && IsTemplateObject(g_.ops[commit->operation.value])) {
          // Replay every verified event at its original effect and catch port
          // before consuming the template object as the tag argument.
          if (const auto* site = TemplateSite(*evaluation_, commit->operation)) {
            Require(!site->events.empty(), Error::kCorrespondence);
            for (const auto event : site->events) {
              Require(event.value < g_.ops.size() && event.value < evaluation_->templates->owners.size() &&
                  evaluation_->templates->owners[event.value] == site->operation && !plan.nested[event.value],
                  Error::kCorrespondence);
              replay(event);
            }
          }
        }
        replay(commit->operation);
        if (!postfix_.empty() && postfix_[commit->operation.value]) {
          const auto& cell = *postfix_[commit->operation.value];
          for (auto i = cell.conversion.value + 1; i <= cell.store.value; ++i) {
            if (operand_arrays_[i]) replay(OpId{i});
          }
        }
        if (const auto* mutation = plan.Mutation(commit->operation);
            mutation && g_.ops[commit->operation.value].result == mutation->value) {
          // Postfix publishes the converted number, after the Set succeeds.
          if (commit->operation != mutation->calculation) replay(mutation->calculation);
          replay(mutation->write);
        }
        if (plan.guards[commit->operation.value]) replay(*plan.guards[commit->operation.value]);
        continue;
      }
      const auto id = std::get<Enter>(item).operation;
      if (arrays_[id.value]) {
        replay(id);
        const auto index = array_indices_[id.value];
        if (!component.empty()) {
          Require(nested_count < component.size(), Error::kCorrespondence);
          component[nested_count++] = index;
        }
        push_steps(plan.arrays[index]);
      } else if (const auto* object = std::holds_alternative<ValueObjectAllocation>(g_.ops[id.value].operation)
                     ? ObjectFields(id) : nullptr) {
        replay(id);
        const auto fields = Definitions(*object);
        for (auto it = fields.rbegin(); it != fields.rend(); ++it) {
          const auto& definition = g_.ops[it->value];
          schedule(Commit{*it});
          for (std::uint32_t n = definition.use_count; n-- > 1;) {
            push({definition.first_use.value + n});
          }
        }
      } else {
        schedule(Commit{id});
        const auto& op = g_.ops[id.value];
        for (std::uint32_t n = op.use_count; n-- > 0;) {
          const UseId input{op.first_use.value + n}; if (!Receiver(input)) push(input);
        }
      }
    }
    Require(!selected, Error::kCorrespondence);
    if (root.selected_inputs) {
      root.composed = true;
      for (const auto index : component.first(nested_count)) {
        plan.arrays[index].composed = true;
      }
    }
  }
  void Census(const ArrayInitializationPlan& plan) {
    for (std::size_t u = 0; u < g_.uses.size(); ++u) {
      const auto& use = g_.uses[u]; if (use.life != ValueLife::kLive) continue;
      const auto* input = std::get_if<ValueId>(&use.operand); if (!input) continue;
      const auto value = Canonical(*input); const auto array = Allocation(use.operand);
      const auto cursor = cursor_owners_[value.value];
      if ((!array || !arrays_[array->value]) && !cursor) continue;
      if (TransportsOrErases(use, value)) continue;
      if (cursor) {
        Require(ClassifyCursorUse(use, *cursor, plan.owners) != CursorUse::kValue, Error::kCursor);
        continue;
      }
      const auto* operation = std::get_if<OpId>(&use.owner);
      if (operation) {
        const auto& op = g_.ops[operation->value];
        if (plan.owners[operation->value] == array && u == op.first_use.value) continue;
        Require(effects_.Before(g_, *finals_[array->value], op.block, op.order), Error::kEscape);
      } else {
        const auto* edge = use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
        Require(edge && edge->value < g_.edges.size(), Error::kCatch);
        const auto& flow = g_.edges[edge->value];
        if (flow.kind == FlowEdgeKind::kException) {
          // A handler phi snapshots its input before the throwing operation.
          // The last initializer must have committed on every path to that
          // point. The spread's own exceptional exit cannot observe success.
          Require(flow.source.value < g_.phases.size() && flow.target.value < g_.phases.size() &&
              g_.phases[flow.source.value].phase == ExceptionPhase::kBefore &&
              g_.phases[flow.source.value].operation &&
              g_.phases[flow.target.value].phase == ExceptionPhase::kCatch &&
              effects_.Before(g_, *finals_[array->value], flow.source, 0), Error::kCatch);
          continue;
        }
        Require(effects_.Before(g_, *finals_[array->value], flow.source,
            g_.blocks[flow.source.value].op_count), Error::kEscape);
      }
    }
  }
  const ValueProgram& g_; SourceContract contract_; const ArrayInitializationMetadata& metadata_;
  const EvaluationPlan* evaluation_;
  EvaluationInputSite* failure_;
  const PrepareLiteralFields* prepare_fields_;
  const LiteralPlan* fields_;
  ValueIdentities identity_; EffectOrder effects_;
  struct Enter { OpId operation; };
  struct Commit { OpId operation; };
  using Visit = std::variant<Enter, Commit, UseId>;
  std::vector<Visit> stack_;
  std::vector<std::optional<OpId>> guard_reads_, operand_arrays_;
  std::vector<std::optional<CellPostfix>> postfix_;
  std::vector<std::uint8_t> arrays_;
  std::vector<std::size_t> array_indices_;
  std::vector<std::optional<OpId>> cursor_owners_, finals_;
  std::vector<std::optional<ArrayCursor>> cursors_;
};
}
std::variant<ArrayInitializationStep, ArrayInitializationError>
IndexedArrayElement(const analysis::ValueProgram& graph, analysis::OpId id,
                    ArrayCursor before, ArrayIndexPlacement placement) {
  using namespace analysis;
  if (id.value >= graph.ops.size())
    return ArrayInitializationError::kDefinition;
  const auto& op = graph.ops[id.value];
  const auto* write = std::get_if<ValueIndexedWrite>(&op.operation);
  if (!write || write->kind != IndexedDefinition::kOwnStore || op.result ||
      op.use_count != 2 || op.first_use.value >= graph.uses.size() ||
      graph.uses.size() - op.first_use.value < 2 ||
      graph.uses[op.first_use.value].role != OperandRole::kBase ||
      graph.uses[op.first_use.value + 1].role != OperandRole::kStoredValue)
    return ArrayInitializationError::kDefinition;
  if (before.spread || write->index == UINT32_MAX || write->index < before.offset ||
      (placement == ArrayIndexPlacement::kConsecutive && write->index != before.offset))
    return ArrayInitializationError::kCursor;
  auto after = before;
  after.offset = std::uint64_t{write->index} + 1;
  return ArrayInitializationStep{id, ArrayStepKind::kElement, before, after,
                                 UseId{op.first_use.value + 1}};
}
std::optional<analysis::UseId> ArrayInitializationOperand(const analysis::ValueProgram& graph,
    analysis::OpId id) {
  using namespace analysis;
  const auto& op = graph.ops[id.value];
  if (std::holds_alternative<ValueIndexedWrite>(op.operation)) return UseId{op.first_use.value + 1};
  if (std::holds_alternative<ValueArraySpread>(op.operation) ||
      std::holds_alternative<ValueComputedOwnWrite>(op.operation)) return UseId{op.first_use.value + 2};
  return {};
}
bool PrivateArrayIndexDefinition(const analysis::ValueProgram& graph, analysis::OpId id) {
  const auto* write = std::get_if<analysis::ValueIndexedWrite>(&graph.ops[id.value].operation);
  return write && write->index < std::numeric_limits<std::uint32_t>::max() &&
      std::holds_alternative<ArrayInitializationStep>(IndexedArrayElement(graph, id, {{}, write->index}));
}
std::variant<ArrayInitializationPlan, ArrayInitializationError> BuildArrayInitializations(
    const analysis::ValueProgram& graph, SourceContract contract, ExpressionConstants constants,
    std::span<const std::u16string> names, const EvaluationPlan* phases,
    EvaluationInputSite* failure, const PrepareLiteralFields& fields) {
  if (failure) *failure = {};
  try {
    Require(IsSourceContract(contract), Error::kContract);
    const auto metadata = Metadata(graph, constants, names);
    return Construction(graph, contract, metadata, phases, failure, &fields).Run(nullptr); }
  catch (Error error) { return error; }
  catch (EvaluationError error) { return error == EvaluationError::kResourceLimit ? Error::kResourceLimit :
      error == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kCatch; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, ArrayInitializationError> VerifyArrayInitializations(
    const analysis::ValueProgram& graph, const ArrayInitializationPlan& plan, SourceContract contract,
    ExpressionConstants constants, std::span<const std::u16string> names, const EvaluationPlan* phases) {
  try {
    CheckMetadata(graph, plan, contract, constants, names);
    (void)Construction(graph, contract, plan.metadata, phases).Run(&plan); return std::uint64_t{}; }
  catch (Error error) { return error; }
  catch (EvaluationError error) { return error == EvaluationError::kResourceLimit ? Error::kResourceLimit :
      error == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kCatch; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, ArrayInitializationError> VerifyArrayInitializationMetadata(
    const analysis::ValueProgram& graph, const ArrayInitializationPlan& plan, SourceContract contract,
    ExpressionConstants constants, std::span<const std::u16string> names) {
  try {
    CheckMetadata(graph, plan, contract, constants, names);
    return std::uint64_t{};
  } catch (Error error) { return error; }
}
std::variant<std::uint64_t, ArrayInitializationError> VerifyArrayInitializationStructure(
    const analysis::ValueProgram& graph, const ArrayInitializationPlan& plan, const EvaluationPlan* phases) {
  try { (void)Construction(graph, plan.contract, plan.metadata, phases).Run(&plan); return std::uint64_t{}; }
  catch (Error error) { return error; }
  catch (EvaluationError error) { return error == EvaluationError::kResourceLimit ? Error::kResourceLimit :
      error == EvaluationError::kWorkLimit ? Error::kWorkLimit : Error::kCatch; }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}

}
