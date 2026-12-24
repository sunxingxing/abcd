// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "abcd/analysis/exception_environment.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/analysis/exception_ssa.h"
#include "abcd/graph/strong_components.h"
#include "dominator_builder.h"
#include "capture_flow.h"
#include "phase_environment.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::analysis {
namespace {
static_assert(std::tuple_size_v<decltype(ExceptionNode::successors)> <=
              std::numeric_limits<std::uint8_t>::digits);

struct PhaseComponentVisit {
  std::uint32_t number = UINT32_MAX;
  std::uint32_t low = 0;
  std::uint32_t component = UINT32_MAX;
  std::uint8_t edge = 0;
};

// Iterative Tarjan over borrowed phase arcs. The visitor sees a component
// with all external successors already complete, and can read the assigned
// component identity of every member.
template<class Stack, class Edges, class Target, class Enter, class Complete>
void VisitPhaseComponents(std::span<PhaseComponentVisit> visits, Stack& active, Stack& dfs,
    std::size_t roots, Edges edges, Target target, Enter enter, Complete complete) {
  std::uint32_t number = 0;
  const auto push = [&](std::uint32_t phase, std::optional<std::uint32_t> parent) {
    enter(phase, parent);
    visits[phase].number = visits[phase].low = number++;
    active.push_back(phase);
    dfs.push_back(phase);
  };
  for (std::uint32_t root = 0; root < roots; ++root) {
    if (visits[root].number != UINT32_MAX) continue;
    push(root, {});
    using Step = graph::ComponentStep<std::uint32_t>;
    const auto advance = [&](std::uint32_t phase) -> Step {
      auto& visit = visits[phase];
      while (visit.edge < edges(phase)) {
        const auto next = target(phase, visit.edge++);
        if (!next) continue;
        const auto& successor = visits[*next];
        if (successor.number == UINT32_MAX) {
          push(*next, phase);
          return {Step::kChild, *next};
        }
        if (successor.component == UINT32_MAX) return {Step::kActive, successor.number};
      }
      return {Step::kEnd};
    };
    const auto finish = [&](std::uint32_t phase, bool closes, std::uint32_t& parent) {
      dfs.pop_back();
      if (!dfs.empty()) parent = dfs.back();
      if (closes) {
        auto first = active.size();
        do { visits[active[--first]].component = phase; } while (active[first] != phase);
        complete(phase, std::span(active).subspan(first));
        active.resize(first);
      }
      return true;
    };
    (void)graph::VisitComponentTree(root, advance,
        [&](auto id) { return visits[id].number; },
        [&](auto id) -> auto& { return visits[id].low; }, finish);
  }
}

// Iterative Tarjan on the unchanged phased graph. Components finish in
// reverse topological order. Neutral cycles share their exit demand. A cycle
// containing a pop has no finite frame-availability bound. An observer
// requires exact state for both capture writes and source binding.
void ComputeDemand(std::span<const EnvironmentSite> sites,
                          detail::EnvironmentGraph graph, EnvironmentDemand& demand,
                          detail::EnvironmentPopCheck pop_check) {
  const auto count = sites.size();
  std::vector<PhaseComponentVisit> visits(count);
  std::vector<std::uint32_t> active, dfs;
  active.reserve(count);
  dfs.reserve(count);
  demand.local_pops.resize(count);
  const auto edges = [&](std::uint32_t n) { return graph.EdgeCount(n); };
  const auto target = [&](std::uint32_t n, std::uint8_t ordinal) -> std::optional<std::uint32_t> {
    const auto edge = graph.Edge(n, ordinal);
    if (edge) return edge->target.value;
    return {};
  };
  VisitPhaseComponents(visits, active, dfs, count, edges, target,
      [](auto, auto) {}, [&](std::uint32_t n, std::span<const std::uint32_t> members) {
      bool finite = true;
      std::uint32_t required = 0;
      for (const auto member : members) {
        const auto& site = sites[member];
        const bool pop = std::holds_alternative<PopEnvironment>(site.operation);
        const bool consumes_frame = pop && pop_check == detail::EnvironmentPopCheck::kRequireFrame;
        if (site.observes_environment ||
            (!pop && !std::holds_alternative<std::monostate>(site.operation))) {
          finite = false;
          break;
        }
        std::uint32_t after = 0;
        for (std::size_t i = 0; i < graph.EdgeCount(member); ++i) {
          const auto edge = graph.Edge(member, i);
          if (!edge) continue;
          const auto target = edge->target.value;
          if (visits[target].component == n) {
            if (consumes_frame) finite = false;
          } else if (const auto next = demand.local_pops[target]) {
            after = std::max(after, *next);
          } else {
            finite = false;
          }
        }
        if (!finite) break;
        required = std::max(required, after + consumes_frame);
      }
      if (finite)
        for (const auto member : members)
          demand.local_pops[member] = required;
  });
}
}

static std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeBindings(const ExceptionFlow& flow,
                ExceptionEnvironmentUse use,
                std::span<const EnvironmentFrameEdge> alternative_arrivals,
                EntryFrameCount entry_frames = {},
                detail::EnvironmentPopCheck pop_check = detail::EnvironmentPopCheck::kRequireFrame,
                std::shared_ptr<const EnvironmentDemand>* unresolved_demand = nullptr) {
  const auto count = flow.nodes.size();
  if (count > UINT32_MAX)
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  try {
    auto pending_arrivals = alternative_arrivals;
    std::vector<EnvironmentSite> sites;
    sites.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const auto& node = flow.nodes[i];
      if (node.instruction.value >= flow.instructions.size() ||
          node.successor_count > node.successors.size())
        return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
      const auto& instruction = flow.instructions[node.instruction.value];
      const auto transition = detail::EnvironmentTransition(instruction, node.phase);
      if (!transition)
        return EnvironmentFlowFailure{EnvironmentFlowError::kUnsupportedEffect, instruction.pc};
      EnvironmentOperation operation;
      switch (node.phase) {
        case ExceptionPhase::kBefore:
          if (const auto* load = std::get_if<LexicalLoad>(&instruction.operation))
            operation = *load;
          else if (const auto* store = std::get_if<LexicalStore>(&instruction.operation))
            operation = *store;
          break;
        case ExceptionPhase::kCommit:
          if (*transition == detail::FrameTransition::kPush)
            operation = std::get<PushEnvironment>(instruction.operation);
          else if (*transition == detail::FrameTransition::kPop)
            operation = PopEnvironment{};
          break;
        case ExceptionPhase::kCatch:
          break;
      }
      sites.push_back({instruction.pc, operation});
      while (!pending_arrivals.empty() && pending_arrivals.front().source.value == i) {
        const auto arrival = pending_arrivals.front();
        if (arrival.ordinal >= node.successor_count)
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, instruction.pc};
        const auto& arc = node.successors[arrival.ordinal];
        if (arc.target.value >= count || arc.kind != ExceptionArcKind::kException ||
            arrival.kind != arc.kind || node.phase != ExceptionPhase::kBefore ||
            flow.nodes[arc.target.value].phase != ExceptionPhase::kCatch)
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, instruction.pc};
        pending_arrivals = pending_arrivals.subspan(1);
        if (!pending_arrivals.empty() && pending_arrivals.front().source == arrival.source &&
            pending_arrivals.front().ordinal <= arrival.ordinal)
          return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, instruction.pc};
      }
    }
    if (!pending_arrivals.empty())
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
    std::shared_ptr<EnvironmentDemand> demand;
    const auto init_demand = [&] {
      demand = std::make_shared<EnvironmentDemand>();
      demand->entry_frames = entry_frames;
    };
    if (!alternative_arrivals.empty()) {
      init_demand();
      demand->alternative_arrivals.resize(count);
      for (const auto& arrival : alternative_arrivals)
        demand->alternative_arrivals[arrival.source.value] |= std::uint8_t{1} << arrival.ordinal;
    }
    const detail::EnvironmentGraph graph(flow, demand ? std::span(demand->alternative_arrivals) :
        std::span<std::uint8_t>{});
    auto result = detail::AnalyzeEnvironmentGraph(sites, graph,
        nullptr, detail::EnvironmentPopCheck::kRequireFrame);
    const auto* failure = std::get_if<EnvironmentFlowFailure>(&result);
    if (use == ExceptionEnvironmentUse::kSource && failure &&
        failure->kind == EnvironmentFlowError::kAmbiguousJoin) {
      if (!demand) init_demand();
      for (std::size_t i = 0; i < count; ++i) {
        const auto& node = flow.nodes[i];
        sites[i].observes_environment = node.phase != ExceptionPhase::kCatch &&
            detail::ObservesEnvironment(flow.instructions[node.instruction.value]);
      }
      ComputeDemand(sites, graph, *demand, pop_check);
      auto projected = detail::AnalyzeEnvironmentGraph(sites, graph, demand.get(), pop_check);
      if (std::holds_alternative<EnvironmentFlow>(projected)) {
        result = std::move(projected);
      } else if (std::get<EnvironmentFlowFailure>(projected).kind ==
                 EnvironmentFlowError::kResourceLimit) {
        return projected;
      } else if (unresolved_demand) {
        *unresolved_demand = std::move(demand);
      }
    }
    if (auto* environments = std::get_if<EnvironmentFlow>(&result)) {
      environments->demand = std::move(demand);
    }
    return result;
  } catch (const std::bad_alloc&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return EnvironmentFlowFailure{EnvironmentFlowError::kResourceLimit, {}};
  }
}

