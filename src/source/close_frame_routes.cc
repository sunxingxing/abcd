// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "close_frame_routes.h"

#include <algorithm>
#include <stdexcept>

#include "close_completion.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = EnvironmentFrameError;
using Position = EnvironmentFrameRoutePosition;

struct PortRole {
  std::size_t close;
  PendingCompletionKind pending;
  CloseOutcomeKind outcome;
  CloseOutcomeGap gap;
  bool exceptional;
  auto operator<=>(const PortRole&) const = default;
};
struct Port {
  ExceptionNodeId target;
  PortRole role;
  auto operator<=>(const Port&) const = default;
};
struct PortRange {
  std::size_t begin = 0;
  std::size_t count = 0;
  std::optional<std::uint32_t> entry, end;
};
class CloseCuts {
 public:
  CloseCuts(const ExceptionFlow& flow, RawEventArena& arena)
      : flow_(flow), arena_(arena), ports_(arena.Resource()), ranges_(arena.Resource()), exits_(arena.Resource()) {
    arena_.Step(flow.nodes.size());
    ranges_.resize(flow.nodes.size());
  }

  ExceptionNodeId Include(const CloseCompletionRegion& region, std::uint32_t pair) {
    if (!region.boundary || !region.outcomes ||
        region.boundary->entry_coverage != CloseProofState::kVerified ||
        region.boundary->port_coverage != CloseProofState::kVerified) throw Error::kInput;
    std::optional<ExceptionNodeId> read;
    for (const auto& member : region.members) {
      arena_.Step();
      const auto& node = Node(member.node);
      if (member.role != CloseMemberRole::kReturnRead || node.phase != ExceptionPhase::kBefore) continue;
      if (read) throw Error::kInput;
      read = member.node;
    }
    if (!read) throw Error::kInput;
    for (const auto& port : region.boundary->ports) {
      arena_.Step();
      if (const auto* edge = std::get_if<CompletionEdge>(&port.exit)) {
        const auto& node = Node(edge->source);
        if (edge->successor >= node.successor_count) throw Error::kInput;
        const auto& arc = node.successors[edge->successor];
        Node(arc.target);
        ports_.push_back({arc.target, {pair, port.pending.kind, port.outcome.kind, port.outcome.gap,
            arc.kind == ExceptionArcKind::kException}});
      } else {
        // The physical return/caller event will itself be matched by the
        // route solver. Stopping before it would lose its payload obligation.
        Node(std::get<CompletionCallerExit>(port.exit).source);
      }
    }
    return *read;
  }

  ExceptionNodeId Activation(const CloseCompletionRegion& region, const CloseCompletionEntry& entry) const {
    if (entry.read != region.read || entry.protocol != region.protocol) throw Error::kInput;
    const auto& node = Node(entry.source.source);
    if (entry.source.successor >= node.successor_count) throw Error::kInput;
    const auto target = node.successors[entry.source.successor].target;
    Node(target);
    return target;
  }

  void IndexPorts() {
    std::sort(ports_.begin(), ports_.end(), [&](const auto& a, const auto& b) {
      arena_.Step(); return a < b;
    });
    ports_.erase(std::unique(ports_.begin(), ports_.end(), [&](const auto& a, const auto& b) {
      arena_.Step(); return a == b;
    }), ports_.end());
    for (std::size_t p = 0; p < ports_.size(); ++p) {
      arena_.Step();
      auto& range = ranges_[ports_[p].target.value];
      if (range.count++ != 0) continue;
      range.begin = p;
      exits_.push_back(ports_[p].target);
    }
  }

  void RequireExit(analysis::ExceptionNodeId id) const {
    Node(id);
    if (!ranges_[id.value].count) throw Error::kInput;
  }
  PortRange& At(analysis::ExceptionNodeId id) {
    Node(id);
    return ranges_[id.value];
  }
  PortRange& End(analysis::ExceptionNodeId id) {
    auto& range = At(id);
    if (!range.count && !range.end) exits_.push_back(id);
    return range;
  }
  void CollectExits() {
    std::erase_if(exits_, [&](ExceptionNodeId id) {
      arena_.Step();
      // When two selected intervals touch, compare through their common
      // boundary. Its role still participates in the event match.
      return ranges_[id.value].entry.has_value();
    });
  }

  std::span<const ExceptionNodeId> Exits() const { return exits_; }
  std::size_t PortCount() const { return ports_.size(); }
  std::span<const Port> Ports(ExceptionNodeId node) const {
    const auto& range = ranges_[node.value];
    return std::span(ports_).subspan(range.begin, range.count);
  }
  const PortRange& Range(ExceptionNodeId node) const { return ranges_[node.value]; }

 private:
  const ExceptionNode& Node(ExceptionNodeId id) const {
    if (id.value >= flow_.nodes.size()) throw Error::kInput;
    const auto& node = flow_.nodes[id.value];
    if (node.instruction.value >= flow_.instructions.size() || node.successor_count > node.successors.size())
      throw Error::kInput;
    return node;
  }
  const ExceptionFlow& flow_;
  RawEventArena& arena_;
  std::pmr::vector<Port> ports_;
  std::pmr::vector<PortRange> ranges_;
  std::pmr::vector<ExceptionNodeId> exits_;
};
}  // namespace

