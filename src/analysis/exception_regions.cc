// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "abcd/analysis/exception_regions.h"

#include <algorithm>
#include <bit>
#include <new>
#include <ranges>
#include <set>
#include <stdexcept>


namespace abcd::analysis {
namespace {
bool Contains(InstructionRange range, std::size_t instruction) {
  return range.begin.value <= instruction && instruction < range.end.value;
}
bool IsHandlerTransport(const SemanticInstruction& instruction) {
  const auto& effects = instruction.effects;
  // The pattern-record predicate recognizes plain slot copies, including
  // values the VM may carry without reading or changing an environment.
  return effects.normal == LanguageEffect::kNone && effects.before_throw == LanguageEffect::kNone &&
      effects.exceptional == ExceptionalCompletion::kImpossible &&
      (AcceptsPatternRecordCopy(instruction.operation) ||
       std::holds_alternative<JumpOperation>(instruction.operation) ||
       std::holds_alternative<NoOperation>(instruction.operation));
}
struct EncodedRegion {
  TryId id;
  InstructionRange body;
  InstructionId handler;
};
}

std::variant<ExceptionRegions, CatchRegionFailure> BuildExceptionRegions(
    const abc::MethodBody& body, const ExceptionFlow& flow, CatchRegionLayout layout) {
  using Error = CatchRegionError;
  const auto fail = [](Error kind, abc::CodeOffset pc = {}, std::optional<TryId> region = {},
                      std::optional<CatchScope> conflicting_scope = {}) {
    return CatchRegionFailure{kind, pc, region, conflicting_scope};
  };
  const auto count = body.instructions.size();
  if (!count || count > UINT32_MAX || body.tries.size() > UINT32_MAX || flow.nodes.size() > UINT32_MAX ||
      count != flow.instructions.size()) return fail(Error::kInvalidFlow);
  try {
    ExceptionRegions result;
    std::vector<TryId> stack;
    std::vector<std::uint8_t> reachable;
    std::vector<ExceptionNodeId> pending;
    std::vector<std::optional<CatchScope>> entry_parents;
    auto& order = result.source_order;
    result.regions.reserve(body.tries.size());
    result.scopes.reserve(count);
    order.reserve(body.tries.size());
    stack.reserve(body.tries.size());
    entry_parents.reserve(body.tries.size());
    reachable.reserve(flow.nodes.size()); pending.reserve(flow.nodes.size());
    reachable.resize(flow.nodes.size());
    if (reachable.empty()) return fail(Error::kInvalidFlow);
    reachable[0] = 1; pending.push_back({0});
    for (std::size_t head = 0; head < pending.size(); ++head) {
      const auto& node = flow.nodes[pending[head].value];
      if (node.successor_count > node.successors.size()) return fail(Error::kInvalidFlow);
      for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
        if (arc.target.value >= reachable.size()) return fail(Error::kInvalidFlow);
        if (reachable[arc.target.value]) continue;
        reachable[arc.target.value] = 1; pending.push_back(arc.target);
      }
    }
    entry_parents.resize(body.tries.size());
    result.scopes.resize(count);
    const auto code_end = std::uint64_t(body.instructions.back().offset.value) +
                          body.instructions.back().decoded.size;
    const auto boundary = [&](std::uint64_t pc) -> InstructionId {
      if (pc == code_end) return {static_cast<std::uint32_t>(count)};
      if (pc > UINT32_MAX) throw fail(Error::kBoundary);
      const abc::CodeOffset target{static_cast<std::uint32_t>(pc)};
      const auto found = std::lower_bound(body.instructions.begin(), body.instructions.end(), target,
          [&](const auto& instruction, auto value) { return instruction.offset < value; });
      if (found == body.instructions.end() || found->offset != target)
        throw fail(Error::kBoundary, target);
      return {static_cast<std::uint32_t>(found - body.instructions.begin())};
    };
    // Method::FindCatchBlock in the pinned dynamic Ark VM selects the first
    // entry of the first covering try, as modeled by BuildExceptionDispatch.
    // Later entries do not own a catch scope. Their code still participates
    // in the original flow, including ordinary branches into that code.
    bool inferred = false;
    for (std::uint32_t i = 0; i < body.tries.size(); ++i) {
      const auto& region = body.tries[i];
      if (!region.handler_count || region.first_handler >= body.handlers.size() ||
          region.handler_count > body.handlers.size() - region.first_handler)
        return fail(Error::kHandlerShape, region.offset, TryId{i});
      const auto& handler = body.handlers[region.first_handler];
      if (handler.type)
        return fail(Error::kHandlerShape, handler.offset, TryId{i});
      const InstructionRange protect{boundary(region.offset.value),
          boundary(std::uint64_t(region.offset.value) + region.length)};
      const auto begin = boundary(handler.offset.value);
      const auto end = handler.length ? boundary(std::uint64_t(handler.offset.value) + handler.length) : begin;
      if (protect.begin > protect.end || (protect.begin == protect.end && region.length) ||
          protect.end > begin || begin.value >= count || (handler.length && begin >= end))
        return fail(Error::kHandlerShape, handler.offset, TryId{i});
      result.regions.push_back({protect, {begin, end}, HandlerId{region.first_handler}, {}, {}});
      order.push_back({i});
      inferred |= !handler.length;
    }
    // es2abc may record a catch handler's code_size as 0; the pinned
    // interpreter uses only its start. The shared method-entry reachability
    // gives the first cut for the code reached from a handler. Each protected
    // region can contribute its own further normal completions below.
    std::vector<std::uint8_t> normal;
    struct HandlerArrivals {
      std::uint32_t reachable = 0, inside = 0;
      std::uint32_t exceptional = 0, exceptional_inside = 0;
    };
    std::vector<HandlerArrivals> arrivals;
    std::vector<std::uint8_t> live_regions;
    std::vector<std::optional<ExceptionNodeId>> before_of;
    if (inferred) {
      normal.reserve(flow.nodes.size()); normal.resize(flow.nodes.size());
      arrivals.reserve(count); arrivals.resize(count);
      live_regions.reserve(body.tries.size()); live_regions.resize(body.tries.size());
      before_of.reserve(count); before_of.resize(count);
      for (std::size_t n = 0; n < flow.nodes.size(); ++n) {
        const auto& node = flow.nodes[n];
        if (node.instruction.value >= count || node.successor_count > node.successors.size())
          return fail(Error::kInvalidFlow);
        if (node.phase == ExceptionPhase::kBefore) before_of[node.instruction.value] = ExceptionNodeId{static_cast<std::uint32_t>(n)};
        if (reachable[n] && node.phase == ExceptionPhase::kBefore && node.exception && node.exception->target) {
          const auto region = node.exception->target->region;
          if (region.value >= live_regions.size()) return fail(Error::kInvalidFlow);
          live_regions[region.value] = 1;
          ++arrivals[result.regions[region.value].handler.begin.value].exceptional;
        }
        if (node.phase == ExceptionPhase::kCommit)
          for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
            if (arc.kind == ExceptionArcKind::kException) continue;
            if (arc.target.value >= flow.nodes.size()) return fail(Error::kInvalidFlow);
            const auto& target = flow.nodes[arc.target.value];
            if (target.phase != ExceptionPhase::kBefore || target.instruction.value >= count)
              return fail(Error::kInvalidFlow);
            auto& arrival = arrivals[target.instruction.value];
            if (reachable[n]) ++arrival.reachable;
          }
      }
      pending.clear(); normal[0] = 1; pending.push_back({0});
      for (std::size_t head = 0; head < pending.size(); ++head) {
        const auto& node = flow.nodes[pending[head].value];
        for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
          if (arc.kind == ExceptionArcKind::kException || arc.target.value >= normal.size() || normal[arc.target.value]) continue;
          normal[arc.target.value] = 1; pending.push_back(arc.target);
        }
      }
    }
    // Code only the catch entry reaches: walk non-exceptional arcs from the
    // handler start, never entering normally reachable code (the join). The
    // envelope ends after the last instruction reached. An outlined part
    // can leave live instructions within that envelope in a different scope.
    // A try that starts inside the handler's own code is nested in it, so its
    // catch (reached only by an exceptional arc) belongs to the handler too.
    struct HandlerParts { std::size_t first = 0, count = 0; };
    std::vector<HandlerParts> handler_parts;
    std::vector<InstructionRange> handler_runs;
    std::vector<std::uint32_t> live;
    const auto index_live = [&] {
      if (!live.empty()) return;
      live.reserve(count + 1); live.resize(count + 1);
      for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
        if (reachable[i]) live[flow.nodes[i].instruction.value + 1] = 1;
      }
      for (std::size_t i = 1; i <= count; ++i) { live[i] += live[i - 1]; }
    };
    std::vector<std::uint32_t> mark, own;
    std::vector<EncodedRegion> nested;
    std::vector<InstructionId> enclosing_end;
    std::uint32_t generation = 0;
    if (inferred) {
      mark.reserve(flow.nodes.size()); mark.resize(flow.nodes.size());
      own.reserve(flow.nodes.size()); own.resize(flow.nodes.size());
      nested.reserve(body.tries.size());
      enclosing_end.reserve(body.tries.size());
      enclosing_end.resize(body.tries.size(), {static_cast<std::uint32_t>(count)});
      for (std::uint32_t r = 0; r < result.regions.size(); ++r) {
        const auto& region = result.regions[r];
        nested.push_back({{r}, region.body, region.handler.begin});
      }
      const auto begin = [](const EncodedRegion& region) { return region.body.begin; };
      std::ranges::sort(nested, [&](const auto& a, const auto& b) {
        return std::pair{begin(a), a.handler} < std::pair{begin(b), b.handler};
      });
      // Normal completion can cross either the enclosing protection end
      // or its handler entry when the inner catch starts in the gap. A
      // continuation beyond that catch can be reachable only on failure.
      // Bound the initial extent by both boundaries. Private bridges and
      // exception dispatch still require the independent checks below.
      // Sweep starts once and query the nearest enclosing end by position;
      // simultaneous starts are all visible, regardless of try-table order.
      std::pmr::memory_resource& scratch = *std::pmr::new_delete_resource();
      std::pmr::set<InstructionId> ends(&scratch);
      auto add = nested.begin();
      for (const auto& region : nested) {
        while (add != nested.end() && begin(*add) <= begin(region)) {
          ends.insert(add->body.end);
          ends.insert(add->handler);
          ++add;
        }
        if (const auto end = ends.upper_bound(region.handler); end != ends.end())
          enclosing_end[region.id.value] = *end;
      }
    }
    // Normal completions from the protected body include the normal successors
    // of catches that dispatch INSIDE it. This matters even if the method's
    // ordinary entry never reaches that continuation without an exception.
    const auto nested_in = [&](InstructionId entry) {
      return std::ranges::lower_bound(nested, entry, {},
          [](const auto& region) { return region.body.begin; });
    };
    std::vector<std::uint32_t> ordered;
    const auto inert = [&](InstructionId first, InstructionId end) {
      // Both inferred reentries and lexical nesting use the same effect query.
      // Build it only when a protected boundary cuts a nested handler's tail.
      if (ordered.empty()) {
        ordered.reserve(count + 1);
        ordered.resize(count + 1);
        for (std::size_t i = 0; i < count; ++i) {
          const auto& effects = flow.instructions[i].effects;
          ordered[i + 1] = ordered[i] + (effects.normal != LanguageEffect::kNone ||
              effects.before_throw != LanguageEffect::kNone ||
              effects.exceptional != ExceptionalCompletion::kImpossible);
        }
      }
      return ordered[first.value] == ordered[end.value];
    };
    const auto handler_extent = [&](TryId region, InstructionId begin, InstructionRange protect) -> std::uint32_t {
      ++generation;
      pending.clear();
      const auto start = before_of[begin.value];
      if (!start || normal[start->value] || arrivals[begin.value].reachable != 0)
        return begin.value;  // Empty catch at the join.
      const auto complete = [&](ExceptionNodeId target) {
        if (normal[target.value] || own[target.value] == generation) return;
        own[target.value] = generation; pending.push_back(target);
      };
      if (const auto entry = before_of[protect.begin.value]) complete(*entry);
      for (auto at = nested_in(protect.begin); at != nested.end() && at->body.begin < protect.end; ++at) {
        if (at->handler >= protect.end || !live_regions[at->id.value]) continue;
        if (const auto entry = before_of[at->handler.value]) complete(*entry);
      }
      for (std::size_t head = 0; head < pending.size(); ++head) {
        const auto& node = flow.nodes[pending[head].value];
        for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
          if (arc.kind != ExceptionArcKind::kException && arc.target.value < own.size()) complete(arc.target);
        }
      }
      if (own[start->value] == generation) return begin.value;

      auto end = begin.value;
      auto required_end = begin.value;
      std::size_t members = 0;
      const auto walk = [&](bool cut) {
        pending.clear();
        end = required_end = begin.value;
        members = 0;
        const auto eligible = [&](ExceptionNodeId target) {
          // A normal back edge before the encoded catch entry leaves the
          // handler. Counting it as a private path can hide a shared arrival
          // from an enclosing loop's next iteration.
          return target.value < mark.size() && flow.nodes[target.value].instruction >= begin &&
              !normal[target.value] && own[target.value] != generation &&
              (!cut || mark[target.value] == generation);
        };
        const auto visit = [&](ExceptionNodeId target) {
          if (!eligible(target)) return;
          auto& stamp = cut ? own[target.value] : mark[target.value];
          if (stamp == generation) return;
          stamp = generation;
          pending.push_back(target);
        };
        visit(*start);
        for (std::size_t head = 0; head < pending.size(); ++head) {
          const auto at = pending[head];
          const auto& node = flow.nodes[at.value];
          end = std::max(end, node.instruction.value + 1);
          if (node.phase == ExceptionPhase::kBefore) {
            ++members;
            if (!IsHandlerTransport(flow.instructions[node.instruction.value]))
              required_end = std::max(required_end, node.instruction.value + 1);
            if (!cut && reachable[at.value] && node.exception && node.exception->target) {
              const auto target = result.regions[node.exception->target->region.value].handler.begin;
              if (const auto entry = before_of[target.value]; entry && eligible(*entry))
                ++arrivals[target.value].exceptional_inside;
            }
            for (auto nested_try = nested_in(node.instruction);
                 nested_try != nested.end() && nested_try->body.begin == node.instruction; ++nested_try) {
              if (const auto entry = before_of[nested_try->handler.value]) visit(*entry);
            }
          }
          for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
            if (arc.kind == ExceptionArcKind::kException) continue;
            if (!cut && node.phase == ExceptionPhase::kCommit && reachable[at.value] && eligible(arc.target))
              ++arrivals[flow.nodes[arc.target.value].instruction.value].inside;
            visit(arc.target);
            // An outlined handler latch can follow a live sibling arm. A
            // private backedge must remain in the handler, even when the
            // latch only transports values. The run census preserves gaps.
            if (node.phase == ExceptionPhase::kCommit && reachable[at.value] &&
                flow.nodes[arc.target.value].instruction < node.instruction &&
                mark[arc.target.value] == generation && (!cut || own[arc.target.value] == generation))
              required_end = std::max(required_end, node.instruction.value + 1);
          }
        }
      };
      walk(/*cut=*/false);

      // A continuation can have a normal arrival from this handler and an
      // exceptional arrival at the same instruction from another scope.
      // Compare both kinds of incoming edges with the tentative closure.
      // The handler's own entry receives its bound exception by definition.
      // Replay the remaining private paths and validate exact dispatch below.
      bool cut = false;
      for (const auto node : pending) {
        const auto& site = flow.nodes[node.value];
        if (site.phase != ExceptionPhase::kBefore) continue;
        auto& arrival = arrivals[site.instruction.value];
        if (arrival.reachable > arrival.inside ||
            (node != *start && arrival.exceptional > arrival.exceptional_inside)) {
          mark[node.value] = 0;
          cut = true;
        }
        arrival.inside = arrival.exceptional_inside = 0;
      }
      if (cut) walk(/*cut=*/true);
      // Outlined copies can be interleaved with other arms' code. Keep all
      // reached effects and the contiguous forwarding suffix in this scope.
      // Later pure transfers stay on their original CFG edges. The topology
      // proof assigns their lexical owner and the SSA proof checks their uses.
      // Charge only marked instructions plus the first gap.
      while (required_end < end) {
        const auto next = before_of[required_end];
        if (!next || mark[next->value] != generation || (cut && own[next->value] != generation)) break;
        ++required_end;
      }
      const auto limit = enclosing_end[region.value].value;
      auto finish = std::min(required_end, limit);
      if (required_end > limit) {
        // An exclusively handler-owned path can leave the encoded protection
        // and return to the handler, or enter a nested catch on the far side
        // of that boundary. Retain private inert code needed by either path.
        // The layout still replays exact dispatch and all live normal entries.
        auto bridge_end = limit;
        for (const auto id : pending) {
          const auto& source = flow.nodes[id.value];
          if (!reachable[id.value]) continue;
          if (source.phase == ExceptionPhase::kBefore && source.exception && source.exception->target) {
            const auto nested_id = source.exception->target->region;
            const auto& child = result.regions[nested_id.value];
            const auto entry = before_of[child.handler.begin.value];
            if (begin <= child.body.begin && child.handler.begin.value >= limit &&
                child.handler.end.value <= required_end && entry && mark[entry->value] == generation &&
                (!cut || own[entry->value] == generation) && inert({limit}, child.handler.end))
              bridge_end = std::max(bridge_end, child.handler.end.value);
          }
          if (source.phase != ExceptionPhase::kCommit ||
              source.instruction.value < limit || source.instruction.value >= required_end) continue;
          for (const auto& arc : std::span(source.successors).first(source.successor_count)) {
            const auto target = arc.target.value;
            if (arc.kind == ExceptionArcKind::kException || mark[target] != generation ||
                (cut && own[target] != generation)) continue;
            if (flow.nodes[target].instruction < InstructionId{limit})
              bridge_end = std::max(bridge_end, source.instruction.value + 1);
          }
        }
        if (limit < bridge_end && inert({limit}, {bridge_end})) finish = bridge_end;
      }
      if (finish == begin.value || (finish == end && members == finish - begin.value)) return finish;
      // Only a live instruction outside the handler's actual closure makes
      // a hole. Keep the ordinary dense layout when the gaps are dead code.
      index_live();
      std::erase_if(pending, [&](ExceptionNodeId id) {
        const auto& site = flow.nodes[id.value];
        return !reachable[id.value] || site.phase != ExceptionPhase::kBefore ||
            site.instruction.value >= finish;
      });
      if (pending.empty() || pending.size() == live[finish] - live[begin.value]) return finish;
      std::sort(pending.begin(), pending.end(), [&](auto a, auto b) {
        return flow.nodes[a.value].instruction < flow.nodes[b.value].instruction;
      });
      if (handler_parts.empty()) {
        handler_parts.reserve(result.regions.size());
        handler_parts.resize(result.regions.size());
      }
      const auto first = handler_runs.size();
      auto run_begin = begin;
      auto until = begin;
      for (const auto id : pending) {
        const auto site = flow.nodes[id.value].instruction;
        if (live[site.value] != live[until.value]) {
          if (run_begin < until) handler_runs.push_back({run_begin, until});
          run_begin = site;
        }
        until = {site.value + 1};
      }
      if (live[until.value] == live[finish]) until = {finish};
      handler_runs.push_back({run_begin, until});
      handler_parts[region.value] = {first, handler_runs.size() - first};
      return finish;
    };
    // A try in a handler starts after the owning try's protected entry.
    // Infer its private catch first so an enclosing extent can retain exactly
    // the nested catch it reaches, stopping before any later ordered code.
    for (const auto& encoded : nested | std::views::reverse) {
      auto& candidate = result.regions[encoded.id.value];
      if (!body.handlers[candidate.handler_id.value].length) {
        // A handler whose start is itself the normal join is an empty catch
        // block ([b, b)): the pending exception is discarded and execution
        // continues at the join, exactly like a catch that falls through.
        // Bounded by O(R*I) when inferred handlers nest (O(n^2) ceiling).
        candidate.handler.end = {handler_extent(encoded.id, candidate.handler.begin, candidate.body)};
      }
    }
    // An encoded try may end before a backedge. Include the transfer
    // corridor only when it preserves dispatch and returns to the protected
    // interior. Replay normal entries below, including entries to the gap.
    // Index copy runs lazily so overlapping regions never rescan long runs.
    std::vector<std::uint32_t> transfer_end;
    const auto next_control = [&](std::uint32_t at) {
      const auto transport = [&](std::uint32_t i) {
        const auto& instruction = flow.instructions[i];
        return !std::holds_alternative<JumpOperation>(instruction.operation) &&
            IsHandlerTransport(instruction);
      };
      if (!transport(at)) return at;
      if (transfer_end.empty()) {
        transfer_end.resize(count + 1);
        transfer_end[count] = static_cast<std::uint32_t>(count);
        for (auto i = static_cast<std::uint32_t>(count); i-- > 0;)
          transfer_end[i] = transport(i) ? transfer_end[i + 1] : i;
      }
      return transfer_end[at];
    };
    for (auto& candidate : result.regions) {
      while (candidate.body.begin < candidate.body.end &&
             candidate.body.end < candidate.handler.begin) {
        const auto at = next_control(candidate.body.end.value);
        if (at >= candidate.handler.begin.value) break;
        const auto& instruction = flow.instructions[at];
        const auto* jump = std::get_if<JumpOperation>(&instruction.operation);
        if (!jump || !IsHandlerTransport(instruction)) break;
        const auto target = boundary(jump->target.value);
        if (!(candidate.body.begin < target && target < candidate.body.end)) break;
        candidate.body.end = {at + 1};
      }
    }
    std::vector<std::uint32_t>().swap(transfer_end);
    // Recompute from the immutable original exception flow, not from a missing
    // CatchBinding or edited ValueProgram. Dispatch targets already implement
    // the pinned first matching file-order try (BuildExceptionFlow contract).
    // Prefix sums make nested protected/handler range queries O(1), not O(I*R).
    std::vector<std::uint32_t> nonthrowing, throwing;
    std::vector<InstructionId> selected_end;
    const bool live_indexed = !live.empty();
    if (!live_indexed) { live.reserve(count + 1); live.resize(count + 1); }
    nonthrowing.reserve(count + 1); nonthrowing.resize(count + 1);
    throwing.reserve(count + 1); throwing.resize(count + 1);
    selected_end.reserve(body.tries.size()); selected_end.resize(body.tries.size());
    for (std::size_t n = 0; n < flow.nodes.size(); ++n) {
      const auto& node = flow.nodes[n];
      if (node.instruction.value >= count) return fail(Error::kInvalidFlow);
      if (!reachable[n]) continue;
      const auto i = node.instruction.value;
      if (!live_indexed) live[i + 1] = 1;
      if (node.phase != ExceptionPhase::kBefore) continue;
      if (!node.exception) {
        if (flow.instructions[i].effects.exceptional != ExceptionalCompletion::kImpossible)
          return fail(Error::kInvalidFlow);
        nonthrowing[i + 1] = 1;
      }
      else {
        throwing[i + 1] = 1;
        if (const auto target = node.exception->target) {
          if (target->region.value >= result.regions.size()) return fail(Error::kInvalidFlow);
          const auto& region = result.regions[target->region.value];
          if (!Contains(region.body, i) || target->handler != region.handler_id ||
              target->handler_pc != body.instructions[region.handler.begin.value].offset)
            return fail(Error::kInvalidFlow);
          auto& end = selected_end[target->region.value];
          end = std::max(end, InstructionId{i + 1});
        }
      }
    }
    for (std::size_t i = 1; i <= count; ++i) {
      if (!live_indexed) live[i] += live[i-1];
      nonthrowing[i] += nonthrowing[i-1]; throwing[i] += throwing[i-1];
    }
    const auto mark_inactive = [&](TryId id, std::optional<TryId> shared = {}) {
      auto& region = result.regions[id.value];
      const auto first = region.body.begin.value, last = region.body.end.value;
      const auto pure = nonthrowing[last] - nonthrowing[first];
      const auto other = throwing[last] - throwing[first];
      if (pure + other > last - first) throw fail(Error::kInvalidFlow);
      region.inactive = InactiveExceptionRegion{id, region.body, region.handler,
          pure, other, last - first - pure - other, shared};
    };
    bool shared_entry_possible = false;
    std::size_t active = 0;
    for (std::uint32_t r = 0; r < result.regions.size(); ++r) {
      const auto& region = result.regions[r];
      if (!selected_end[r].value) {
        if (live[region.handler.end.value] == live[region.handler.begin.value]) {
          mark_inactive({r});
          continue;
        }
        shared_entry_possible = true;
      }
      if (selected_end[r].value && region.body.begin == region.body.end)
        return fail(Error::kHandlerShape, abc::CodeOffset{}, TryId{r});
      order[active++] = {r};
    }
    order.resize(active);
    if (shared_entry_possible) {
      // One VM Catch phase can serve multiple encoded rows. Reuse the order
      // buffer to find a unique live owner without changing any raw edge or
      // inferring ownership from matching handler offsets alone.
      const auto entry = [&](TryId id) { return result.regions[id.value].handler.begin; };
      std::ranges::sort(order, [&](TryId a, TryId b) { return entry(a) < entry(b); });
      active = 0;
      for (std::size_t first = 0; first < order.size();) {
        const auto start = entry(order[first]);
        auto end = first;
        std::optional<TryId> owner;
        bool unique = true;
        for (; end < order.size() && entry(order[end]) == start; ++end) {
          const auto id = order[end];
          if (!selected_end[id.value].value) continue;
          unique &= !owner.has_value();
          owner = id;
        }
        for (auto i = first; i < end; ++i) {
          const auto id = order[i];
          if (owner && unique && !selected_end[id.value].value) {
            mark_inactive(id, owner);
            continue;
          }
          const auto& region = result.regions[id.value];
          if (region.body.begin == region.body.end) return fail(Error::kHandlerShape, abc::CodeOffset{}, id);
          order[active++] = id;
        }
        first = end;
      }
      order.resize(active);
    }
    std::sort(order.begin(), order.end(), [&](TryId a, TryId b) {
      const auto& left = result.regions[a.value];
      const auto& right = result.regions[b.value];
      return left.body.begin != right.body.begin ? left.body.begin < right.body.begin
                                                 : left.handler.end > right.handler.end;
    });
    const auto range = [&](CatchScope scope) {
      const auto& region = result.regions[scope.region.value];
      return scope.part == CatchPart::kProtected ? region.body : region.handler;
    };
    const auto parts = [&](TryId region) -> std::span<const InstructionRange> {
      if (handler_parts.empty()) return {};
      const auto row = handler_parts[region.value];
      return std::span(handler_runs).subspan(row.first, row.count);
    };
    const auto covers = [&](CatchScope scope, InstructionRange child) {
      const auto enclosing = range(scope);
      if (child.begin < enclosing.begin || child.end > enclosing.end) return false;
      if (scope.part == CatchPart::kProtected || child.begin == child.end) return true;
      const auto runs = parts(scope.region);
      if (runs.empty()) return true;
      const auto next = std::upper_bound(runs.begin(), runs.end(), child.begin,
          [&](auto begin, const auto& run) { return begin < run.begin; });
      return next != runs.begin() && child.end <= std::prev(next)->end;
    };
    const auto contains = [&](CatchScope scope, std::size_t instruction) {
      if (handler_parts.empty()) return Contains(range(scope), instruction);
      return covers(scope, {{static_cast<std::uint32_t>(instruction)},
                            {static_cast<std::uint32_t>(instruction + 1)}});
    };
    // A shadowed dispatch tail can still belong to the enclosing loop.
    // Shortening must not turn a live backedge into entry at an interior
    // instruction. Sweep candidate cuts in body order, retaining targets
    // until their last incoming source has passed. Each target is pushed
    // and popped at most once, even for nested candidate ranges.
    std::vector<InstructionId> last_source, active_targets;
    std::uint32_t next_target = 0;
    const auto reenters = [&](InstructionId begin, InstructionId cut) {
      if (last_source.empty()) {
        last_source.resize(count);
        for (const auto& node : flow.nodes) {
          if (node.phase != ExceptionPhase::kCommit || !reachable[&node - flow.nodes.data()]) continue;
          for (std::size_t e = 0; e < node.successor_count; ++e) {
            const auto target = flow.nodes[node.successors[e].target.value].instruction;
            last_source[target.value] = std::max(last_source[target.value], node.instruction);
          }
        }
      }
      for (; next_target < cut.value; ++next_target)
        if (last_source[next_target] >= cut) active_targets.push_back({next_target});
      while (!active_targets.empty() && last_source[active_targets.back().value] < cut)
        active_targets.pop_back();
      return !active_targets.empty() && active_targets.back() > begin;
    };
    bool separated_protection = false;
    for (const auto id : order) {
      auto& region = result.regions[id.value];
      // A live latch immediately before a cleanup handler can return to
      // the protected interior across effects dispatched to the outer try.
      // This is only a proposal. Replay dispatch below and require protocol
      // ownership to prove that the whole inner handler forwards to it.
      if (layout == CatchRegionLayout::kProposeForwarding && region.body.begin < region.body.end &&
          region.body.end < region.handler.begin) {
        const auto latch = region.handler.begin.value - 1;
        const auto& instruction = flow.instructions[latch];
        const auto* jump = std::get_if<JumpOperation>(&instruction.operation);
        if (jump && live[latch] != live[latch + 1] && IsHandlerTransport(instruction) &&
            body.instructions[region.body.begin.value].offset < jump->target &&
            jump->target < body.instructions[region.body.end.value].offset) {
          region.forwarding_tail = region.body.end;
          region.body.end = region.handler.begin;
          result.requires_forwarding = true;
        }
      }
      while (!stack.empty() && result.regions[stack.back().value].handler.end <= region.body.begin) {
        stack.pop_back();
      }
      // A region wholly between an open region's protected body and its later
      // handler (e.g. a normal-completion close after the protected elements)
      // is not nested in it; its parent is further down. Keep the skipped
      // regions open: later regions may still nest in their handlers.
      auto top = stack.size();
      while (top != 0) {
        const auto open_id = stack[top - 1];
        auto& open = result.regions[open_id.value];
        if (region.body.begin >= open.handler.begin && !parts(open_id).empty() &&
            !contains({open_id, CatchPart::kHandler}, region.body.begin.value)) {
          --top; continue;
        }
        // A higher-priority sibling can shadow the rest of an encoded
        // protected range. Its catch may lie physically before the first
        // handler even though both catches belong to the surrounding scope.
        // Shorten only a tail that never dispatches to the encoded owner.
        // Sweep actual arms and replay original entries/dispatch before
        // publishing; handler envelopes alone no longer identify ownership.
        if (open.body.begin < region.body.begin && region.body.begin < open.body.end &&
            open.body.end < region.handler.end && region.handler.end <= open.handler.begin &&
            selected_end[open_id.value] <= region.body.begin &&
            !(region.body.end <= open.body.end && inert(open.body.end, region.handler.end)) &&
            !reenters(open.body.begin, region.body.begin)) {
          open.body.end = region.body.begin;
          separated_protection = true;
        }
        if (region.body.begin < open.body.end || region.handler.end > open.handler.begin) break;
        --top;
      }
      if (top != 0) {
        const auto parent_id = stack[top - 1];
        auto& parent = result.regions[parent_id.value];
        CatchScope scope{parent_id, CatchPart::kProtected};
        if (region.body.begin >= parent.handler.begin) scope.part = CatchPart::kHandler;
        // The exception table ends protection where dispatch stops mattering.
        // A nested catch can still own an inert outgoing tail in this gap
        // (including an exit to a loop header outside the protected range).
        // Admit it inside the containing scope and replay all normal entries
        // and exception dispatch below. The parent's full extent is unchanged.
        if (scope.part == CatchPart::kProtected && region.handler.end > parent.body.end &&
            region.handler.end <= parent.handler.begin) {
          if (region.body.end <= parent.body.end && inert(parent.body.end, region.handler.end)) {
            parent.body.end = region.handler.end;
          } else if (layout == CatchRegionLayout::kProposeForwarding) {
            // The inner scope crosses a raw protection boundary. Keep all
            // original dispatch and use the enlarged extent only as a layout
            // proposal. A later owner must prove this handler is erased.
            if (!parent.forwarding_tail) parent.forwarding_tail = parent.body.end;
            parent.body.end = region.handler.end;
            result.requires_forwarding = true;
          }
        }
        const auto enclosing = range(scope);
        if (region.body.begin < enclosing.begin || region.handler.end > enclosing.end)
          return fail(Error::kCrossingScopes, body.instructions[region.body.begin.value].offset, id, scope);
        if (scope.part == CatchPart::kHandler && !parts(parent_id).empty()) {
          const auto child_parts = parts(id);
          if (!covers(scope, region.body) || (child_parts.empty() ? !covers(scope, region.handler) :
              !std::all_of(child_parts.begin(), child_parts.end(), [&](const auto& run) {
                return covers(scope, run);
              }))) return fail(Error::kCrossingScopes, body.instructions[region.body.begin.value].offset, id, scope);
        }
        region.parent = scope;
        region.outer_dispatch = scope.part == CatchPart::kProtected
            ? std::optional<TryId>{parent_id} : parent.outer_dispatch;
      }
      stack.push_back(id);
    }
    // Several nested protected scopes may begin at the same instruction. A
    // normal edge can enter all of them at once, but never a handler scope.
    // Outer-first memoization avoids walking a deep parent chain per CFG edge.
    for (const auto id : order) {
      const auto& region = result.regions[id.value];
      entry_parents[id.value] = region.parent;
      if (region.parent && region.parent->part == CatchPart::kProtected &&
          result.regions[region.parent->region.value].body.begin == region.body.begin)
        entry_parents[id.value] = entry_parents[region.parent->region.value];
    }
    if (!handler_parts.empty() || separated_protection) {
      // Outlined handlers and separated protection can interleave physical
      // envelopes. The same per-site scope table feeds every consumer.
      struct ScopeRun { InstructionRange range; CatchScope scope; std::size_t precedence; };
      std::vector<ScopeRun> runs;
      if (order.size() > (std::numeric_limits<std::size_t>::max() - handler_runs.size()) / 2)
        return fail(Error::kResourceLimit);
      runs.reserve(order.size() * 2 + handler_runs.size());
      for (const auto id : order) {
        const auto& region = result.regions[id.value];
        runs.push_back({region.body, {id, CatchPart::kProtected}, runs.size()});
        const auto handler = parts(id);
        if (handler.empty()) {
          if (region.handler.begin < region.handler.end)
            runs.push_back({region.handler, {id, CatchPart::kHandler}, runs.size()});
        } else for (const auto run : handler) {
          runs.push_back({run, {id, CatchPart::kHandler}, runs.size()});
        }
      }
      std::sort(runs.begin(), runs.end(), [&](const auto& a, const auto& b) {
        return std::pair{a.range.begin, a.precedence} < std::pair{b.range.begin, b.precedence};
      });
      std::vector<std::size_t> active_runs;
      active_runs.reserve(order.size());
      std::size_t next = 0;
      for (std::size_t i = 0; i < count; ++i) {
        if (flow.instructions[i].pc != body.instructions[i].offset)
          return fail(Error::kInvalidFlow, body.instructions[i].offset);
        while (!active_runs.empty() && runs[active_runs.back()].range.end.value <= i) {
          active_runs.pop_back();
        }
        while (next < runs.size() && runs[next].range.begin.value == i) {
          const auto& run = runs[next];
          const auto parent = result.regions[run.scope.region.value].parent;
          const auto* outer = active_runs.empty() ? nullptr : &runs[active_runs.back()];
          if (parent ? (!outer || parent->region != outer->scope.region || parent->part != outer->scope.part ||
                        run.range.end > outer->range.end) : outer != nullptr)
            return fail(Error::kCrossingScopes, body.instructions[i].offset, run.scope.region,
                outer ? std::optional{outer->scope} : parent);
          active_runs.push_back(next++);
        }
        if (!active_runs.empty()) result.scopes[i] = runs[active_runs.back()].scope;
      }
    } else {
      stack.clear();
      std::size_t next = 0;
      for (std::size_t i = 0; i < count; ++i) {
        if (flow.instructions[i].pc != body.instructions[i].offset)
          return fail(Error::kInvalidFlow, body.instructions[i].offset);
        while (!stack.empty() && result.regions[stack.back().value].handler.end.value <= i) {
          stack.pop_back();
        }
        while (next < order.size() && result.regions[order[next].value].body.begin.value == i) {
          stack.push_back(order[next++]);
        }
        if (stack.empty()) continue;
        const auto id = stack.back();
        const auto& region = result.regions[id.value];
        if (Contains(region.body, i)) result.scopes[i] = CatchScope{id, CatchPart::kProtected};
        else if (Contains(region.handler, i)) result.scopes[i] = CatchScope{id, CatchPart::kHandler};
        else result.scopes[i] = region.parent;
      }
    }
    // Collect the earliest required cut per region before changing ownership.
    // Recheck every original arc once if any protected boundary moved.
    std::vector<std::optional<InstructionId>> cuts;
    // A loop latch can also target a copy run embedded between live
    // protected blocks. Index by the terminating jump so overlapping entries
    // into the same run cost one sweep and keep every instruction in place.
    std::vector<std::optional<InstructionId>> reentries;
    for (bool replay = false;; replay = true) {
      for (const auto& node : flow.nodes) {
        const auto source = node.instruction.value;
        if (source >= count || node.successor_count > node.successors.size())
          return fail(Error::kInvalidFlow);
        // Layout/provenance remains complete. Only executable arcs impose
        // lexical entry and dispatch obligations; dead predecessors do not.
        if (!reachable[&node - flow.nodes.data()]) continue;
        const auto pc = body.instructions[source].offset;
        if (node.phase == ExceptionPhase::kBefore && node.exception) {
          std::optional<TryId> selected;
          if (const auto scope = result.scopes[source])
            selected = scope->part == CatchPart::kProtected
                ? std::optional<TryId>{scope->region}
                : result.regions[scope->region.value].outer_dispatch;
          const auto& actual = node.exception->target;
          if (selected.has_value() != actual.has_value()) return fail(Error::kDispatchMismatch, pc, selected);
          if (selected && actual->region != *selected) {
            const auto& owner = result.regions[selected->value];
            if (!owner.forwarding_tail || source < owner.forwarding_tail->value ||
                source >= owner.body.end.value || owner.outer_dispatch != actual->region)
              return fail(Error::kDispatchMismatch, pc, selected);
            // Every actual handler ID and PC was validated against its raw
            // protection earlier. Still check this instruction's normal arcs.
          } else if (selected && (actual->handler != result.regions[selected->value].handler_id ||
              actual->handler_pc != body.instructions[
                  result.regions[selected->value].handler.begin.value].offset)) {
            return fail(Error::kDispatchMismatch, pc, selected);
          }
        }
        for (std::size_t e = 0; e < node.successor_count; ++e) {
          const auto& arc = node.successors[e];
          if (arc.target.value >= flow.nodes.size()) return fail(Error::kInvalidFlow, pc);
          const auto target = flow.nodes[arc.target.value].instruction.value;
          if (target >= count) return fail(Error::kInvalidFlow, pc);
          if (node.phase != ExceptionPhase::kCommit) continue;
          if (flow.nodes[arc.target.value].phase != ExceptionPhase::kBefore ||
              arc.kind == ExceptionArcKind::kException) return fail(Error::kInvalidFlow, pc);
          const auto scope = result.scopes[target];
          if (!scope || contains(*scope, source)) continue;
          const auto& region = result.regions[scope->region.value];
          const auto entry_parent = entry_parents[scope->region.value];
          if (scope->part == CatchPart::kProtected && target == region.body.begin.value &&
              (!entry_parent || contains(*entry_parent, source))) continue;
          // An external normal predecessor can enter a physical trailer
          // that only transports values back to the protected entry. Its
          // instructions still execute, but need no exception dispatch.
          if (replay || scope->part != CatchPart::kProtected || region.forwarding_tail ||
              target <= region.body.begin.value)
            return fail(Error::kNormalEntry, pc, scope->region, result.scopes[source]);
          if (!inert({target}, region.body.end)) {
            const auto at = next_control(target);
            const auto* jump = at < region.body.end.value
                ? std::get_if<JumpOperation>(&flow.instructions[at].operation) : nullptr;
            if (!jump || !IsHandlerTransport(flow.instructions[at]) ||
                jump->target != body.instructions[region.body.begin.value].offset)
              return fail(Error::kNormalEntry, pc, scope->region, result.scopes[source]);
            if (reentries.empty()) reentries.resize(count);
            auto& first = reentries[at];
            if (!first || target < first->value) first = InstructionId{target};
            continue;
          }
          if (cuts.empty()) cuts.resize(result.regions.size());
          auto& cut = cuts[scope->region.value];
          if (!cut || target < cut->value) cut = InstructionId{target};
        }
      }
      if (replay || (cuts.empty() && reentries.empty())) break;
      // The encoded protection still spans the run. Only its lexical owner
      // changes. Never detach a child scope or bypass exception dispatch.
      for (std::size_t end = 0; end < reentries.size(); ++end) {
        if (!reentries[end]) continue;
        const auto first = reentries[end]->value;
        const auto scope = *result.scopes[first];
        const auto parent = result.regions[scope.region.value].parent;
        for (auto i = first; i <= end; ++i) {
          if (result.scopes[i] != scope)
            return fail(Error::kNormalEntry, body.instructions[i].offset, scope.region, result.scopes[i]);
          result.scopes[i] = parent;
        }
      }
      if (cuts.empty()) continue;
      for (const auto id : order) {
        const auto cut = cuts[id.value];
        if (!cut) continue;
        auto& region = result.regions[id.value];
        // Only a directly owned suffix can move. A nested handler or
        // protected child would require a new parent/dispatch proof.
        for (auto i = cut->value; i < region.body.end.value; ++i) {
          if (result.scopes[i] != CatchScope{id, CatchPart::kProtected})
            return fail(Error::kNormalEntry, body.instructions[i].offset, id, result.scopes[i]);
          result.scopes[i] = region.parent;
        }
        region.body.end = *cut;
      }
    }
    return result;
  } catch (const CatchRegionFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return fail(Error::kResourceLimit);
  } catch (const std::length_error&) { return fail(Error::kResourceLimit); }
}
}  // namespace abcd::analysis
