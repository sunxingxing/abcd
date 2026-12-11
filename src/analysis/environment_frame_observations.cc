// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/environment_frames.h"

#include <algorithm>
#include <limits>
#include <type_traits>

#include "abcd/analysis/detail/idf_scratch.h"

namespace abcd::analysis {
namespace {
using Error = EnvironmentFrameError;
enum class Visit : std::uint8_t { kUnseen, kActive, kDone };
std::optional<EnvironmentFrameId> Dependency(const EnvironmentFrameDefinition& definition) {
  if (const auto* push = std::get_if<EnvironmentFramePush>(&definition)) return push->parent;
  if (const auto* pop = std::get_if<EnvironmentFramePop>(&definition)) return pop->frame;
  return {};
}

EnvironmentFrameAncestor Extend(EnvironmentFrameAncestor ancestor, std::uint32_t distance) {
  if (distance > UINT32_MAX - ancestor.depth.value) throw Error::kBinding;
  ancestor.depth.value += distance;
  return ancestor;
}

std::int64_t AddFrameOffsets(std::int64_t left, std::int64_t right) {
  if ((right > 0 && left > std::numeric_limits<std::int64_t>::max() - right) ||
      (right < 0 && left < std::numeric_limits<std::int64_t>::min() - right))
    throw Error::kBinding;
  return left + right;
}

std::int64_t InvertFrameOffset(std::int64_t value) {
  if (value == std::numeric_limits<std::int64_t>::min()) throw Error::kBinding;
  return -value;
}
}  // namespace

std::optional<ExceptionNodeId> EnvironmentFrames::AllocationBefore(ExceptionNodeId phase) const {
  const auto current = Before(phase);
  if (!current) return {};
  const auto resolved = SelectAncestor({*current, {}}, {});
  if (const auto* head = std::get_if<EnvironmentFrameAncestor>(&resolved))
    if (const auto* push = std::get_if<EnvironmentFramePush>(&Definition(head->frame))) return push->phase;
  return {};
}

std::optional<CapturedDepth> EnvironmentFrames::DistanceToAllocation(
    ExceptionNodeId before, ExceptionNodeId allocation) const {
  const auto current = Before(before);
  const auto target = After(allocation);
  if (!current || !target || !ancestry_) return {};
  const auto* push = std::get_if<EnvironmentFramePush>(&Definition(*target));
  if (!push || push->phase != allocation) return {};
  const auto local = anchors_[current->value].local;
  const auto wanted = anchors_[target->value].local;
  if (!local || !wanted) return {};
  const auto source = ancestry_->Chain(*local);
  const auto destination = ancestry_->Chain(*wanted);
  if (!source || !destination || source->locals < destination->locals) return {};
  const CapturedDepth distance{source->locals-destination->locals};
  const auto ancestor = ancestry_->AncestorAt(*local,distance);
  const auto* found = std::get_if<EnvironmentRef>(&ancestor);
  return found && *found==EnvironmentRef{*wanted} ? std::optional{distance} : std::nullopt;
}

std::variant<EnvironmentFramePartition, EnvironmentFrameError> EnvironmentFrames::NestedExceptionArrivals(
    const ExceptionFlow& flow, ExceptionNodeId join, SemanticBudget budget) const {
  if (join.value >= flow.nodes.size() || flow.nodes[join.value].phase != ExceptionPhase::kCatch ||
      !ancestry_) return Error::kInput;
  const auto value = Before(join);
  if (!value) return Error::kCorrespondence;
  const auto* phi = std::get_if<EnvironmentFramePhi>(&Definition(*value));
  if (!phi || phi->phase != join) return Error::kCorrespondence;
  const auto incoming = Inputs(*value);
  const auto prefix = [&](EnvironmentFrameId input) -> std::pair<EnvironmentFrameId, std::int64_t> {
    const auto& frame = anchors_[input.value];
    if (!frame.local) return {frame.ancestor.frame, -std::int64_t{frame.ancestor.depth.value}};
    const auto& tail = local_frames_[frame.local->value].tail;
    const auto chain = ancestry_->Chain(*frame.local);
    return {tail.frame, std::int64_t{chain->locals} - tail.depth.value};
  };
  std::optional<EnvironmentFrameId> base;
  bool common_tail = true;
  auto shallowest = std::numeric_limits<std::int64_t>::max();
  EnvironmentFramePartition result;
  const auto step = [&]() {
    if (result.work == budget.work) throw Error::kWorkLimit;
    ++result.work;
  };
  try {
    for (const auto& input : incoming) {
      step();
      const auto* edge = std::get_if<EnvironmentFrameEdge>(&input.edge);
      if (!edge || edge->kind != ExceptionArcKind::kException || edge->source.value >= flow.nodes.size())
        return Error::kCorrespondence;
      const auto& source = flow.nodes[edge->source.value];
      if (edge->ordinal >= source.successor_count || edge->ordinal >= source.successors.size() ||
          source.successors[edge->ordinal].kind != edge->kind || source.successors[edge->ordinal].target != join)
        return Error::kCorrespondence;
      const auto [tail, offset] = prefix(input.value);
      if (!base) base = tail;
      common_tail &= base == tail;
      shallowest = std::min(shallowest, offset);
    }
    detail::IdfScratch memory(budget.bytes);
    struct Depth {
      std::optional<std::int64_t> offset;
      bool grounded = false;
    };
    std::pmr::vector<Depth> depths(&memory);
    if (!common_tail) {
      if (definitions_.size() > budget.work - result.work) return Error::kWorkLimit;
      result.work += definitions_.size();
      depths.resize(definitions_.size());
      std::pmr::vector<EnvironmentFrameId> pending(&memory);
      const auto solve = [&](EnvironmentFrameId root) {
        if (depths[root.value].grounded) return;
        pending.clear();
        depths[root.value].offset = 0;
        pending.push_back(root);
        std::optional<std::int64_t> origin;
        const auto anchor = [&](std::int64_t absolute, std::int64_t relative) {
          const auto candidate = AddFrameOffsets(absolute, InvertFrameOffset(relative));
          if (origin && *origin != candidate) throw Error::kCorrespondence;
          origin = candidate;
        };
        // All phi inputs must have the same stack depth. A normalized input
        // gives a single offset equation, so check a cycle once and ground it
        // at the actual invocation entry. This proves depth only. Frame
        // identity and address validity still require the binding replay.
        for (std::size_t i = 0; i < pending.size(); ++i) {
          step();
          const auto frame = pending[i];
          const auto current = *depths[frame.value].offset;
          if (std::holds_alternative<EnvironmentFrameEntry>(Definition(frame))) {
            anchor(0, current);
            continue;
          }
          const auto arms = Inputs(frame);
          if (arms.empty()) throw Error::kCorrespondence;
          for (const auto& arm : arms) {
            step();
            const auto [tail, offset] = prefix(arm.value);
            const auto required = AddFrameOffsets(current, InvertFrameOffset(offset));
            auto& depth = depths[tail.value];
            if (depth.grounded) {
              anchor(*depth.offset, required);
            } else if (depth.offset) {
              if (*depth.offset != required) throw Error::kCorrespondence;
            } else {
              depth.offset = required;
              pending.push_back(tail);
            }
          }
        }
        if (!origin) throw Error::kCorrespondence;
        for (const auto frame : pending) {
          step();
          auto& depth = depths[frame.value];
          depth.offset = AddFrameOffsets(*origin, *depth.offset);
          depth.grounded = true;
        }
      };
      shallowest = std::numeric_limits<std::int64_t>::max();
      for (const auto& input : incoming) {
        step();
        const auto [tail, offset] = prefix(input.value);
        solve(tail);
        shallowest = std::min(shallowest, AddFrameOffsets(*depths[tail.value].offset, offset));
      }
    }
    if (incoming.size() > memory.Available() / sizeof(EnvironmentFrameEdge)) return Error::kResourceLimit;
    result.nested.reserve(incoming.size());
    memory.Retain(result.nested.capacity() * sizeof(EnvironmentFrameEdge));
    for (const auto& input : incoming) {
      step();
      const auto [tail, offset] = prefix(input.value);
      const auto depth = common_tail ? offset : AddFrameOffsets(*depths[tail.value].offset, offset);
      if (depth > shallowest)
        result.nested.push_back(std::get<EnvironmentFrameEdge>(input.edge));
    }
    std::sort(result.nested.begin(), result.nested.end(), [&](auto a, auto b) { step(); return a < b; });
    return result;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

std::variant<EnvironmentFrameAncestor, EnvironmentFrameError> EnvironmentFrames::ResolveCell(
    EnvironmentFrameAncestor base, CapturedDepth distance, LexicalSlot slot) const {
  auto resolved = SelectAncestor(base, distance);
  if (const auto* owner = std::get_if<EnvironmentFrameAncestor>(&resolved))
    if (const auto* push = std::get_if<EnvironmentFramePush>(&Definition(owner->frame));
        push && slot.value >= push->slots)
      return Error::kBinding;
  return resolved;
}

std::variant<EnvironmentFrameAncestor, EnvironmentFrameError> EnvironmentFrames::SelectAncestor(
    EnvironmentFrameAncestor base, CapturedDepth distance) const {
  if (base.frame.value >= anchors_.size() || !ancestry_ ||
      distance.value > UINT32_MAX - base.depth.value) return Error::kBinding;
  distance.value += base.depth.value;
  const auto& frame = anchors_[base.frame.value];
  try {
    if (!frame.local) return Extend(frame.ancestor, distance.value);
    const auto bound = ancestry_->AncestorAt(*frame.local, distance);
    const auto* binding = std::get_if<EnvironmentRef>(&bound);
    if (!binding) return Error::kBinding;
    if (const auto* owner = std::get_if<EnvironmentId>(binding))
      return EnvironmentFrameAncestor{local_frames_[owner->value].frame, {}};
    return Extend(local_frames_[frame.local->value].tail,
        std::get<CapturedDepth>(*binding).value);
  } catch (Error error) {
    return error;
  }
}

std::optional<EnvironmentFrameOperation> EnvironmentFrames::Observe(const SemanticOperation& operation) {
  using Kind = EnvironmentFrameAccessKind;
  using Observer = EnvironmentFrameObserver;
  if (const auto* load = std::get_if<LexicalLoad>(&operation))
    return EnvironmentFrameCellAccess{Kind::kRead, load->address};
  if (const auto* store = std::get_if<LexicalStore>(&operation))
    return EnvironmentFrameCellAccess{Kind::kWrite, store->address};
  if (const auto* field = std::get_if<BoundPrivateField>(&operation))
    return EnvironmentFrameCellAccess{Kind::kPrivateName, field->address};
  if (std::holds_alternative<CreatePrivateNames>(operation)) return Observer::kCreatePrivateNames;
  if (const auto* private_name = std::get_if<PrivateNameOperation>(&operation))
    return std::visit([](const auto& name) -> EnvironmentFrameOperation {
      using Operation = std::decay_t<decltype(name)>;
      if constexpr (std::is_same_v<Operation, CreatePrivateNames>)
        return Observer::kCreatePrivateNames;
      else if constexpr (std::is_same_v<Operation, DefinePrivateProperty>)
        return EnvironmentFrameCellAccess{Kind::kPrivateName, {{name.lexical_level}, {name.lexical_slot}}};
      else
        return EnvironmentFrameCellAccess{Kind::kPrivateName, {{name.name.level}, {name.name.slot}}};
    }, *private_name);
  if (const auto* load = std::get_if<SendableClassLoad>(&operation)) return *load;
  if (std::holds_alternative<FunctionCreation>(operation)) return Observer::kCreateFunction;
  if (std::holds_alternative<ClassCreation>(operation)) return Observer::kCreateClass;
  if (std::holds_alternative<BufferedObjectCreation>(operation)) return Observer::kCreateObject;
  if (std::holds_alternative<BufferedArrayCreation>(operation)) return Observer::kCreateArray;
  if (std::holds_alternative<AwaitValue>(operation)) return Observer::kAwait;
  if (std::holds_alternative<YieldValue>(operation)) return Observer::kYield;
  if (std::holds_alternative<CurrentEnvironment>(operation)) return Observer::kCurrentEnvironment;
  if (std::holds_alternative<DebuggerOperation>(operation)) return Observer::kDebugger;
  return {};
}

std::variant<std::uint64_t, EnvironmentFrameError> EnvironmentFrames::BuildObservations(
    const ExceptionFlow& flow, SemanticBudget budget) {
  auto work = budget.work;
  const auto charge = [&](std::uint64_t steps = 1) {
    if (steps > work) throw Error::kWorkLimit;
    work -= steps;
  };
  try {
    detail::IdfScratch memory{budget.bytes};
    memory.Retain(AllocatedBytes());
    std::size_t observation_count = 0;
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      charge();
      const auto& node = flow.nodes[n];
      if (node.phase == ExceptionPhase::kBefore && Before({n}) &&
          Observe(flow.instructions[node.instruction.value].operation))
        ++observation_count;
    }
    const auto count = definitions_.size();
    charge(count);
    const auto allocations = static_cast<std::size_t>(std::count_if(definitions_.begin(), definitions_.end(),
        [](const auto& definition) { return std::holds_alternative<EnvironmentFramePush>(definition); }));
    const auto reserve = [&]<class T>(std::vector<T>& values, std::size_t size) {
      if (size > memory.Available() / sizeof(T)) throw Error::kResourceLimit;
      values.reserve(size);
      memory.Retain(values.capacity() * sizeof(T));
    };
    std::pmr::vector<Visit> visit(count, Visit::kUnseen, &memory);
    std::pmr::vector<EnvironmentFrameId> path(&memory);
    std::pmr::vector<EnvironmentDefinition> layouts(&memory);
    reserve(anchors_, count);
    anchors_.resize(count);
    reserve(local_frames_, allocations);
    layouts.reserve(allocations);
    // A phi is a source operand, not a static parent. Removing only these
    // dependencies leaves a DAG. Every pop of a known push cancels in one
    // step, including when a previous pop exposed that same definition.
    for (std::uint32_t v = 0; v < count; ++v) {
      charge();
      auto next = std::optional{EnvironmentFrameId{v}};
      while (next && visit[next->value] != Visit::kDone) {
        charge();
        if (visit[next->value] == Visit::kActive) return Error::kCorrespondence;
        visit[next->value] = Visit::kActive;
        path.push_back(*next);
        next = Dependency(Definition(*next));
      }
      while (!path.empty()) {
        charge();
        const auto id = path.back();
        path.pop_back();
        const auto& definition = Definition(id);
        Anchor value{{id, {}}, {}};
        if (const auto* push = std::get_if<EnvironmentFramePush>(&definition)) {
          const auto& parent = anchors_[push->parent.value];
          value.local = EnvironmentId{static_cast<std::uint32_t>(layouts.size())};
          layouts.push_back({parent.local ? EnvironmentRef{*parent.local} : EnvironmentRef{CapturedDepth{}},
              {push->slots, {}}});
          local_frames_.push_back({id, parent.local ? local_frames_[parent.local->value].tail : parent.ancestor});
        } else if (const auto* pop = std::get_if<EnvironmentFramePop>(&definition)) {
          const auto& frame = anchors_[pop->frame.value];
          if (const auto* push = std::get_if<EnvironmentFramePush>(&Definition(frame.ancestor.frame)))
            value = anchors_[push->parent.value];
          else value.ancestor = Extend(frame.ancestor, 1);
        }
        anchors_[id.value] = value;
        visit[id.value] = Visit::kDone;
      }
    }
    // The common ancestry index jumps over the known prefix only. Its
    // CapturedDepth marks a boundary; local_frames keeps the actual SSA
    // operand at that boundary, including any preceding pop depth.
    constexpr auto kAncestryWork = std::numeric_limits<std::uint32_t>::digits;
    charge(layouts.size() * std::uint64_t{kAncestryWork});
    auto indexed = EnvironmentIndex::Build(layouts, {memory.Available()});
    auto* index = std::get_if<EnvironmentIndex>(&indexed);
    if (!index) return std::get<EnvironmentError>(indexed) == EnvironmentError::kResourceLimit
        ? Error::kResourceLimit : Error::kCorrespondence;
    memory.Retain(index->AllocatedBytes());
    ancestry_.emplace(std::move(*index));
    reserve(observations_, observation_count);
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      charge();
      const auto& node = flow.nodes[n];
      const auto current = Before({n});
      if (node.phase != ExceptionPhase::kBefore || !current) continue;
      const auto operation = Observe(flow.instructions[node.instruction.value].operation);
      if (!operation) continue;
      const auto& frame = anchors_[current->value];
      auto ancestor = frame.ancestor;
      if (const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&*operation)) {
        if (frame.local) charge(kAncestryWork);
        const auto resolved = ResolveCell({*current, {}}, {cell->address.depth.value}, cell->address.slot);
        const auto* owner = std::get_if<EnvironmentFrameAncestor>(&resolved);
        if (!owner) return std::get<Error>(resolved);
        ancestor = *owner;
      } else if (const auto* load = std::get_if<SendableClassLoad>(&*operation)) {
        if (frame.local) charge(kAncestryWork);
        const auto resolved = SelectAncestor({*current, {}}, {load->depth.value});
        const auto* owner = std::get_if<EnvironmentFrameAncestor>(&resolved);
        if (!owner) return std::get<Error>(resolved);
        ancestor = *owner;
      }
      observations_.push_back({{n}, *operation, ancestor});
    }
    return budget.work - work;
  } catch (Error error) {
    return error;
  }
}
}  // namespace abcd::analysis