std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow& flow,
                             ExceptionEnvironmentUse use, EntryFrameCount entry_frames) {
  return AnalyzeBindings(flow, use, {}, entry_frames);
}

std::variant<EnvironmentFlow, EnvironmentFlowFailure>
AnalyzeExceptionEnvironments(const ExceptionFlow& flow,
                             EntryFrameCount entry_frames,
                             std::shared_ptr<const EnvironmentDemand>& unresolved_demand) {
  unresolved_demand.reset();
  return AnalyzeBindings(flow, ExceptionEnvironmentUse::kSource, {}, entry_frames,
                         detail::EnvironmentPopCheck::kRequireFrame, &unresolved_demand);
}

std::variant<CaptureEnvironmentBindings, EnvironmentFlowFailure>
AnalyzeCaptureEnvironmentBindings(const ExceptionFlow& flow) {
  auto result = AnalyzeBindings(flow, ExceptionEnvironmentUse::kSource, {}, {},
                                detail::EnvironmentPopCheck::kIgnoreUnobservedFrame);
  if (const auto* failure = std::get_if<EnvironmentFlowFailure>(&result)) return *failure;
  auto& bindings = std::get<EnvironmentFlow>(result);
  return CaptureEnvironmentBindings{std::move(bindings.environments), std::move(bindings.before),
      std::move(bindings.bindings)};
}

namespace {
using CaptureRouteError = EnvironmentFrameError;
using RouteDepth = EnvironmentCaptureObservation;
using DepthState = RouteDepth::State;
void IndexRouteEdges(const ExceptionFlow& flow, std::span<const EnvironmentFrameEdge> list,
    std::span<std::uint8_t> mask, std::span<const std::uint8_t> excluded) {
  for (const auto& edge : list) {
    if (edge.source.value >= flow.nodes.size()) throw CaptureRouteError::kInput;
    const auto& node = flow.nodes[edge.source.value];
    if (edge.ordinal >= node.successors.size() || edge.ordinal >= node.successor_count ||
        node.successors[edge.ordinal].kind != edge.kind) throw CaptureRouteError::kInput;
    const auto bit = static_cast<std::uint8_t>(std::uint8_t{1} << edge.ordinal);
    if ((mask[edge.source.value] & bit) ||
        (!excluded.empty() && (excluded[edge.source.value] & bit))) throw CaptureRouteError::kInput;
    mask[edge.source.value] |= bit;
  }
}
template<class State> struct CaptureRouteTable {
  std::span<State> before_transition;
  std::span<State> after_transition = {};
  std::span<const std::uint8_t> transition_edges = {};
  std::span<const std::uint8_t> blocked_commits = {};
  std::span<const std::uint8_t> inactive_edges = {};
  std::span<const std::uint8_t> after_inactive_edges = {};
  EnvironmentCaptureArc Arc(ExceptionNodeId source, std::size_t ordinal, ExceptionNodeId target) const {
    const auto bit = static_cast<std::uint8_t>(std::uint8_t{1} << ordinal);
    const auto listed = [&](std::span<const std::uint8_t> edges) {
      return !edges.empty() && (edges[source.value] & bit);
    };
    return {listed(transition_edges), listed(inactive_edges), listed(after_inactive_edges),
            !blocked_commits.empty() && blocked_commits[target.value] != 0};
  }
};
// Scalar constants of the register SSA: literals, copies, the typed truth
// operations and unanimous phis. Arguments, catch payloads and every other
// operation carry none.
constexpr std::uint8_t kScalarUnvisited = 0, kScalarTrue = 1, kScalarFalse = 2,
    kScalarUndefined = 3, kScalarNull = 4, kScalarHole = 5, kScalarNone = 6,
    kScalarActive = 255;

std::optional<bool> ScalarTruth(std::uint8_t kind, UnaryOperator op) {
  if (kind < kScalarTrue || kind > kScalarNull) return {};
  // Pinned JEQZ/JNEZ test exactly false or a zero number, so undefined and
  // null take neither branch. ToBoolean and negation use ordinary truth.
  switch (op) {
    case UnaryOperator::kLogicalNot: return kind != kScalarTrue;
    case UnaryOperator::kToBoolean: return kind == kScalarTrue;
    case UnaryOperator::kFalseOrZero: return kind == kScalarFalse;
    case UnaryOperator::kTrueOrNonzeroNumber: return kind == kScalarTrue;
    default: return {};
  }
}

std::uint8_t LiteralKind(const ScalarValue& scalar) {
  if (const auto* special = std::get_if<SpecialValue>(&scalar)) {
    switch (*special) {
      case SpecialValue::kUndefined: return kScalarUndefined;
      case SpecialValue::kNull: return kScalarNull;
      case SpecialValue::kTrue: return kScalarTrue;
      case SpecialValue::kFalse: return kScalarFalse;
      default: break;
    }
  }
  return kScalarNone;
}

// The one constant of two route sets. A side without one leaves none.
std::uint8_t Agreed(std::uint8_t first, std::uint8_t second) {
  const bool constant = first >= kScalarTrue && first <= kScalarHole;
  return constant && first == second ? first : kScalarNone;
}

// The second state of a trace as a graph. An arc belongs to it when a node
// that state reached owns it, or when it is a listed transition leaving the
// first state. Inactive and decided arcs and blocked Commit targets end it.
struct SecondState {
  const ExceptionFlow& flow;
  CaptureRouteTable<RouteDepth> table;
  // A listed transition that a route of the first state can still take. The
  // owner may lie in both states: the arc then carries both kinds of route.
  bool Enters(ExceptionNodeId source, std::uint8_t ordinal) const {
    using enum EnvironmentCaptureStage;
    return table.before_transition[source.value].state != DepthState::kUnreached &&
        table.Arc(source, ordinal, flow.nodes[source.value].successors[ordinal].target)
            .Follow(kBeforeTransition) == kAfterTransition;
  }
  bool Continues(ExceptionNodeId source, std::uint8_t ordinal) const {
    return Reached(source) && table.Arc(source, ordinal, flow.nodes[source.value].successors[ordinal].target)
        .Follow(EnvironmentCaptureStage::kAfterTransition).has_value();
  }
  bool Reached(ExceptionNodeId node) const {
    return node.value < flow.nodes.size() &&
        table.after_transition[node.value].state != DepthState::kUnreached;
  }
};

// An arc by which a route of the first state enters the second one.
struct SecondStateEntry {
  ExceptionNodeId source;
  std::uint8_t ordinal;
};

// The same arcs below a root that holds every entering one. A node dominates
// another in this tree when every second-state route to it passes that node.
struct SecondStateAdjacency {
  const SecondState& state;
  std::span<const SecondStateEntry> entries;
  std::size_t Size() const { return state.flow.nodes.size() + 1; }
  bool Valid(std::uint32_t from) const {
    if (from == state.flow.nodes.size()) return true;
    const auto& node = state.flow.nodes[from];
    return node.successor_count <= node.successors.size();
  }
  std::size_t Count(std::uint32_t from) const {
    if (from == state.flow.nodes.size()) return entries.size();
    const auto& node = state.flow.nodes[from];
    std::size_t count = 0;
    for (std::uint8_t edge = 0; edge < node.successor_count; ++edge)
      count += state.Continues({from}, edge);
    return count;
  }
  BlockId Target(std::uint32_t from, std::size_t ordinal) const {
    if (from == state.flow.nodes.size()) {
      const auto& entry = entries[ordinal];
      const auto& node = state.flow.nodes[entry.source.value];
      return {node.successors[entry.ordinal].target.value};
    }
    const auto& node = state.flow.nodes[from];
    for (std::uint8_t edge = 0; edge < node.successor_count; ++edge)
      if (state.Continues({from}, edge) && ordinal-- == 0)
        return {node.successors[edge].target.value};
    return {UINT32_MAX};  // The builder asks only for ordinals below Count.
  }
};

class ScalarConstants {
 public:
  ScalarConstants(const SecondState& state, const ExceptionSsa& ssa,
                  std::span<const ExceptionNodeId> phases,
                  const DominatorTree& second, std::pmr::memory_resource& memory)
      : state_(state), flow_(state.flow), ssa_(ssa), phases_(phases),
        second_(second), memory_(memory),
        everywhere_(ssa.Values().size(), kScalarUnvisited, &memory),
        constant_(ssa.Values().size(), kScalarUnvisited, &memory),
        mixed_(ssa.Values().size(), kScalarUnvisited, &memory) {}

