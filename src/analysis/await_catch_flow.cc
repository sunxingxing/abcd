// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/await_catch_flow.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/exception_dispatch.h"
#include <algorithm>
#include <bit>
#include <memory_resource>
#include <stdexcept>

namespace abcd::analysis {
namespace {
constexpr auto kPhases = RawEventGraph::kPhases;
struct Summary {
  std::optional<abc::CodeOffset> read, unknown, cover, terminal;
  bool operator==(const Summary&) const = default;
};
CatchFlowFailure CatchFailure(const RawEventFailure& failure) {
  CatchFlowError kind;
  switch (failure.kind) {
    case RawEventError::kRegion: kind = CatchFlowError::kRegion; break;
    case RawEventError::kTarget: kind = CatchFlowError::kTarget; break;
    case RawEventError::kCorrespondence: kind = CatchFlowError::kCorrespondence; break;
    case RawEventError::kResourceLimit: kind = CatchFlowError::kResourceLimit; break;
    case RawEventError::kWorkLimit: kind = CatchFlowError::kWorkLimit; break;
  }
  return {kind, failure.pc};
}
class Flow {
 public:
  Flow(const abc::MethodBody& body, std::span<const AwaitRegion> regions,
       abc::ProfileId profile, std::uint64_t frame, abc::CodeOffset completion)
      : graph_(body, memory_), queries_(memory_.Resource()) {
    const auto count = body.instructions.size();
    if (count > (UINT32_MAX - 1) / kPhases) Fail(CatchFlowError::kResourceLimit);
    auto found = FindAwaitRegions(body, profile, frame);
    if (auto* e = std::get_if<AwaitRegionFailure>(&found))
      Fail(e->kind == AwaitRegionError::kResourceLimit ? CatchFlowError::kResourceLimit : CatchFlowError::kProtocol, e->pc);
    const auto& verified = std::get<std::vector<AwaitRegion>>(found);
    if (!std::equal(regions.begin(), regions.end(), verified.begin(), verified.end()))
      Fail(CatchFlowError::kProtocol);
    const auto dispatch = graph_.Select(profile);
    graph_.Allocate();
    // The verified protocols are ordered and each spans contiguous sites.
    // The event extension only needs membership, not a region ID.
    std::pmr::vector<std::uint8_t> owner(count, memory_.Resource());
    std::size_t cursor = 0;
    for (const auto& region : regions) {
      if (!region.instructions) Fail(CatchFlowError::kProtocol, region.await);
      while (cursor < count && body.instructions[cursor].offset < region.await) ++cursor;
      for (const auto pc : *region.instructions) {
        if (cursor == count || body.instructions[cursor].offset != pc)
          Fail(CatchFlowError::kProtocol, pc);
        owner[cursor++] = 1;
      }
      const auto target = dispatch.Find(region.await);
      if (target != dispatch.Find(region.reject)) Fail(CatchFlowError::kProtocol, region.await);
      if (target && target->handler_pc != completion) {
        const auto handler = target->handler_pc;
        const auto node = !queries_.empty() && queries_.back().query.handler == handler
            ? queries_.back().node : static_cast<std::uint32_t>(Site(handler) * kPhases + 2);
        queries_.push_back({{region.await, region.result_store, handler, region.result, CatchFlowRole::kResult}, node});
        queries_.push_back({{region.await, region.mode_store, handler, region.resume_mode, CatchFlowRole::kResumeMode}, node});
      }
    }
    struct Extension final : RawEventExtension {
      Extension(const abc::MethodBody& body, std::span<const std::uint8_t> owner,
                std::uint64_t frame) : body(body), owner(owner), frame(frame) {}
      const abc::MethodBody& body;
      std::span<const std::uint8_t> owner;
      std::uint64_t frame;
      std::optional<RawEventExtensionEffect> Effect(std::size_t i) const override {
        if (!owner[i]) return {};
        RawEventExtensionEffect effect;
        const auto coroutine = LiftCoroutineInstruction(body.instructions[i].decoded, frame);
        if (const auto* transfer = std::get_if<CoroutineTransfer>(&coroutine)) {
          effect.registers.reads[0] = transfer->state;
          effect.registers.reads[1] = transfer->value;
          effect.registers.read_count = 2;
          effect.registers.write = Accumulator{};
          if (transfer->kind == CoroutineTransferKind::kAwait)
            effect.exceptional = ExceptionalCompletion::kMayThrow;
          else if (transfer->kind != CoroutineTransferKind::kSuspend) effect.unknown = true;
        } else if (const auto* read = std::get_if<CoroutineRead>(&coroutine)) {
          effect.resume = read->kind == CoroutineReadKind::kResumeValue;
          effect.registers.reads[0] = read->state;
          effect.registers.read_count = 1;
          effect.registers.write = Accumulator{};
        } else effect.unknown = true;
        return effect;
      }
      bool Resume(std::size_t i) const override { return owner[i] != 0; }
    } extension{body, owner, frame};
    graph_.Connect(dispatch, profile, frame, &extension);
  }
  [[noreturn]] static void Fail(CatchFlowError kind, std::optional<abc::CodeOffset> pc = {}) {
    throw CatchFlowFailure{kind, pc};
  }
  std::size_t Site(abc::CodeOffset pc) { return graph_.Site(pc); }
  abc::CodeOffset Pc(std::uint32_t node) const { return graph_.Pc(node); }
  Summary Boundary(CatchFlowState state) {
    if (state.node >= graph_.Nodes().size()) Fail(CatchFlowError::kCorrespondence);
    if (graph_.Nodes()[state.node].phase == CatchFlowPhase::kCallerExit) return {{}, {}, {}, Pc(state.node)};
    const auto& n = graph_.Nodes()[state.node]; Summary s;
    const auto pc = Pc(state.node);
    const auto& e = n.registers;
    for (std::size_t r = 0; r < e.read_count; ++r) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&e.reads[r]); reg && *reg == state.slot) s.read = pc;
    }
    if (e.range && state.slot.value >= e.range->first.value &&
        std::uint64_t(state.slot.value) - e.range->first.value < e.range->count) s.read = pc;
    if (n.unknown) s.unknown = pc;
    if (e.write) if (const auto* reg = std::get_if<abc::RegisterId>(&*e.write); reg && *reg == state.slot) s.cover = pc;
    return s;
  }
  static bool Stop(const Summary& s) { return s.read || s.unknown || s.cover || s.terminal; }
  CatchFlowEvidence Evidence(const CatchFlowQuery& q, const Summary& s) const {
    auto kind = s.read ? CatchFlowOutcome::kObservedRead : s.unknown ? CatchFlowOutcome::kUnknownEffect :
        s.cover ? (s.terminal ? CatchFlowOutcome::kCoveredAndTerminal : CatchFlowOutcome::kCovered) :
        s.terminal ? CatchFlowOutcome::kTerminal : CatchFlowOutcome::kUnobserved;
    return {q, kind, s.read, s.unknown, s.cover, s.terminal};
  }
  std::pmr::vector<Summary> Summaries(std::span<const CatchFlowState> states) {
    std::pmr::vector<Summary> summaries(states.size(), memory_.Resource());
    // Reverse closure edges; every state has at most three outgoing edges.
    // Link by index so growth cannot invalidate an incoming edge. Reverse
    // traversal follows insertion order backwards, without sorting edges.
    struct Arc { std::size_t predecessor, next; };
    constexpr auto missing = static_cast<std::size_t>(-1);
    std::pmr::vector<std::size_t> heads(states.size(), missing, memory_.Resource());
    std::pmr::vector<Arc> reverse(memory_.Resource());
    std::pmr::vector<std::size_t> queue(memory_.Resource());
    std::pmr::vector<std::uint8_t> queued(states.size(), memory_.Resource());
    const auto find = [&](CatchFlowState key) {
      const auto at = std::lower_bound(states.begin(), states.end(), key,
          [&](auto a, auto b) { return a < b; });
      if (at == states.end() || *at != key) Fail(CatchFlowError::kCorrespondence);
      return static_cast<std::size_t>(at - states.begin());
    };
    const auto enqueue = [&](std::size_t id) { if (!queued[id]) { queued[id] = 1; queue.push_back(id); } };
    for (std::size_t i = 0; i < states.size(); ++i) {
      summaries[i] = Boundary(states[i]);
      if (Stop(summaries[i])) enqueue(i);
      else {
        const auto& node = graph_.Nodes()[states[i].node];
        for (std::size_t j = 0; j < node.count; ++j) {
          const auto target = find({node.next[j], states[i].slot});
          reverse.push_back({i, heads[target]});
          heads[target] = reverse.size() - 1;
        }
      }
    }
    // Propagate only presence, never repeatedly improving a witness in a cycle.
    // Deterministic node order selects a real reachable witness for each bit.
    for (std::size_t cursor = 0; cursor < queue.size(); ++cursor) {
      const auto id = queue[cursor]; queued[id] = 0;
      const auto s = summaries[id];
      for (auto edge = heads[id]; edge != missing; edge = reverse[edge].next) {
        const auto predecessor = reverse[edge].predecessor;
        auto& p = summaries[predecessor]; bool changed = false;
        const auto merge = [&](auto& to, const auto& from) { if (!to && from) { to = from; changed = true; } };
        merge(p.read, s.read); merge(p.unknown, s.unknown); merge(p.cover, s.cover); merge(p.terminal, s.terminal);
        if (changed) enqueue(predecessor);
      }
    }
    return summaries;
  }
  AwaitCatchFlowProof Prove() {
    AwaitCatchFlowProof result;
    if (queries_.empty()) return result;
    {
      // Group roots by register so each graph node needs just one marker.
      // Successors preserve the queried register, including on back edges.
      std::pmr::vector<CatchFlowState> roots(memory_.Resource());
      roots.reserve(queries_.size());
      for (const auto& q : queries_)
        roots.push_back({q.node, q.query.slot});
      std::ranges::sort(roots, {}, &CatchFlowState::slot);
      std::pmr::vector<std::optional<abc::RegisterId>> seen(graph_.Nodes().size(), memory_.Resource());
      const auto add = [&](CatchFlowState state) {
        if (state.node >= seen.size()) Fail(CatchFlowError::kCorrespondence);
        if (seen[state.node] == state.slot) return;
        seen[state.node] = state.slot;
        result.states.push_back(state);
      };
      for (const auto& root : roots) {
        auto cursor = result.states.size();
        add(root);
        while (cursor < result.states.size()) {
          const auto state = result.states[cursor++];
          if (Stop(Boundary(state))) continue;
          const auto& node = graph_.Nodes()[state.node];
          for (std::size_t j = 0; j < node.count; ++j) add({node.next[j], state.slot});
        }
      }
    }
    std::ranges::sort(result.states);
    result.queries = Queries(result.states);
    return result;
  }
  std::vector<CatchFlowEvidence> Queries(std::span<const CatchFlowState> states) {
    const auto summaries = Summaries(states);
    std::vector<CatchFlowEvidence> result;
    result.reserve(queries_.size());
    for (const auto& q : queries_) {
      const CatchFlowState root{q.node, q.query.slot};
      const auto at = std::lower_bound(states.begin(), states.end(), root,
          [&](auto a, auto b) { return a < b; });
      if (at == states.end() || *at != root) Fail(CatchFlowError::kCorrespondence);
      result.push_back(Evidence(q.query, summaries[at - states.begin()]));
    }
    return result;
  }
  VerifiedCatchFlow Verify(const AwaitCatchFlowProof& proof) {
    if (proof.queries.size() != queries_.size()) Fail(CatchFlowError::kCorrespondence);
    for (std::size_t i = 0; i < proof.states.size(); ++i) {
      if ((i && !(proof.states[i - 1] < proof.states[i])) || proof.states[i].node >= graph_.Nodes().size())
        Fail(CatchFlowError::kCorrespondence);
    }
    // Check the supplied closure from its independently derived roots, rather
    // than trusting producer membership or a caller-provided consumed mask.
    {
      std::pmr::vector<std::uint8_t> reached(proof.states.size(), memory_.Resource());
      std::pmr::vector<std::size_t> pending(memory_.Resource());
      const auto visit = [&](CatchFlowState s) {
        const auto at = std::lower_bound(proof.states.begin(), proof.states.end(), s,
            [&](auto a, auto b) { return a < b; });
        if (at == proof.states.end() || *at != s) Fail(CatchFlowError::kCorrespondence);
        const auto i = static_cast<std::size_t>(at - proof.states.begin());
        if (!reached[i]) { reached[i] = 1; pending.push_back(i); }
      };
      for (const auto& q : queries_) visit({q.node, q.query.slot});
      for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
        const auto s = proof.states[pending[cursor]];
        if (Stop(Boundary(s))) continue;
        for (std::size_t j = 0; j < graph_.Nodes()[s.node].count; ++j) visit({graph_.Nodes()[s.node].next[j], s.slot});
      }
      if (pending.size() != proof.states.size()) Fail(CatchFlowError::kCorrespondence);
    }
    if (Queries(proof.states) != proof.queries) Fail(CatchFlowError::kCorrespondence);
    return {};
  }
 private:
  RawEventArena memory_;
  RawEventGraph graph_;
  struct QueryRoot {
    CatchFlowQuery query;
    std::uint32_t node;
  };
  std::pmr::vector<QueryRoot> queries_;
};
}
std::variant<AwaitCatchFlowProof, CatchFlowFailure> ProveAwaitCatchFlow(
    const abc::MethodBody& body, std::span<const AwaitRegion> regions,
    abc::ProfileId profile, std::uint64_t frame, abc::CodeOffset completion) {
  try { return Flow(body, regions, profile, frame, completion).Prove(); }
  catch (const CatchFlowFailure& failure) { return failure; }
  catch (const RawEventFailure& failure) { return CatchFailure(failure); }
  catch (const std::bad_alloc&) { return CatchFlowFailure{CatchFlowError::kResourceLimit, {}}; }
  catch (const std::length_error&) { return CatchFlowFailure{CatchFlowError::kResourceLimit, {}}; }
}
std::variant<VerifiedCatchFlow, CatchFlowFailure> VerifyAwaitCatchFlow(
    const abc::MethodBody& body, std::span<const AwaitRegion> regions,
    abc::ProfileId profile, std::uint64_t frame, abc::CodeOffset completion,
    const AwaitCatchFlowProof& proof) {
  try { return Flow(body, regions, profile, frame, completion).Verify(proof); }
  catch (const CatchFlowFailure& failure) { return failure; }
  catch (const RawEventFailure& failure) { return CatchFailure(failure); }
  catch (const std::bad_alloc&) { return CatchFlowFailure{CatchFlowError::kResourceLimit, {}}; }
  catch (const std::length_error&) { return CatchFlowFailure{CatchFlowError::kResourceLimit, {}}; }
}
} // namespace abcd::analysis
