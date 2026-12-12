// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "abcd/analysis/environment_layout_projection.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>

#include "abcd/analysis/environment_renewal.h"

namespace abcd::analysis {
namespace {
using Error = EnvironmentFrameError;

void Require(bool condition, Error error) { if (!condition) throw error; }

struct Placement {
  ExceptionNodeId commit;
  std::uint32_t erased_prefix = 0;
  bool present = false;
  bool keep = false;
};
enum class UseKind : std::uint8_t { kRead, kStore, kCapture };
struct Selection {
  ExceptionNodeId phase;
  CapturedSlot address;
  EnvironmentRef source_owner;
  EnvironmentRef source_current;
  UseKind kind;
};

bool CapturesCells(EnvironmentFrameObserver observer) {
  switch (observer) {
    case EnvironmentFrameObserver::kCreateFunction:
    case EnvironmentFrameObserver::kCreateClass:
    case EnvironmentFrameObserver::kCreateObject:
    case EnvironmentFrameObserver::kCreateArray: return true;
    case EnvironmentFrameObserver::kAwait:
    case EnvironmentFrameObserver::kYield:
    case EnvironmentFrameObserver::kCurrentEnvironment:
    case EnvironmentFrameObserver::kDebugger:
    case EnvironmentFrameObserver::kCreatePrivateNames: return false;
  }
  std::terminate();
}

bool ErasableAllocation(const SemanticEffects& effects, EnvironmentRenewalResources resources) {
  constexpr auto kAllocation = LanguageEffect::kEnvironmentRead | LanguageEffect::kAllocation;
  if (effects.normal != (kAllocation | LanguageEffect::kEnvironmentWrite)) return false;
  if (effects.exceptional == ExceptionalCompletion::kImpossible)
    return effects.before_throw == LanguageEffect::kNone;
  return resources == EnvironmentRenewalResources::kExcluded &&
      effects.exceptional == ExceptionalCompletion::kMayThrow && effects.before_throw == kAllocation &&
      effects.exception_cause == ExceptionCause::kResourceExhaustion;
}

struct FrameDepths {
  std::uint32_t original;
  std::uint32_t projected;
};

std::uint32_t GuaranteedDepthAfter(const SemanticOperation& operation, ExceptionPhase phase,
                                   bool commits, std::uint32_t depth) {
  if (phase == ExceptionPhase::kCommit) {
    if (std::holds_alternative<PushEnvironment>(operation)) return depth + (depth < UINT32_MAX);
    if (std::holds_alternative<PopEnvironment>(operation)) return depth - (depth != 0);
  }
  if (commits) {
    // The pinned lexical instructions traverse parents and access the cell
    // before normal completion. Catch arrivals carry no such premise.
    if (const auto* load = std::get_if<LexicalLoad>(&operation))
      return std::max(depth, std::uint32_t{load->address.depth.value} + 1);
    if (const auto* store = std::get_if<LexicalStore>(&operation))
      return std::max(depth, std::uint32_t{store->address.depth.value} + 1);
  }
  return depth;
}

void CheckPopDepths(const ExceptionFlow& flow, const ExceptionFlow& projected_flow,
                    const EnvironmentFrames& frames, const EnvironmentFrames& projected,
                    std::vector<ExceptionNodeId>& unresolved, std::pmr::memory_resource& memory) {
  if (unresolved.empty()) return;
  struct Arrival {
    FrameDepths depths{UINT32_MAX, UINT32_MAX};
    std::uint32_t order = UINT32_MAX;
    bool visited = false;
    bool backedge_target = false;
  };
  struct Visit { ExceptionNodeId site; std::uint8_t edge = 0; };
  std::pmr::vector<Arrival> arrivals(flow.nodes.size(), {}, &memory);
  std::pmr::vector<ExceptionNodeId> postorder(&memory);
  std::pmr::vector<Visit> stack(&memory);
  postorder.reserve(flow.nodes.size());
  stack.reserve(flow.nodes.size());
  stack.push_back({{0}});
  arrivals.front().visited = true;
  while (!stack.empty()) {
    auto& visit = stack.back();
    const auto& node = flow.nodes[visit.site.value];
    if (visit.edge == node.successor_count) {
      arrivals[visit.site.value].order = static_cast<std::uint32_t>(postorder.size());
      postorder.push_back(visit.site);
      stack.pop_back();
      continue;
    }
    const auto target = node.successors[visit.edge++].target;
    auto& arrival = arrivals[target.value];
    if (arrival.visited) {
      arrival.backedge_target |= arrival.order == UINT32_MAX;
    } else {
      arrival.visited = true;
      stack.push_back({target});
    }
  }
  const auto after = [&](const ExceptionNode& node, const ExceptionArc& edge, FrameDepths depths) {
    const auto& raw = flow.instructions[node.instruction.value].operation;
    const auto& body = projected_flow.instructions[node.instruction.value].operation;
    const auto& next = flow.nodes[edge.target.value];
    const bool commits = node.phase == ExceptionPhase::kBefore && edge.kind == ExceptionArcKind::kNormal &&
        next.phase == ExceptionPhase::kCommit && next.instruction == node.instruction;
    return FrameDepths{GuaranteedDepthAfter(raw, node.phase, commits, depths.original),
                       GuaranteedDepthAfter(body, node.phase, commits, depths.projected)};
  };
  const auto forward = [&](bool assume_backedges) {
    for (const auto site : postorder) {
      arrivals[site.value].depths = {UINT32_MAX, UINT32_MAX};
    }
    for (auto site = postorder.rbegin(); site != postorder.rend(); ++site) {
      auto& arrival = arrivals[site->value];
      if (site->value == 0 || (!assume_backedges && arrival.backedge_target)) arrival.depths = {};
      const auto& node = flow.nodes[site->value];
      for (std::uint8_t i = 0; i < node.successor_count; ++i) {
        const auto& edge = node.successors[i];
        auto& target = arrivals[edge.target.value];
        if (target.order >= arrival.order) continue;
        const auto bounds = after(node, edge, arrival.depths);
        target.depths.original = std::min(target.depths.original, bounds.original);
        target.depths.projected = std::min(target.depths.projected, bounds.projected);
      }
    }
  };
  // Forward paths supply candidate bounds. Each retreating edge must preserve
  // its target's bound before the candidate can serve as an inductive proof.
  // If any fails, zero at all backedge targets gives a conservative fallback
  // in one more pass. Cycles with net pops never require fixpoint sweeps.
  const auto inductive = [&] {
    for (const auto site : postorder) {
      const auto& node = flow.nodes[site.value];
      const auto& arrival = arrivals[site.value];
      for (std::uint8_t i = 0; i < node.successor_count; ++i) {
        const auto& edge = node.successors[i];
        const auto& target = arrivals[edge.target.value];
        if (target.order < arrival.order) continue;
        const auto bounds = after(node, edge, arrival.depths);
        if (target.depths.original > bounds.original || target.depths.projected > bounds.projected) return false;
      }
    }
    return true;
  };
  forward(true);
  if (!inductive()) forward(false);
  std::erase_if(unresolved, [&](ExceptionNodeId site) {
    const auto depths = arrivals[site.value].depths;
    return (depths.original != 0 || frames.AllocationBefore(site)) &&
        (depths.projected != 0 || projected.AllocationBefore(site));
  });
}
}  // namespace

std::variant<EnvironmentLayoutProjection, EnvironmentFrameError> ProjectEnvironmentLayout(
    const ExceptionFlow& flow, const EnvironmentFrames& frames, const ExceptionSsa& ssa,
    const EnvironmentLayoutBindings& bindings, std::span<const EnvironmentCreationCaptures> captures,
    EnvironmentRenewalResources resources) {
  try {
    Require(!flow.nodes.empty() && flow.nodes.size() < UINT32_MAX &&
        bindings.before.size() == flow.nodes.size(), Error::kInput);
    auto& memory = *std::pmr::new_delete_resource();
    EnvironmentLayoutProjection result;
    const auto instruction = [&](ExceptionNodeId phase, ExceptionPhase kind) -> InstructionId {
      Require(phase.value < flow.nodes.size(), Error::kInput);
      const auto& node = flow.nodes[phase.value];
      Require(node.phase == kind && node.instruction.value < flow.instructions.size(), Error::kInput);
      return node.instruction;
    };

    std::pmr::vector<std::uint8_t> consumed(ssa.Values().size(), 0, &memory);
    for (const auto& use : ssa.AllReads()) {
      Require(use.value.value < consumed.size(), Error::kInput);
      consumed[use.value.value] = true;
    }
    for (const auto& use : ssa.AllInputs()) {
      Require(use.value.value < consumed.size(), Error::kInput);
      consumed[use.value.value] = true;
    }
    std::pmr::vector<Placement> placements(bindings.environments.Size(), {}, &memory);
    std::pmr::vector<std::pair<ExceptionNodeId, EnvironmentId>> allocation_phases(&memory);
    allocation_phases.reserve(bindings.allocations.size());
    for (const auto& allocation : bindings.allocations) {
      Require(allocation.environment.value < placements.size(), Error::kInput);
      const ExceptionNodeId phase{allocation.instruction};
      const auto& op = flow.instructions[instruction(phase, ExceptionPhase::kCommit).value];
      auto& row = placements[allocation.environment.value];
      const auto* raw = std::get_if<PushEnvironment>(&op.operation);
      const auto* declared = bindings.environments.Find(allocation.environment);
      Require(!row.present && raw && declared && raw->slots == declared->allocation.slots &&
          raw->scope == declared->allocation.scope, Error::kInput);
      const auto value = ssa.Write(phase);
      Require(!value || value->value < consumed.size(), Error::kInput);
      row = {phase, 0, true, !ErasableAllocation(op.effects, resources) || (value && consumed[value->value])};
      allocation_phases.emplace_back(phase, allocation.environment);
    }
    std::sort(allocation_phases.begin(), allocation_phases.end(), [&](const auto& a, const auto& b) {
      return a.first < b.first;
    });
    for (std::size_t i = 1; i < allocation_phases.size(); ++i) {
      Require(allocation_phases[i - 1].first != allocation_phases[i].first, Error::kInput);
    }
    const auto keep_allocation = [&](ExceptionNodeId phase) {
      const auto found = std::lower_bound(allocation_phases.begin(), allocation_phases.end(), phase,
          [&](const auto& row, auto key) { return row.first < key; });
      Require(found != allocation_phases.end() && found->first == phase, Error::kInput);
      placements[found->second.value].keep = true;
    };
    std::pmr::vector<ExceptionNodeId> pops(&memory);
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      const auto& node = flow.nodes[n];
      if (node.phase != ExceptionPhase::kCommit || !frames.Before({n}) ||
          !std::holds_alternative<PopEnvironment>(flow.instructions[node.instruction.value].operation)) continue;
      pops.push_back({n});
      // A frame may exist solely as the scope of a paired pop. For example,
      // the iterator expression has a distinct activation before the first
      // iteration. Erasing it while retaining its pop changes the parent.
      const auto head = frames.AllocationBefore({n});
      if (head) keep_allocation(*head);
    }

    std::pmr::vector<Selection> selections(&memory);
    std::pmr::vector<ExceptionNodeId> retained_chains(&memory);
    std::pmr::vector<EnvironmentFrameId> ancestor_frames(&memory);
    std::pmr::vector<bool> seen_frames(&memory);
    const auto retain = [&](EnvironmentFrameId frame) {
      if (seen_frames[frame.value]) return;
      seen_frames[frame.value] = true;
      ancestor_frames.push_back(frame);
    };
    const auto retain_chain = [&](ExceptionNodeId phase, EnvironmentFrameId current) {
      if (retained_chains.empty()) {
        seen_frames.resize(frames.Size());
      }
      retained_chains.push_back(phase);
      retain(current);
    };
    bool opaque = false;
    std::size_t creation = 0;
    const auto observe = [&](ExceptionNodeId phase, CapturedSlot address, UseKind kind) {
      const auto current = bindings.before[phase.value];
      Require(current.has_value(), Error::kBinding);
      const auto resolved = bindings.environments.ResolveCapture(*current, address.depth, address.slot);
      const auto* cell = std::get_if<LexicalBinding>(&resolved);
      Require(cell, Error::kBinding);
      if (const auto* local = std::get_if<EnvironmentId>(&cell->environment); local && kind != UseKind::kStore) {
        Require(local->value < placements.size(), Error::kInput);
        placements[local->value].keep = true;
      }
      selections.push_back({phase, address, cell->environment, *current, kind});
    };
    for (const auto& observation : frames.Observations()) {
      const auto phase = observation.phase;
      instruction(phase, ExceptionPhase::kBefore);
      if (const auto* cell = std::get_if<EnvironmentFrameCellAccess>(&observation.operation)) {
        // The lexical binding projector has no proof for a private-name cell.
        Require(cell->kind != EnvironmentFrameAccessKind::kPrivateName, Error::kBinding);
        observe(phase, {{cell->address.depth.value}, cell->address.slot},
            cell->kind == EnvironmentFrameAccessKind::kRead ? UseKind::kRead : UseKind::kStore);
        continue;
      }
      if (std::holds_alternative<SendableClassLoad>(observation.operation)) {
        // The encoded depth counts intervening frames. Retain the chain from
        // the read's head until an owner proof can authorize rebasing it.
        const auto current = frames.Before(phase);
        Require(current.has_value(), Error::kBinding);
        retain_chain(phase, *current);
        continue;
      }
      const auto observer = std::get<EnvironmentFrameObserver>(observation.operation);
      Require(observer != EnvironmentFrameObserver::kCreatePrivateNames, Error::kBinding);
      opaque |= observer == EnvironmentFrameObserver::kCurrentEnvironment || observer == EnvironmentFrameObserver::kDebugger;
      if (!CapturesCells(observer)) continue;
      Require(creation < captures.size() && captures[creation].creation == phase, Error::kBinding);
      const auto& demand = captures[creation++];
      for (const auto& cell : demand.cells) observe(phase, cell, UseKind::kCapture);
      if (demand.ancestry == EnvironmentCaptureAncestry::kPreserveChain)
        retain_chain(phase, observation.ancestor.frame);
    }
    Require(creation == captures.size(), Error::kBinding);
    // Visit each participating SSA frame once across all preserved chains. At an
    // unresolved pop, keeping the input chain is conservative. The physical
    // comparison below checks the selected parent on every original edge.
    for (std::size_t i = 0; i < ancestor_frames.size(); ++i) {
      const auto id = ancestor_frames[i];
      const auto& definition = frames.Definition(id);
      if (const auto* push = std::get_if<EnvironmentFramePush>(&definition)) {
        keep_allocation(push->phase);
        retain(push->parent);
      } else if (const auto* pop = std::get_if<EnvironmentFramePop>(&definition)) {
        retain(pop->frame);
      } else {
        for (const auto& input : frames.Inputs(id)) retain(input.value);
      }
    }

    std::size_t erased = 0;
    for (std::uint32_t i = 0; i < placements.size(); ++i) {
      auto& row = placements[i];
      const auto* definition = bindings.environments.Find({i});
      Require(row.present && definition, Error::kInput);
      if (const auto* parent = std::get_if<EnvironmentId>(&definition->parent)) {
        Require(parent->value < i, Error::kInput);
        row.erased_prefix = placements[parent->value].erased_prefix;
      }
      if (!row.keep) { ++row.erased_prefix; ++erased; }
    }
    if (!erased) return result;
    Require(!opaque, Error::kCorrespondence);
    std::size_t observed = 0;
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      const auto& node = flow.nodes[n];
      if (node.phase != ExceptionPhase::kBefore || !frames.Before({n})) continue;
      const auto& op = flow.instructions[node.instruction.value];
      if (observed < frames.Observations().size() && frames.Observations()[observed].phase.value == n) {
        ++observed;
      } else if (ObservesCurrentEnvironment(op.effects.normal | op.effects.before_throw)) {
        Require(std::holds_alternative<PushEnvironment>(op.operation) ||
            std::holds_alternative<PopEnvironment>(op.operation), Error::kCorrespondence);
      }
    }
    Require(observed == frames.Observations().size(), Error::kInput);