  // SSA value that the instruction of Before node `before` reads in `slot`.
  std::optional<SsaValueId> Read(ExceptionNodeId before,
                                  const ScalarSlot& slot) const {
    if (before.value >= flow_.nodes.size()) return {};
    const auto id = flow_.nodes[before.value].instruction.value;
    if (id >= flow_.instructions.size()) return {};
    const auto& effects = flow_.instructions[id].effects.normal_registers;
    const auto reads = ssa_.Reads(before);
    if (effects.read_count > effects.reads.size()) return {};
    for (std::uint8_t i = 0; i < effects.read_count; ++i) {
      const auto& read = effects.reads[i];
      const bool same = read.index() == slot.index() &&
          (std::holds_alternative<Accumulator>(slot) ||
           std::get<abc::RegisterId>(slot) == std::get<abc::RegisterId>(read));
      if (same && i < reads.size() && reads[i].ordinal == i &&
          reads[i].value.value < ssa_.Values().size())
        return reads[i].value;
    }
    return {};
  }

  // Constant of `value` on every execution that reaches its definition.
  std::uint8_t Everywhere(SsaValueId value) {
    if (value.value >= everywhere_.size()) return kScalarNone;
    std::pmr::vector<Frame> stack(&memory_);
    std::uint8_t result = kScalarNone;
    // A frame that asked for an operand keeps `waiting` until it resumes.
    const auto deliver = [&](std::uint8_t kind) {
      everywhere_[stack.back().value.value] = kind;
      stack.pop_back();
      if (stack.empty()) result = kind;
      else stack.back().incoming = kind;
    };
    Frame root;
    root.value = value;
    stack.push_back(root);
    while (!stack.empty()) {
      auto& frame = stack.back();
      if (frame.waiting) {
        frame.waiting = false;
        if (frame.form == Form::kPhi) Join(frame, frame.incoming);
        else {
          deliver(frame.form == Form::kCopy ? frame.incoming
                                            : Truth(frame.incoming, frame.op));
          continue;
        }
      } else if (frame.stage == Stage::kStart) {
        frame.stage = Stage::kOperands;
        auto& memo = everywhere_[frame.value.value];
        if (memo != kScalarUnvisited) {
          deliver(memo == kScalarActive ? kScalarNone : memo);
          continue;
        }
        memo = kScalarActive;
        if (std::holds_alternative<PhiValue>(
                ssa_.Values()[frame.value.value].origin)) {
          frame.form = Form::kPhi;
          frame.count =
              static_cast<std::uint32_t>(ssa_.Inputs(frame.value).size());
        } else switch (Define(frame)) {
          case Definition::kNone:
            deliver(kScalarNone);
            continue;
          case Definition::kImmediate:
            deliver(frame.immediate);
            continue;
          case Definition::kOperand:
            break;
        }
      }
      for (;;) {
        if (frame.next >= frame.count) {
          deliver(frame.conflict ? kScalarNone : frame.common);
          break;
        }
        std::optional<SsaValueId> operand = frame.operand;
        if (frame.form == Form::kPhi) {
          const auto arms = ssa_.Inputs(frame.value);
          if (frame.next < arms.size()) operand = arms[frame.next].value;
        }
        ++frame.next;
        if (!operand || operand->value >= everywhere_.size()) {
          if (frame.form != Form::kPhi) {
            deliver(kScalarNone);
            break;
          }
          Join(frame, kScalarNone);  // An input outside the SSA carries none.
          continue;
        }
        Frame child;
        child.value = *operand;
        frame.waiting = true;
        stack.push_back(child);
        break;
      }
    }
    return result;
  }

