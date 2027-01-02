// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/graph/value_flow.h"
#include "abcd/ir/ordered_faults.h"
#include "abcd/native/control_layout.h"

namespace abcd::native {
// The lowering must match the interrupted request even to claim the
// normal path. A stronger prefix proof also needs the normal phase.
enum class MemoryWitness { kMismatch, kNormalOnly, kOrdered };
inline MemoryWitness VerifyMemoryRequest(const Operation& op, bool load, unsigned count,
                                         unsigned step_bytes, ir::TransferProtocol protocol = {}) {
  // A doubleword scalar and a pair of words can have identical fault
  // footprints. Check the operand shape before projecting memory effects.
  if (protocol.exclusive_pair != (op.memory.exclusive && op.memory.pair))
    return MemoryWitness::kMismatch;
  const auto effects = NativePhase::ProjectBoth(op);
  if (effects.abrupt != ir::Completion::kMayFault) return MemoryWitness::kMismatch;
  const auto& memory = effects.before_abrupt.memory;
  // A fixed contiguous sequence determines every ordinal and its end.
  if (memory.atomic_update != protocol.atomic_update || (protocol.atomic_update && !load) ||
      memory.Reads() != load || memory.Writes() != (!load || protocol.atomic_update) ||
      !memory.sequence.Bytes() || memory.sequence.count != count ||
      memory.sequence.step_bytes != step_bytes) return MemoryWitness::kMismatch;
  const auto faults = ir::ProjectOrderedFaults(effects, protocol);
  return faults ? MemoryWitness::kOrdered : MemoryWitness::kNormalOnly;
}

// The control proof checks the layout against the CFG. This cursor checks
// the lowering against that same layout, including physically reordered
// blocks. Scope events have no instruction identity of their own.
class OpenEmissionOrder {
 public:
  OpenEmissionOrder(std::span<const Point> graph, std::span<const LayoutRange> ranges)
      : graph_(graph), ranges_(ranges), end_(ranges.empty() ? graph.size() : 0) {}

  bool Consume(std::size_t site) {
    if (!valid_ || site >= graph_.size()) return valid_ = false;
    while (Next()) {
      if (next_++ == site) return true;
      if (!CanSkip(next_ - 1)) break;
    }
    return valid_ = false;
  }
  bool Valid() const { return valid_; }
  bool Finish() {
    while (Next())
      if (!CanSkip(next_++)) return valid_ = false;
    return valid_;
  }

 private:
  bool Next() {
    while (valid_ && next_ == end_ && !ranges_.empty()) {
      const auto& range = ranges_.front();
      ranges_ = ranges_.subspan(1);
      if (range.kind != LayoutRange::Kind::kBlock) continue;
      next_ = range.first;
      end_ = range.end;
      if (next_ >= end_ || end_ > graph_.size()) valid_ = false;
    }
    return valid_ && next_ < end_;
  }
  bool CanSkip(std::size_t site) const {
    // Unmatched data operations lose their own dependent paths in the
    // solver. Control words are independently decoded even when folded,
    // so a listed return or branch needs an explicit emission witness.
    const auto& op = graph_[site].operation;
    return !op || (!op->PlainReturn() && !Branch(op->op));
  }
  std::span<const Point> graph_;
  std::span<const LayoutRange> ranges_;
  std::size_t next_ = 0, end_;
  bool valid_ = true;
};

// One transient byte per physical point. Consume the local lowering marks
// in place. An unseen predecessor contributes nothing, a lost relation
// overrides every matching predecessor, including a late loop backedge.
struct OpenStep {
  enum State : std::uint8_t { kMissing, kMatched, kReached, kLost };
  State state : 2 = kMissing;
  std::uint8_t vector_checked : 1 = 0;
  std::uint8_t ordered_memory : 1 = 0;
  // Mutually exclusive terminal primitives. A generic state assignment
  // cannot witness an external event, even at the same physical PC.
  enum class Boundary : std::uint8_t { kLocal, kInvoke, kTail, kLanding, kTerminal, kEnvironment, kLink, kPointer };
  Boundary boundary : 3 = Boundary::kLocal;
  std::uint8_t floating_checked : 1 = 0;

  bool CanHandOff(Op op) const {
    return (op == Op::kCall && boundary == Boundary::kInvoke) ||
           (op == Op::kSupervisorCall && boundary == Boundary::kEnvironment);
  }