    // Use the unchanged original phase topology. The temporary copy only
    // supplies the proposed frame operations to the existing SSA builder.
    // Keeping original resource ports makes selector checks conservative.
    ExceptionFlow projected_flow;
    projected_flow.nodes.reserve(flow.nodes.size());
    projected_flow.instructions.reserve(flow.instructions.size());
    projected_flow.nodes.assign(flow.nodes.begin(), flow.nodes.end());
    projected_flow.instructions.assign(flow.instructions.begin(), flow.instructions.end());
    const auto erase = [&](InstructionId site) {
      auto& instruction = projected_flow.instructions[site.value];
      instruction.operation = NoOperation{};
      instruction.effects = {};
    };
    result.erased_allocations.reserve(erased);
    for (const auto& row : placements) {
      if (row.keep) continue;
      erase(instruction(row.commit, ExceptionPhase::kCommit));
      result.erased_allocations.push_back(row.commit);
    }
    std::pmr::vector<CapturedDepth> projected_depths(&memory);
    projected_depths.reserve(selections.size());
    const auto count_erased = [&](EnvironmentRef ref) {
      if (const auto* local = std::get_if<EnvironmentId>(&ref)) {
        Require(local->value < placements.size(), Error::kInput);
        return placements[local->value].erased_prefix;
      }
      return 0U;
    };
    const auto selection = [&](const EnvironmentFrames& layout, ExceptionNodeId phase, CapturedSlot cell) {
      const auto before = layout.Before(phase);
      Require(before.has_value(), Error::kBinding);
      const auto resolved = layout.ResolveCell({*before, {}}, cell.depth, cell.slot);
      const auto* owner = std::get_if<EnvironmentFrameAncestor>(&resolved);
      Require(owner, Error::kBinding);
      return *owner;
    };
    std::pmr::vector<EnvironmentFrameAncestor> original_selections(&memory);
    original_selections.reserve(selections.size());
    result.erased_stores.reserve(selections.size());
    result.lexical_depths.reserve(selections.size());
    result.capture_depths.reserve(selections.size());
    for (const auto& use : selections) {
      const auto original = selection(frames, use.phase, use.address);
      original_selections.push_back(original);
      const auto* local = std::get_if<EnvironmentId>(&use.source_owner);
      if (local && !placements[local->value].keep) {
        const auto* allocated = std::get_if<EnvironmentFramePush>(&frames.Definition(original.frame));
        const auto site = instruction(use.phase, ExceptionPhase::kBefore);
        const auto& op = flow.instructions[site.value];
        Require(use.kind == UseKind::kStore && allocated &&
            allocated->phase == placements[local->value].commit &&
            op.effects.normal == (LanguageEffect::kEnvironmentRead | LanguageEffect::kLexicalWrite) &&
            op.effects.before_throw == LanguageEffect::kNone &&
            op.effects.exceptional == ExceptionalCompletion::kImpossible && !op.effects.normal_registers.write,
            Error::kCorrespondence);
        erase(site);
        result.erased_stores.push_back(use.phase);
        projected_depths.push_back({});
        continue;
      }
      const auto current = count_erased(use.source_current);
      const auto owner = count_erased(use.source_owner);
      Require(current >= owner && current - owner <= use.address.depth.value, Error::kBinding);
      const CapturedDepth depth{use.address.depth.value - (current - owner)};
      projected_depths.push_back(depth);
      if (depth == use.address.depth) continue;
      auto& changes = use.kind == UseKind::kCapture ? result.capture_depths : result.lexical_depths;
      changes.push_back({use.phase, use.address, depth});
      if (use.kind != UseKind::kCapture) {
        auto& op = projected_flow.instructions[instruction(use.phase, ExceptionPhase::kBefore).value].operation;
        auto& address = use.kind == UseKind::kRead ? std::get<LexicalLoad>(op).address : std::get<LexicalStore>(op).address;
        address.depth.value = static_cast<std::uint16_t>(depth.value);
      }
    }