  // Constant of `value` at `use`, on every route of the second state that
  // reaches that node. A route runs the definition in that state, or read it
  // in the first state and carried the value across its first transition.
  std::uint8_t After(SsaValueId value, ExceptionNodeId use) {
    if (value.value >= everywhere_.size()) return kScalarNone;
    std::pmr::vector<Frame> stack(&memory_);
    std::uint8_t result = kScalarNone;
    const auto deliver = [&](std::uint8_t kind) {
      stack.pop_back();
      if (stack.empty()) result = kind;
      else stack.back().incoming = kind;
    };
    Frame root;
    root.value = value;
    root.use = use;
    stack.push_back(root);
    while (!stack.empty()) {
      auto& frame = stack.back();
      if (frame.waiting) {
        frame.waiting = false;
        if (frame.stage == Stage::kMixed) {
          const auto kind = Agreed(Everywhere(frame.value), frame.incoming);
          mixed_[frame.value.value] = kind;
          deliver(kind);
          continue;
        }
        if (frame.form == Form::kPhi) Join(frame, frame.incoming);
        else {
          const auto kind = frame.form == Form::kCopy
              ? frame.incoming : Truth(frame.incoming, frame.op);
          constant_[frame.value.value] = kind;
          deliver(kind);
          continue;
        }
      } else if (frame.stage == Stage::kStart) {
        const auto& origin = ssa_.Values()[frame.value.value].origin;
        const auto* phi = std::get_if<PhiValue>(&origin);
        const auto* instruction = std::get_if<InstructionValue>(&origin);
        if (phi) frame.node = ExceptionNodeId{phi->block.value};
        else if (instruction)
          frame.node = ExceptionNodeId{instruction->instruction.value};
        // The second state never runs a definition it does not reach, so the
        // read only has the value of the first state.
        if ((!phi && !instruction) || !state_.Reached(frame.node)) {
          deliver(Everywhere(frame.value));
          continue;
        }
        frame.weak = !second_.Dominates({frame.node.value}, {frame.use.value});
        frame.stage = Stage::kOperands;
        auto& memo = frame.weak ? mixed_[frame.value.value]
                                : constant_[frame.value.value];
        if (memo == kScalarActive) {
          deliver(kScalarNone);  // Still resolved above: a cycle carries none.
          continue;
        }
        if (memo != kScalarUnvisited) {
          deliver(memo);
          continue;
        }
        memo = kScalarActive;
        if (frame.weak) {
          // Routes that skip the definition keep the first-state value, so
          // both states have to agree.
          frame.stage = Stage::kMixed;
          Frame child;
          child.value = frame.value;
          child.use = frame.node;
          frame.waiting = true;
          stack.push_back(child);
          continue;
        }
        if (phi) {
          frame.form = Form::kPhi;
          frame.count =
              static_cast<std::uint32_t>(ssa_.Inputs(frame.value).size());
        } else switch (Define(frame)) {
          case Definition::kNone:
            memo = kScalarNone;
            deliver(kScalarNone);
            continue;
          case Definition::kImmediate:
            memo = frame.immediate;
            deliver(memo);
            continue;
          case Definition::kOperand:
            break;
        }
      }
      for (;;) {
        if (frame.next >= frame.count) {
          const auto kind = frame.conflict ? kScalarNone : frame.common;
          constant_[frame.value.value] = kind;
          deliver(kind);
          break;
        }
        Frame child;
        if (frame.form == Form::kPhi) {
          const auto arms = ssa_.Inputs(frame.value);
          if (frame.next >= arms.size()) {
            ++frame.next;
            continue;
          }
          const auto& arm = arms[frame.next];
          ++frame.next;
          bool reached = false, crossed = false;
          ArrivalOf(arm, frame.node, child.use, reached, crossed);
          // A route that crossed the transition carries the value of the
          // first state.
          if (crossed) Join(frame, Everywhere(arm.value));
          if (!reached) continue;
          if (arm.value.value >= everywhere_.size()) {
            Join(frame, kScalarNone);
            continue;
          }
          child.value = arm.value;
        } else {
          child.value = *frame.operand;
          child.use = *Before(frame.node);
          ++frame.next;
        }
        frame.waiting = true;
        stack.push_back(child);
        break;
      }
    }
    return result;
  }

 private:
  enum class Form : std::uint8_t { kPhi, kCopy, kUnary };
  enum class Stage : std::uint8_t { kStart, kOperands, kMixed };
  enum class Definition : std::uint8_t { kNone, kImmediate, kOperand };
  struct Frame {
    SsaValueId value{};
    std::optional<SsaValueId> operand{};
    ExceptionNodeId node{}, use{};
    std::uint32_t next = 0, count = 0;
    std::uint8_t common = kScalarNone, incoming = kScalarNone,
                  immediate = kScalarNone;
    Form form = Form::kPhi;
    UnaryOperator op = UnaryOperator::kToBoolean;
    Stage stage = Stage::kStart;
    bool weak = false, waiting = false, conflict = false;
  };

  static std::uint8_t Truth(std::uint8_t kind, UnaryOperator op) {
    const auto truth = ScalarTruth(kind, op);
    return truth ? (*truth ? kScalarTrue : kScalarFalse) : kScalarNone;
  }
  static void Join(Frame& frame, std::uint8_t kind) {
    if (kind < kScalarTrue || kind > kScalarHole ||
        (frame.common != kScalarNone && frame.common != kind))
      frame.conflict = true;
    else frame.common = kind;
  }

  // Before node of the instruction that owns Commit node `commit`.
  std::optional<ExceptionNodeId> Before(ExceptionNodeId commit) const {
    if (commit.value >= flow_.nodes.size()) return {};
    const auto instruction = flow_.nodes[commit.value].instruction.value;
    if (instruction >= flow_.instructions.size()) return {};
    const auto node = phases_[static_cast<std::size_t>(instruction) * 3];
    if (node.value >= flow_.nodes.size()) return {};
    const auto& found = flow_.nodes[node.value];
    if (found.instruction.value != instruction ||
        found.phase != ExceptionPhase::kBefore)
      return {};
    return node;
  }

  // How the instruction that defines `frame.value` derives its constant: an
  // immediate kind, or its operand in `frame.operand`.
  Definition Define(Frame& frame) {
    const auto* definition = std::get_if<InstructionValue>(
        &ssa_.Values()[frame.value.value].origin);
    if (!definition) return Definition::kNone;  // the invocation entry
    const ExceptionNodeId node{definition->instruction.value};
    if (node.value >= flow_.nodes.size() ||
        flow_.nodes[node.value].phase != ExceptionPhase::kCommit)
      return Definition::kNone;  // a catch payload
    const auto id = flow_.nodes[node.value].instruction;
    if (id.value >= flow_.instructions.size()) return Definition::kNone;
    const auto& operation = flow_.instructions[id.value].operation;
    if (std::holds_alternative<LoadHole>(operation)) {
      frame.immediate = kScalarHole;
      return Definition::kImmediate;
    }
    const auto* assignment = std::get_if<ScalarAssignment>(&operation);
    const auto* scalar = assignment
        ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
    const auto* unary = assignment
        ? std::get_if<UnaryExpression>(&assignment->expression) : nullptr;
    std::optional<ScalarSlot> slot;
    if (scalar) {
      if (const auto* reg = std::get_if<abc::RegisterId>(scalar)) slot = *reg;
      else if (std::holds_alternative<Accumulator>(*scalar))
        slot = Accumulator{};
      else {
        frame.immediate = LiteralKind(*scalar);
        return Definition::kImmediate;
      }
      frame.form = Form::kCopy;
    } else if (unary) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&unary->input))
        slot = *reg;
      else if (std::holds_alternative<Accumulator>(unary->input))
        slot = Accumulator{};
      frame.form = Form::kUnary;
      frame.op = unary->op;
    } else return Definition::kNone;
    // The operand of a truth operation may be a literal, which is not folded.
    if (!slot) return Definition::kNone;
    const auto before = Before(node);
    if (!before) return Definition::kNone;
    frame.node = node;
    frame.operand = Read(*before, *slot);
    frame.count = 1;
    return frame.operand ? Definition::kOperand : Definition::kNone;
  }

  // The kinds of second-state route that reach the phi at `block` along
  // `arm`: one that already reached the owner of the arc, and one that
  // crosses the listed transition from the first state. Both can exist.
  void ArrivalOf(const PhiInput& arm, ExceptionNodeId block,
                 ExceptionNodeId& owner, bool& reached, bool& crossed) const {
    reached = crossed = false;
    const auto* edge = std::get_if<SsaEdge>(&arm.edge);
    if (!edge || edge->source.value >= flow_.nodes.size()) return;
    owner = ExceptionNodeId{edge->source.value};
    const auto& node = flow_.nodes[owner.value];
    if (edge->successor >= node.successor_count ||
        edge->successor >= node.successors.size() ||
        node.successors[edge->successor].target != block)
      return;
    reached = state_.Continues(owner, edge->successor);
    crossed = state_.Enters(owner, edge->successor);
  }

  const SecondState& state_;
  const ExceptionFlow& flow_;
  const ExceptionSsa& ssa_;
  std::span<const ExceptionNodeId> phases_;
  const DominatorTree& second_;
  std::pmr::memory_resource& memory_;
  std::pmr::vector<std::uint8_t> everywhere_, constant_, mixed_;
};