std::variant<analysis::EnvironmentFrameRouteProof, analysis::EnvironmentFrameError>
ProveCloseFrameRoutes(const analysis::ExceptionFlow& original, const analysis::ExceptionFlow& lowered,
    const CloseFrameCorrespondence& pairs, const analysis::EnvironmentFrameEventMatch& match,
    const analysis::EnvironmentFrameExitMatch& match_exit, analysis::SemanticBudget budget) {
  try {
    if (pairs.regions.empty() || !match || !match_exit) return Error::kInput;
    if (original.nodes.size() >= UINT32_MAX || lowered.nodes.size() >= UINT32_MAX ||
        pairs.continuations.size() >= UINT32_MAX || pairs.regions.size() > original.nodes.size() ||
        pairs.regions.size() > lowered.nodes.size()) return Error::kResourceLimit;
    RawEventArena arena(budget);
    CloseCuts left(original, arena), right(lowered, arena);
    std::pmr::vector<EnvironmentFrameRouteAnchor> entries(arena.Resource());
    entries.reserve(pairs.regions.size());
    const auto add_entry = [&](ExceptionNodeId l, ExceptionNodeId r) {
      auto& l_start = left.At(l).entry;
      auto& r_start = right.At(r).entry;
      if (l_start != r_start) throw Error::kCorrespondence;
      if (l_start) return *l_start;
      l_start = r_start = static_cast<std::uint32_t>(entries.size());
      entries.push_back({l, r, false, Position::kEntry});
      return *l_start;
    };
    for (std::uint32_t i = 0; i < pairs.regions.size(); ++i) {
      arena.Step();
      const auto& pair = pairs.regions[i];
      const auto l = left.Include(pair.original, i);
      const auto r = right.Include(pair.lowered, i);
      if (pair.activations.empty()) add_entry(l, r);
      for (const auto& activation : pair.activations) {
        arena.Step();
        if (activation.original.pending.kind != activation.lowered.pending.kind)
          return Error::kCorrespondence;
        add_entry(left.Activation(pair.original, activation.original),
            right.Activation(pair.lowered, activation.lowered));
      }
    }
    const auto close_entry_count = entries.size();
    left.IndexPorts();
    right.IndexPorts();
    for (std::uint32_t i = 0; i < pairs.continuations.size(); ++i) {
      arena.Step();
      const auto& pair = pairs.continuations[i];
      left.RequireExit(pair.original_start);
      right.RequireExit(pair.lowered_start);
      add_entry(pair.original_start, pair.lowered_start);
      auto& l_end = left.End(pair.original_end).end;
      auto& r_end = right.End(pair.lowered_end).end;
      if (l_end != r_end) return Error::kCorrespondence;
      if (!l_end) l_end = r_end = i;
    }
    std::pmr::vector<std::uint32_t> ingress(arena.Resource());
    ingress.reserve(pairs.ingress.size());
    const auto admits_origin = [](const PortRange& range) {
      return range.entry || (!range.count && !range.end);
    };
    for (const auto& pair : pairs.ingress) {
      arena.Step();
      // A new ingress cannot open an unrelated exit. Continuations can
      // already extend an explicitly selected port in this same query.
      if (!admits_origin(left.At(pair.original_start)) || !admits_origin(right.At(pair.lowered_start)))
        return Error::kCorrespondence;
      ingress.push_back(add_entry(pair.original_start, pair.lowered_start));
    }
    left.CollectExits();
    right.CollectExits();
    // The physical solver visits each paired site once. Each port row is
    // compared at most once even when many paths reach the same continuation.
    arena.Step(left.PortCount()); arena.Step(right.PortCount());
    const auto corresponds = [&](ExceptionNodeId a, ExceptionNodeId b) {
      const auto& l = left.Range(a);
      const auto& r = right.Range(b);
      return l.end == r.end &&
          std::ranges::equal(left.Ports(a), right.Ports(b), {}, &Port::role, &Port::role);
    };
    const auto match_event = [&](ExceptionNodeId a, ExceptionNodeId b) -> std::optional<EnvironmentFrameBranchOrder> {
      if (!corresponds(a, b)) return {};
      return match(a, b);
    };
    const auto match_continuation = [&](ExceptionNodeId a, ExceptionNodeId b) {
      return corresponds(a, b) && match_exit(a, b);
    };
    const EnvironmentFrameRouteCuts cuts{entries, left.Exits(), right.Exits(), {ingress, close_entry_count}};
    auto result = ProveEnvironmentFrameRoutes(original, lowered, cuts, match_event, match_continuation,
        {arena.Available(), arena.RemainingWork()});
    if (auto* proof = std::get_if<EnvironmentFrameRouteProof>(&result)) proof->work += arena.Work();
    return result;
  } catch (Error error) { return error;
  } catch (const RawEventFailure& error) {
    return error.kind == RawEventError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