    auto built = EnvironmentFrames::Build(projected_flow);
    if (const auto* failure = std::get_if<Error>(&built)) return *failure;
    const auto& projected = std::get<EnvironmentFrames>(built);
    std::pmr::vector<EnvironmentFrameSelectionPair> compared(&memory);
    compared.reserve(selections.size() - result.erased_stores.size());
    for (std::size_t i = 0; i < selections.size(); ++i) {
      const auto& use = selections[i];
      const auto* local = std::get_if<EnvironmentId>(&use.source_owner);
      if (local && !placements[local->value].keep) continue;
      const auto replacement = selection(projected, use.phase, {projected_depths[i], use.address.slot});
      compared.push_back({original_selections[i], replacement});
    }
    const auto checked = frames.VerifySelectionProjection(projected, compared);
    if (const auto* failure = std::get_if<Error>(&checked)) return *failure;
    if (!retained_chains.empty()) {
      std::pmr::vector<EnvironmentFrameSelectionPair> ancestor_pairs(&memory);
      ancestor_pairs.reserve(retained_chains.size());
      for (const auto phase : retained_chains) {
        const auto original = frames.Before(phase);
        const auto replacement = projected.Before(phase);
        Require(original && replacement, Error::kBinding);
        ancestor_pairs.push_back({{*original, {}}, {*replacement, {}}});
      }
      const auto ancestors = frames.VerifyAncestorChainProjection(projected, ancestor_pairs);
      if (const auto* failure = std::get_if<Error>(&ancestors)) return *failure;
    }
    result.unresolved_pops.reserve(pops.size());
    for (const auto phase : pops) {
      if (!frames.AllocationBefore(phase) || !projected.AllocationBefore(phase))
        result.unresolved_pops.push_back(phase);
    }
    CheckPopDepths(flow, projected_flow, frames, projected, result.unresolved_pops, memory);
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::analysis