// Arcs that no after-transition route takes. A branch that the second state
// reaches is decided when the scalar it reads has one constant on every route
// of that state to the read. Returns the number of arcs added to `guarded`.
//
// A route reads a definition in the second state, or read it in the first
// state and carried the value across a listed transition. The dominator tree
// of the second state, which starts at every such transition, tells the two
// apart. Every route to the read passes a definition that dominates it, which
// keeps the constant of the second-state arrivals at that definition. A
// definition that the state never reached keeps the constant of every
// execution. Any other definition needs both constants to agree. One tree and
// three memo tables over the SSA values serve every branch of the pass. The
// arcs are applied once the pass ends, so that all of them see the same
// routes.
std::size_t IndexAfterStateGuards(const ExceptionFlow& flow,
    const ExceptionSsa& ssa, CaptureRouteTable<RouteDepth> table,
    std::span<std::uint8_t> guarded, std::vector<EnvironmentFrameEdge>& result,
    std::pmr::memory_resource& memory) {
  const auto count = flow.nodes.size();
  if (count >= UINT32_MAX || table.before_transition.size() != count ||
      table.after_transition.size() != count ||
      table.transition_edges.size() != count ||
      table.blocked_commits.size() != count ||
      table.inactive_edges.size() != count || guarded.size() != count)
    return 0;
  const SecondState state{flow, table};
  std::pmr::vector<SecondStateEntry> entries(&memory);
  for (std::uint32_t n = 0; n < count; ++n) {
    const auto& node = flow.nodes[n];
    if (node.successor_count > node.successors.size()) throw CaptureRouteError::kInput;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      if (node.successors[e].target.value >= count) throw CaptureRouteError::kInput;
      if (state.Enters({n}, e)) {
        entries.push_back({{n}, e});
      }
    }
  }
  if (entries.empty()) return 0;
  const auto built = [&]() -> DominatorResult {
    try {
      return detail::DominatorBuilder(
          SecondStateAdjacency{state, entries},
          {static_cast<std::uint32_t>(count)}).Build();
    } catch (DominatorError error) {
      throw error == DominatorError::kWorkLimit
          ? CaptureRouteError::kWorkLimit : CaptureRouteError::kResourceLimit;
    }
  }();
  const auto* second = std::get_if<DominatorTree>(&built);
  if (!second) throw CaptureRouteError::kResourceLimit;
  std::pmr::vector<ExceptionNodeId> phases(flow.instructions.size() * 3, {},
                                             &memory);
  for (std::uint32_t n = 0; n < count; ++n) {
    const auto& node = flow.nodes[n];
    if (node.instruction.value < flow.instructions.size())
      phases[static_cast<std::size_t>(node.instruction.value) * 3 +
             static_cast<std::size_t>(node.phase)] = {n};
  }
  ScalarConstants constants(state, ssa, phases, *second, memory);
  std::pmr::vector<EnvironmentFrameEdge> decided(&memory);
  for (std::uint32_t n = 0; n < count; ++n) {
    const auto& node = flow.nodes[n];
    if (node.phase != ExceptionPhase::kCommit || !state.Reached({n}) ||
        node.instruction.value >= flow.instructions.size())
      continue;
    const auto* branch = std::get_if<BranchOperation>(
        &flow.instructions[node.instruction.value].operation);
    if (!branch) continue;
    const auto index = static_cast<std::size_t>(node.instruction.value) * 3;
    const auto read = phases[index];
    const auto& input = branch->predicate.input;
    std::uint8_t literal = kScalarNone;
    std::optional<SsaValueId> value;
    if (const auto* reg = std::get_if<abc::RegisterId>(&input))
      value = constants.Read(read, *reg);
    else if (std::holds_alternative<Accumulator>(input))
      value = constants.Read(read, Accumulator{});
    else literal = LiteralKind(input);
    const auto kind = value ? constants.After(*value, read) : literal;
    const auto truth = ScalarTruth(kind, branch->predicate.op);
    if (!truth) continue;
    for (std::uint8_t e = 0; e < node.successor_count; ++e) {
      if (e >= node.successors.size()) break;
      const auto& arc = node.successors[e];
      const auto bit = static_cast<std::uint8_t>(std::uint8_t{1} << e);
      const bool taken = (arc.kind == ExceptionArcKind::kTaken) == *truth;
      if (taken || (guarded[n] & bit) || (table.inactive_edges[n] & bit) ||
          !state.Reached(arc.target))
        continue;
      decided.push_back({{n}, e, arc.kind});
    }
  }
  result.reserve(decided.size());
  for (const auto& edge : decided) {
    guarded[edge.source.value] |= static_cast<std::uint8_t>(
        std::uint8_t{1} << edge.ordinal);
    result.push_back(edge);
  }
  return decided.size();
}

template<class State, class Transfer, class Join>
void TraceRoutes(const ExceptionFlow& flow, CaptureRouteTable<State> table, std::pmr::memory_resource& memory,
                 State entry, Transfer transfer, Join join) {
  struct Arrival {
    ExceptionNodeId phase;
    bool transitioned;
  };
  std::pmr::vector<Arrival> pending(&memory);
  table.before_transition.front() = entry;
  pending.push_back({{0}, false});
  // A phase changes on its first arrival and at most once on disagreement,
  // within each state. The after state includes repeated transitions. Their
  // physical pushes and pops still update the chain, so a stack-changing
  // backedge degrades to varying rather than being unfolded.
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto [phase, transitioned] = pending[i];
    const auto& node = flow.nodes[phase.value];
    if (node.instruction.value >= flow.instructions.size() ||
        node.successor_count > node.successors.size()) throw CaptureRouteError::kInput;
    auto outgoing = (transitioned ? table.after_transition : table.before_transition)[phase.value];
    const auto transition = detail::EnvironmentTransition(flow.instructions[node.instruction.value], node.phase);
    if (!transition) throw CaptureRouteError::kInput;
    transfer(phase, *transition, outgoing);
    for (std::size_t j = 0; j < node.successor_count; ++j) {
      const auto target = node.successors[j].target;
      if (target.value >= table.before_transition.size()) throw CaptureRouteError::kInput;
      using enum EnvironmentCaptureStage;
      const auto next = table.Arc(phase, j, target).Follow(transitioned ? kAfterTransition : kBeforeTransition);
      if (!next) continue;
      const bool next_state = *next == kAfterTransition;
      auto& incoming = (next_state ? table.after_transition : table.before_transition)[target.value];
      if (!join(incoming, outgoing)) continue;
      pending.push_back({target, next_state});
    }
  }
}