  bool MatchesBoundary(const Operation& op) const {
    if (op.TransformsLink())
      return boundary == Boundary::kLink && op.link_modifier == LinkModifier::kStack &&
             (op.op == Op::kPointerTransform || op.op == Op::kReturn);
    if (op.op == Op::kPointerTransform) return boundary == Boundary::kPointer;
    if (op.op == Op::kCall) return boundary == Boundary::kInvoke;
    if (op.op == Op::kTailCall) return boundary == Boundary::kTail;
    if (SynchronousTrap(op.op)) return boundary == Boundary::kTerminal;
    if (op.op == Op::kRegionExit && boundary == Boundary::kTerminal)
      return !op.register_target && !op.immediate;
    if (op.op == Op::kBranchTargetIdentification) return boundary == Boundary::kLanding;
    if (op.SingleSystemInstruction()) return op.bits == 64 && boundary == Boundary::kEnvironment;
    if (op.ScalableVectorMemory()) return boundary == Boundary::kEnvironment && ordered_memory;
    if (op.ScalableWhile() || op.op == Op::kScalableBroadcast) return boundary == Boundary::kEnvironment;
    if (op.ScalarScalableCount() || op.Waits() ||
        op.op == Op::kSystemRead || op.op == Op::kSystemWrite ||
        op.op == Op::kSupervisorCall || op.op == Op::kRegionExit)
      return boundary == Boundary::kEnvironment;
    if (op.EnvironmentTransfer() || op.SystemAccess()) return false;  // No matching request protocol yet.
    return boundary == Boundary::kLocal;
  }
};
static_assert(sizeof(OpenStep) == 1);

// Discovery retains one empty point per gap. Check the physical projection
// without walking the skipped bytes. Successor propagation rejects entry
// into a gap, including implicit fallthrough.
inline bool CompactPhysicalLayout(std::span<const Point> graph, std::size_t words, std::size_t count) {
  if (graph.empty() || !words || !graph.front().operation || !graph.back().operation) return false;
  std::size_t next = 0;
  bool gap = false;
  for (const auto& point : graph) {
    if (!point.operation) {
      if (gap) return false;
      gap = true;
      continue;
    }
    const auto word = point.original_word;
    if (!count || word >= words || (gap ? word <= next : word != next) || point.overlaps_data)
      return false;
    const auto op = point.operation->op;
    if (op == Op::kSupervisorCall ||
        (op == Op::kRegionExit && (!word || point.operation->register_target || point.operation->immediate)))
      return false;
    --count;
    next = word + 1;
    gap = false;
  }
  return !count && next == words;
}

template<class CheckControl>
artifact::OpenPathEvidence VerifyOpenPaths(std::span<const Point> graph, std::span<OpenStep> steps,
                                          CheckControl check_control, bool emitted_handoff = false,
                                          std::size_t fragmented = 0, std::size_t words = 0,
                                          std::size_t taken_exits = 0, bool fallthrough = false) {
  if (graph.empty() || graph.size() != steps.size()) return {};
  if ((fallthrough && !emitted_handoff) || (taken_exits && (fragmented || words != graph.size()))) return {};
  if (fragmented && (emitted_handoff || !CompactPhysicalLayout(graph, words, fragmented))) return {};
  artifact::OpenPathEvidence result;
  bool valid = true;
  using enum OpenStep::State;
  using enum OpenStep::Boundary;
  bool interaction_closed = true;
  bool terminal = false;
  auto merge = [&](std::size_t id, bool lost) {
    if (!valid) return false;
    if (id >= graph.size() || !graph[id].operation || (!fragmented && graph[id].Word(id) != id)) {
      valid = false;
      return false;
    }
    auto& step = steps[id];
    const bool reached = step.state == kReached;
    if (step.state == kLost || (reached && !lost)) return false;
    const bool checked = step.vector_checked;
    const auto& op = *graph[id].operation;
    // A compact gap cannot supply a resume location for a service.
    // Only a witnessed stop before the physical word is permitted.
    if (fragmented && op.op == Op::kRegionExit && step.boundary != kTerminal) {
      valid = false;
      return false;
    }
    const bool external = Branch(op.op) && graph[id].target >= graph.size();
    // Account once per physical site. A late predecessor can withdraw
    // every observation at the site, including both halves of a pair.
    auto account = [&](bool add) {
      auto update = [&](std::size_t& field, unsigned count = 1) {
        if (add) field += count;
        else field -= count;
      };
      update(result.matched);
      if (external) update(result.taken_exits);
      if (checked) update(result.vector_access_sites);
      if (step.floating_checked) {
        update(result.floating_sites);
        if (op.element_bits && op.bits > op.element_bits) update(result.packed_floating_sites);
      }
      if (op.op == Op::kCall || op.op == Op::kTailCall) {
        update(result.requests);
        if (op.op == Op::kTailCall) update(result.tails);
      } else if (step.boundary == kEnvironment && op.ScalarScalableCount()) {
        update(result.scalable_count_sites);
      } else if (step.boundary == kEnvironment && op.ReadsScalableLength()) {
        update(result.scalable_vector_sites);
        if (op.ScalableVectorMemory()) update(result.predicated_memory_sites);
      } else if (step.boundary == kEnvironment && op.Waits()) {
        update(result.wait_sites);
      } else if (step.boundary == kEnvironment && op.SingleSystemInstruction()) {
        update(result.system_instruction_sites);
      } else if (step.boundary == kEnvironment && op.SystemAccess()) {
        update(result.system_register_sites);
      } else if (step.boundary == kEnvironment && op.op == Op::kRegionExit && op.register_target) {
        update(result.register_exits);
      } else if (step.boundary == kEnvironment) {
        update(result.supervisor_sites);
        if (op.op == Op::kRegionExit || (emitted_handoff && id + 1 == graph.size()))
          result.terminal_supervisor = add;
      } else if (op.Prefetch()) {
        update(result.prefetch_sites);
      } else if (step.boundary == kPointer) {
        update(result.pointer_operations);
      } else if (step.boundary == kLink) {
        update(result.link_operations);
        if (op.op == Op::kReturn) update(result.returns);
      } else if (op.PlainReturn()) update(result.returns);
      else if (op.AccessesMemory()) {
        const auto sequence = op.TransferSequence();
        update(result.memory_steps, sequence.count);
        if (op.memory.order != MemoryOrder::kPlain) update(result.ordered_accesses);
        if (op.memory.exclusive) update(result.monitor_steps);
        if (op.op == Op::kAtomic) {
          update(result.atomic_updates);
          if (op.memory.action == AtomicAction::kCompareExchange) update(result.compare_exchanges);
        }
        // Reuse the immutable lowering witness on both arrival and
        // withdrawal. A normal match alone says nothing about faults.
        if (!step.ordered_memory) {
          update(result.unresolved_local_exits);
        } else {
          update(result.ordered_fault_steps, sequence.count);
          if (op.WritesMemory()) update(result.store_prefixes, sequence.count - 1);
        }
      } else if (op.op == Op::kDataMemoryBarrier) {
        update(result.data_barriers);
      } else if (op.ExecutionHint()) {
        update(result.execution_hints);
      } else if (op.SystemHint() && op.op != Op::kBranchTargetIdentification) {
        update(result.system_hints);
      } else if (op.Barrier()) {
        update(result.other_barriers);
      } else if (op.op == Op::kClearExclusive) {
        update(result.monitor_steps);
      } else if (step.boundary == kTerminal) {
        update(op.op == Op::kRegionExit ? result.instruction_exits : result.terminal_traps);
      } else if (step.boundary == kLanding) {
        update(result.landing_checks);
      } else if (!checked && step.boundary != kEnvironment &&
                 ProjectEffects(op).abrupt != ir::Completion::kImpossible) {
        update(result.unresolved_local_exits);
      }
    };
    if (reached) {
      account(false);
    } else {
      ++result.reachable;
      terminal |= graph[id].NormalControl() == ir::NormalPath::kTerminal;
      // The backend binds each synthetic destination to its unique
      // physical predicate. A local edge cannot borrow this witness.
      if (external && (step.state != kMatched || !ir::HasNext(LocalPath(op.op)) ||
                       graph[id].target - graph.size() < std::size_t(emitted_handoff) ||
                       graph[id].target - graph.size() - emitted_handoff >= taken_exits)) {
        valid = false;
        return false;
      }
      if (Branch(op.op) || op.PlainReturn() || op.op == Op::kNop) {
        // The layout may absorb these instructions. Validate their physical
        // semantics even when no standalone statement has been emitted.
        if (!check_control(id, graph[id])) {
          if (Branch(op.op)) {
            // The dependency projection itself is no longer established.
            valid = false;
            return false;
          }
          lost = true;
        }
      } else if (step.state != kMatched) lost = true;
      if (!step.MatchesBoundary(op)) lost = true;
      if (!lost) {
        if (LocalPath(op.op) == ir::NormalPath::kTerminal &&
            !op.PlainReturn() && step.boundary != kTail && step.boundary != kTerminal &&
            step.boundary != kLink && step.boundary != kEnvironment)
          interaction_closed = false;
        account(true);
      }
    }
    step.state = lost ? kLost : kReached;
    return true;
  };
  std::pmr::vector<std::size_t> pending;
  graph::PropagateValues(pending, merge, [](auto, auto offer) { offer(0, false); },
      [&](std::size_t id, auto offer) {
        const auto& point = graph[id];
        point.VisitNormalSuccessors(id, [&](unsigned, ir::FlowEdgeKind kind, std::size_t next) {
          if (kind == ir::FlowEdgeKind::kTaken && next >= graph.size()) return;
          if (emitted_handoff && id + 1 == graph.size() && next == graph.size() &&
              (fallthrough || steps[id].CanHandOff(point.operation->op))) {
            result.range_bytes = steps[id].state == OpenStep::kReached ? graph.size() * 4 : 0;
            return;
          }
          offer(next, steps[id].state == OpenStep::kLost);
        });
      });
  // A lost predecessor never recovers, including a late loop backedge.
  // Publish only after all local successors have settled.
  const bool complete = interaction_closed && result.matched == result.reachable &&
                        !result.unresolved_local_exits && result.ordered_fault_steps == result.memory_steps;
  if (fragmented && result.reachable != fragmented) return {};
  if (result.taken_exits != taken_exits) return {};
  result.fallthrough_exit = fallthrough;
  result.fragmented_instructions = fragmented;
  const bool cut = result.register_exits || result.instruction_exits || result.taken_exits;
  result.no_local_exit = complete && !terminal && !cut && !emitted_handoff;
  result.leaf_interactions_closed = complete && !result.requests && !cut;
  result.interaction_closed = complete && (!result.supervisor_sites || result.requests || cut);
  return valid && (!emitted_handoff || result.range_bytes) ? result : artifact::OpenPathEvidence{};
}
}  // namespace abcd::native