// The chain that leaves a phase: its arrival and the frame effect of the
// phase. Pushing after consuming an entry frame cannot restore that frame.
void LeavePhase(RouteDepth& outgoing, detail::FrameTransition transition) {
  if (outgoing.hops == UINT32_MAX) throw CaptureRouteError::kResourceLimit;
  ++outgoing.hops;
  auto& [local, outer] = outgoing.chain;
  if (transition == detail::FrameTransition::kPush) {
    if (local == UINT32_MAX) throw CaptureRouteError::kResourceLimit;
    ++local;
  } else if (transition == detail::FrameTransition::kPop) {
    if (local) --local;
    else {
      if (outer.value == UINT32_MAX) throw CaptureRouteError::kResourceLimit;
      ++outer.value;
    }
  }
}

void TraceCaptureRoutes(const ExceptionFlow& flow, CaptureRouteTable<RouteDepth> table, std::pmr::memory_resource& memory) {
  // Even a varying state retains a chain from its first incoming path. Keep
  // applying frame effects to that witness as it reaches other phases.
  const auto transfer = [](ExceptionNodeId, detail::FrameTransition transition, RouteDepth& outgoing) {
    LeavePhase(outgoing, transition);
  };
  const auto join = [](RouteDepth& incoming, const RouteDepth& outgoing) {
    if (incoming.state == DepthState::kUnreached) {
      incoming = outgoing;
    } else if (incoming.state == DepthState::kFixed &&
        (outgoing.state == DepthState::kVarying || incoming.chain.locals != outgoing.chain.locals ||
         incoming.chain.outer != outgoing.chain.outer)) {
      incoming.state = DepthState::kVarying;
    } else {
      return false;
    }
    return true;
  };
  RouteDepth entry;
  entry.state = DepthState::kFixed;
  TraceRoutes(flow, table, memory, entry, transfer, join);
}

using FrameHeight = std::int64_t;
using FrameArrivals = std::variant<RepresentativeFrameArrivals, EnvironmentFrameError>;

FrameArrivals ProposeDeepestFrameArrivals(const ExceptionFlow& flow,
    std::span<std::optional<std::int8_t>> change, void (*checkpoint)()) {
  using Error = EnvironmentFrameError;
  using detail::FrameTransition;
  using Height = FrameHeight;
  constexpr Height kUnreached = std::numeric_limits<Height>::min();
  struct Component {
    std::uint32_t root;
    std::size_t first;
  };
  const auto count = flow.nodes.size();
  auto& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<PhaseComponentVisit> visits(count, {}, &memory);
  std::pmr::vector<Height> height(count, 0, &memory), shift(count, kUnreached, &memory);
  std::pmr::vector<std::uint32_t> active(&memory), dfs(&memory), members(&memory);
  std::pmr::vector<Component> components(&memory);
  VisitPhaseComponents(visits, active, dfs, 1,
      [&](std::uint32_t phase) { return flow.nodes[phase].successor_count; },
      [&](std::uint32_t phase, std::uint8_t ordinal) -> std::optional<std::uint32_t> {
        const auto next = flow.nodes[phase].successors[ordinal].target.value;
        if (next >= count) throw Error::kInput;
        return next;
      },
      [&](std::uint32_t phase, std::optional<std::uint32_t> parent) {
        if (checkpoint) checkpoint();
        const auto& node = flow.nodes[phase];
        if (node.instruction.value >= flow.instructions.size() ||
            node.successor_count > node.successors.size()) throw Error::kInput;
        const auto transition = detail::EnvironmentTransition(flow.instructions[node.instruction.value], node.phase);
        if (!transition) throw Error::kInput;
        change[phase] = (*transition == FrameTransition::kPush) - (*transition == FrameTransition::kPop);
        if (parent) height[phase] = height[*parent] + *change[*parent];
      },
      [&](std::uint32_t root, std::span<const std::uint32_t> component) {
        components.push_back({root, members.size()});
        members.insert(members.end(), component.begin(), component.end());
      });
  // DFS gives an initial relative height within each component. Ordinary
  // arcs must agree with it. An exceptional arc can carry a different
  // height back into its own component. Keep it as an alternate arrival
  // below, so the physical replay still observes any change on each turn.
  // On the component DAG retain the greatest reached shift.
  shift[0] = 0;
  auto end = members.size();
  for (auto i = components.rbegin(); i != components.rend(); ++i) {
    for (const auto phase : std::span(members).subspan(i->first, end - i->first)) {
      if (checkpoint) checkpoint();
      const auto& node = flow.nodes[phase];
      const auto height_out = height[phase] + *change[phase];
      for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
        const auto next = arc.target.value;
        const auto target = visits[next].component;
        const auto offset = height_out - height[next];
        if (target == i->root) {
          if (offset != 0 && arc.kind != ExceptionArcKind::kException)
            return Error::kCorrespondence;
        } else {
          shift[target] = std::max(shift[target], shift[i->root] + offset);
        }
      }
    }
    end = i->first;
  }
  std::pmr::vector<EnvironmentFrameEdge> alternatives(&memory);
  for (std::uint32_t phase = 0; phase < count; ++phase) {
    if (checkpoint) checkpoint();
    const auto component = visits[phase].component;
    if (component == UINT32_MAX) continue;
    const auto height_out = height[phase] + shift[component] + *change[phase];
    const auto& node = flow.nodes[phase];
    for (std::uint8_t i = 0; i < node.successor_count; ++i) {
      const auto& arc = node.successors[i];
      const auto next = arc.target.value;
      if (height_out == height[next] + shift[visits[next].component]) continue;
      if (arc.kind != ExceptionArcKind::kException) return Error::kCorrespondence;
      alternatives.push_back({{phase}, i, arc.kind});
    }
  }
  RepresentativeFrameArrivals result;
  result.alternatives.reserve(alternatives.size());
  result.alternatives.assign(alternatives.begin(), alternatives.end());
  return result;
}

// Ordinary arcs constrain relative frame heights even across SCC boundaries.
// Keep them before considering exceptional constraints. An inconsistent
// exceptional edge becomes an alternate arrival, never a removed effect.
// Weighted union by rank with path compression keeps the work near linear.
FrameArrivals ProposeConstrainedFrameArrivals(const ExceptionFlow& flow,
    std::span<const std::optional<std::int8_t>> change, void (*checkpoint)()) {
  struct FrameHeightSet {
    std::uint32_t parent;
    FrameHeight offset = 0;
    std::uint8_t rank = 0;
  };
  auto& memory = *std::pmr::new_delete_resource();
  std::pmr::vector<FrameHeightSet> sets(flow.nodes.size(), {}, &memory);
  for (std::uint32_t phase = 0; phase < sets.size(); ++phase) sets[phase].parent = phase;
  const auto find = [&](std::uint32_t phase) {
    auto root = phase;
    FrameHeight offset = 0;
    while (sets[root].parent != root) {
      offset += sets[root].offset;
      root = sets[root].parent;
    }
    auto remaining = offset;
    while (phase != root) {
      auto& node = sets[phase];
      const auto previous = node.parent;
      const auto step = node.offset;
      node.parent = root;
      node.offset = remaining;
      remaining -= step;
      phase = previous;
    }
    return std::pair{root, offset};
  };
  const auto constrain = [&](std::uint32_t source, std::uint32_t target) {
    const auto [left, from] = find(source);
    const auto [right, to] = find(target);
    const auto offset = from + *change[source] - to;
    if (left == right) return offset == 0;
    if (sets[left].rank < sets[right].rank) {
      sets[left].parent = right;
      sets[left].offset = -offset;
    } else {
      sets[right].parent = left;
      sets[right].offset = offset;
      if (sets[left].rank == sets[right].rank) ++sets[left].rank;
    }
    return true;
  };
  for (std::uint32_t phase = 0; phase < sets.size(); ++phase) {
    if (checkpoint) checkpoint();
    if (!change[phase]) continue;
    const auto& node = flow.nodes[phase];
    for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
      if (arc.kind != ExceptionArcKind::kException && !constrain(phase, arc.target.value))
        return EnvironmentFrameError::kCorrespondence;
    }
  }
  RepresentativeFrameArrivals result;
  for (std::uint32_t phase = 0; phase < sets.size(); ++phase) {
    if (checkpoint) checkpoint();
    if (!change[phase]) continue;
    const auto& node = flow.nodes[phase];
    for (std::uint8_t ordinal = 0; ordinal < node.successor_count; ++ordinal) {
      const auto& arc = node.successors[ordinal];
      if (arc.kind == ExceptionArcKind::kException && !constrain(phase, arc.target.value))
        result.alternatives.push_back({{phase}, ordinal, arc.kind});
    }
  }
  return result;
}

}  // namespace

std::variant<RepresentativeFrameArrivals, EnvironmentFrameError>
ProposeEnvironmentFrameArrivals(const ExceptionFlow& flow, void (*checkpoint)()) {
  using Error = EnvironmentFrameError;
  try {
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX) return Error::kInput;
    std::pmr::vector<std::optional<std::int8_t>> change(count, {}, std::pmr::new_delete_resource());
    auto deepest = ProposeDeepestFrameArrivals(flow, change, checkpoint);
    const auto* failure = std::get_if<Error>(&deepest);
    if (!failure || *failure != Error::kCorrespondence) return deepest;
    return ProposeConstrainedFrameArrivals(flow, change, checkpoint);
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<EnvironmentCaptureRoutes, EnvironmentFrameError> AnalyzeEnvironmentCaptureRoutes(
    const ExceptionFlow& flow, std::span<const BoundLexicalSite> bindings) {
  using Error = EnvironmentFrameError;
  try {
    if (bindings.empty()) return EnvironmentCaptureRoutes{EnvironmentCaptureAncestry::kRebaseCells, 0};
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX) return Error::kInput;
    auto& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<RouteDepth> before(count, {}, &memory);
    TraceCaptureRoutes(flow, {before}, memory);

    auto ancestry = EnvironmentCaptureAncestry::kRebaseCells;
    for (const auto& binding : bindings) {
      const auto* expected = std::get_if<CapturedDepth>(&binding.binding.environment);
      if (binding.instruction >= count) return Error::kInput;
      const auto& node = flow.nodes[binding.instruction];
      const auto depth = before[binding.instruction];
      if (depth.state == DepthState::kUnreached || node.phase != ExceptionPhase::kBefore) return Error::kInput;
      const auto& operation = flow.instructions[node.instruction.value].operation;
      const auto* load = std::get_if<LexicalLoad>(&operation);
      const auto* store = std::get_if<LexicalStore>(&operation);
      if (!load && !store) return Error::kInput;
      const auto& address = load ? load->address : store->address;
      if (address.slot.value != binding.binding.slot.value) return Error::kBinding;
      const bool selects_local = address.depth.value < depth.chain.locals;
      const bool matches = expected
          ? !selects_local && std::uint64_t{depth.chain.outer.value} + address.depth.value - depth.chain.locals == expected->value
          : selects_local;
      if (depth.state != DepthState::kFixed || !matches)
        ancestry = EnvironmentCaptureAncestry::kPreserveChain;
    }
    return EnvironmentCaptureRoutes{ancestry, {}};
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<EnvironmentCaptureTransitions, EnvironmentFrameError>
AnalyzeEnvironmentCaptureTransitions(const ExceptionFlow& flow,
    std::span<const EnvironmentFrameEdge> transitions,
    std::span<const ExceptionNodeId> blocked_commits,
    std::span<const ExceptionNodeId> observations,
    std::span<const EnvironmentFrameEdge> inactive, const ExceptionSsa* ssa,
    EnvironmentCaptureCheck check) {
  using Error = EnvironmentFrameError;
  try {
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX || transitions.empty()) return Error::kInput;
    auto& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<RouteDepth> before(count, {}, &memory), after(count, {}, &memory);
    std::pmr::vector<std::uint8_t> edges(count, 0, &memory), blocked(count, 0, &memory);
    std::pmr::vector<std::uint8_t> excluded(count, 0, &memory),
        guarded(count, 0, &memory);
    IndexRouteEdges(flow, inactive, excluded, {});
    IndexRouteEdges(flow, transitions, edges, excluded);
    for (const auto phase : blocked_commits) {
      if (phase.value >= count || flow.nodes[phase.value].phase != ExceptionPhase::kCommit ||
          blocked[phase.value]) return Error::kInput;
      blocked[phase.value] = 1;
    }
    const auto trace = [&] {
      std::fill(before.begin(), before.end(), RouteDepth{});
      std::fill(after.begin(), after.end(), RouteDepth{});
      const CaptureRouteTable<RouteDepth> table{before, after, edges, blocked,
                                                excluded, guarded};
      TraceCaptureRoutes(flow, table, memory);
    };
    trace();
    EnvironmentCaptureTransitions result;
    // The refinements below only serve a trace that stays varying.
    const auto varying = [&] {
      return std::ranges::any_of(observations, [&](ExceptionNodeId phase) {
        return phase.value >= count ||
            before[phase.value].state == DepthState::kVarying ||
            after[phase.value].state == DepthState::kVarying;
      });
    };
    bool open = varying();
    std::size_t retired = 0;
    // A crossing that arrives with the chain already recorded before the same
    // target adds no after-transition observation and keeps the first state.
    // The chain that arrives is the one that leaves the source: an arc of a
    // Commit phase carries the frame effect of that phase.
    if (open)
      for (const auto& edge : transitions) {
        const auto& origin = flow.nodes[edge.source.value];
        const auto target = origin.successors[edge.ordinal].target;
        auto leaving = before[edge.source.value];
        leaving.hops = 0;
        const auto transition = detail::EnvironmentTransition(
            flow.instructions[origin.instruction.value], origin.phase);
        if (!transition) return Error::kInput;
        LeavePhase(leaving, *transition);
        const auto* source = leaving.Fixed();
        const auto* fixed = before[target.value].Fixed();
        const bool same = source && fixed && source->locals == fixed->locals &&
            source->outer == fixed->outer;
        if (!same) continue;
        edges[edge.source.value] &= static_cast<std::uint8_t>(
            ~(std::uint8_t{1} << edge.ordinal));
        ++retired;
      }
    // The first-state chains do not depend on the second state, so one pass
    // retires every neutral crossing. An exact trace is then complete and
    // costs no more.
    if (retired) {
      result.neutral.reserve(retired);
      for (const auto& edge : transitions) {
        if (!(edges[edge.source.value] & (1U << edge.ordinal)))
          result.neutral.push_back(edge);
      }
      trace();
      open = varying();
    }
    // One pass decides every branch of the second state on the same routes,
    // with one tree and one set of memo tables. A branch that only a decided
    // arc would decide stays undecided: the trace then stays varying. A
    // second trace applies the decided arcs to the sites.
    if (open && ssa &&
        IndexAfterStateGuards(
            flow, *ssa, {before, after, edges, blocked, excluded, guarded},
            guarded, result.after_inactive, memory))
      trace();
    if (check == EnvironmentCaptureCheck::kUnobservedEntryPop && blocked_commits.empty()) {
      const auto entry_frame = [](const RouteDepth& route) {
        const auto* chain = route.Fixed();
        return chain && chain->outer == CapturedDepth{} && chain->locals == 0;
      };
      // A neutral arrival can be considered unchanged here only when both
      // paths reach the actual invocation entry, with no local allocations.
      const bool entries = std::ranges::all_of(transitions, [&](const auto& edge) {
        const auto n = edge.source.value;
        return flow.nodes[n].phase == ExceptionPhase::kBefore &&
            edge.kind == ExceptionArcKind::kException && entry_frame(before[n]) &&
            (!after[n].Witness() || entry_frame(after[n]));
      });
      if (entries) {
        result.entry_pop_unobserved = true;
        for (std::size_t n = 0; n < count; ++n) {
          const auto& phase = flow.nodes[n];
          if (phase.phase != ExceptionPhase::kBefore || !after[n].Witness()) continue;
          const auto& instruction = flow.instructions[phase.instruction.value];
          if (std::holds_alternative<PopEnvironment>(instruction.operation)) {
            // A later pop could dereference a value reached by the first
            // pop. It has no entry-frame certificate.
            if (entry_frame(after[n])) continue;
          } else if (!detail::ObservesEnvironment(instruction) && !EnvironmentFrames::Observe(instruction.operation)) {
            continue;
          }
          result.entry_pop_unobserved = false;
          break;
        }
      }
    }
    result.sites.reserve(observations.size());
    for (const auto phase : observations) {
      if (phase.value >= count) return Error::kInput;
      const auto& first = before[phase.value];
      const auto& second = after[phase.value];
      result.exact &= first.state != DepthState::kVarying && second.state != DepthState::kVarying;
      result.sites.push_back({phase, first, second});
    }
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}

std::variant<ExceptionBindingView, EnvironmentFlowFailure> ExceptionBindingView::Build(
    const ExceptionFlow& flow, const EnvironmentFrames& frames,
    std::span<const EnvironmentFrameEdge> alternative_arrivals) {
  if (alternative_arrivals.empty())
    return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
  for (const auto& edge : alternative_arrivals) {
    if (!frames.After(edge.source))
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph, {}};
  }
  auto result = AnalyzeBindings(flow, ExceptionEnvironmentUse::kSource, alternative_arrivals);
  if (const auto* failure = std::get_if<EnvironmentFlowFailure>(&result)) return *failure;
  auto bindings = std::get<EnvironmentFlow>(std::move(result));
  for (std::uint32_t n = 0; n < bindings.before.size(); ++n) {
    const auto before = frames.Before({n});
    if (before.has_value() != bindings.Reachable(n))
      return EnvironmentFlowFailure{EnvironmentFlowError::kInvalidGraph,
          flow.instructions[flow.nodes[n].instruction.value].pc};
  }
  const auto routes = AnalyzeEnvironmentCaptureRoutes(flow, bindings.bindings);
  if (const auto* error = std::get_if<EnvironmentFrameError>(&routes))
    return EnvironmentFlowFailure{*error == EnvironmentFrameError::kResourceLimit ?
        EnvironmentFlowError::kResourceLimit : EnvironmentFlowError::kInvalidGraph, {}};
  const auto& capture = std::get<EnvironmentCaptureRoutes>(routes);
  return ExceptionBindingView(std::move(bindings), capture.ancestry);
}

std::variant<EnvironmentBindingTransitions, EnvironmentFrameError>
AnalyzeEnvironmentBindingTransitions(const ExceptionFlow& flow, const ExceptionBindingView& view,
    std::span<const EnvironmentFrameEdge> transitions, std::span<const ExceptionNodeId> observations) {
  using Error = EnvironmentFrameError;
  using detail::FrameTransition;
  struct Binding {
    DepthState state = DepthState::kUnreached;
    EnvironmentRef current = CapturedDepth{};
    bool installed = false;
  };
  try {
    const auto count = flow.nodes.size();
    if (!count || count >= UINT32_MAX || transitions.empty() || view.Before().size() != count)
      return Error::kInput;
    auto& memory = *std::pmr::new_delete_resource();
    std::pmr::vector<Binding> before(count, {}, &memory), after(count, {}, &memory);
    std::pmr::vector<std::uint8_t> edges(count, 0, &memory);
    std::pmr::vector<std::optional<EnvironmentId>> allocations(count, {}, &memory);
    IndexRouteEdges(flow, transitions, edges, {});
    for (const auto& edge : transitions) {
      if (edge.kind != ExceptionArcKind::kException) return Error::kInput;
    }
    for (const auto& allocation : view.Allocations()) {
      if (allocation.instruction >= count || allocations[allocation.instruction]) return Error::kInput;
      allocations[allocation.instruction] = allocation.environment;
    }
    const auto& layout = view.Environments();
    EnvironmentBindingTransitions result{};
    result.initial_allocations.assign(layout.Size(), 1);
    const auto transfer = [&](ExceptionNodeId phase, FrameTransition change, Binding& value) {
      if (change == FrameTransition::kPush) {
        const auto id = allocations[phase.value];
        if (!id || id->value >= result.initial_allocations.size()) throw Error::kCorrespondence;
        if (value.installed) result.initial_allocations[id->value] = 0;
        value.installed = true;
        if (value.state != DepthState::kFixed) return;
        const auto* definition = id ? layout.Find(*id) : nullptr;
        const auto& op = flow.instructions[flow.nodes[phase.value].instruction.value].operation;
        const auto* push = std::get_if<PushEnvironment>(&op);
        if (!definition || !push || push->slots != definition->allocation.slots ||
            push->scope != definition->allocation.scope) throw Error::kCorrespondence;
        if (value.current != definition->parent) value.state = DepthState::kVarying;
        else value.current = *id;
      } else if (change == FrameTransition::kPop && value.state == DepthState::kFixed) {
        auto parent = layout.Ancestor(value.current, {1});
        if (const auto* ref = std::get_if<EnvironmentRef>(&parent)) value.current = *ref;
        else throw Error::kBinding;
      }
    };
    const auto join = [](Binding& dest, const Binding& source) {
      if (dest.state == DepthState::kUnreached) { dest = source; return true; }
      bool changed = false;
      if (source.installed && !dest.installed) { dest.installed = true; changed = true; }
      if (dest.state == DepthState::kFixed &&
          (source.state == DepthState::kVarying || source.current != dest.current)) {
        dest.state = DepthState::kVarying; changed = true;
      }
      return changed;
    };
    TraceRoutes(flow, CaptureRouteTable<Binding>{before, after, edges}, memory,
        Binding{DepthState::kFixed, CapturedDepth{}}, transfer, join);
    result.later_allocations.resize(layout.Size());
    for (const auto& allocation : view.Allocations()) {
      if (allocation.environment.value >= result.later_allocations.size()) return Error::kCorrespondence;
      result.later_allocations[allocation.environment.value] |= after[allocation.instruction].state != DepthState::kUnreached;
    }
    result.sites.reserve(observations.size());
    for (const auto phase : observations) {
      if (phase.value >= count) return Error::kInput;
      EnvironmentBindingTransitionSite site{phase, {}, {}};
      const auto binding = [](const Binding& value) -> std::optional<EnvironmentRef> {
        if (value.state == DepthState::kVarying) throw Error::kBinding;
        if (value.state == DepthState::kFixed) return value.current;
        return {};
      };
      site.before = binding(before[phase.value]);
      site.after = binding(after[phase.value]);
      result.sites.push_back(site);
    }
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::analysis
