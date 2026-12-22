// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONTROL_REACHING_H_
#define ABCD_SOURCE_CONTROL_REACHING_H_

#include <algorithm>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

#include "abcd/analysis/normal_flow.h"
#include "control_view.h"

namespace abcd::source {

// Borrow the first column of the existing binary lifting table. Parents
// use the same vertex identities as depths, with node_count as virtual root.
struct DominatorParents {
  std::span<const std::uint32_t> table;
  std::size_t stride = 1;

  bool Covers(std::size_t count) const {
    return stride && table.size() / stride >= count;
  }
  std::uint32_t operator[](std::uint32_t id) const { return table[id * stride]; }
};

// One immutable normal or projected graph and one set of virtual entries.
// The scope owns the namespace for all derived vertex ids. Rebuild it for
// any change to projection storage, phase boundaries, entries or reachability.
// roots is the planner's existing bitmap, including all handler/body entries.
class ControlAnalysisDomain final {
 public:
  // StructuralRecovery also lends the physical indegrees from the same
  // checked adjacency. Standalone predicate queries need no region proof.
  ControlAnalysisDomain(ControlGraphView graph, std::span<const std::uint8_t> roots,
                        std::span<const std::uint32_t> incoming = {},
                        std::span<const std::uint32_t> depths = {}, DominatorParents parents = {})
      : graph_(graph), roots_(roots), incoming_(incoming), depths_(depths), parents_(parents),
        revision_(graph.Revision()), cfg_(graph.CfgRevision()) {}
  ControlAnalysisDomain(const ControlAnalysisDomain&) = delete;
  ControlAnalysisDomain& operator=(const ControlAnalysisDomain&) = delete;
  bool Current() const {
    return graph_.Revision() == revision_ && graph_.CfgRevision() == cfg_ &&
        graph_.NodeCount() == roots_.size() &&
        (incoming_.empty() || incoming_.size() == roots_.size()) &&
        (depths_.empty() || (Indexed() && depths_.size() == roots_.size())) &&
        (parents_.table.empty() || (!depths_.empty() && parents_.Covers(roots_.size())));
  }
  bool Indexed() const { return !incoming_.empty(); }
  std::uint32_t Incoming(ControlNodeId id) const { return incoming_[id.value]; }
  std::span<const std::uint32_t> Depths() const { return depths_; }
  DominatorParents Parents() const { return parents_; }
  bool Entry(ControlNodeId id) const { return roots_[id.value] != 0; }
  const ControlGraphView& Graph() const { return graph_; }

 private:
  ControlGraphView graph_;
  std::span<const std::uint8_t> roots_;
  std::span<const std::uint32_t> incoming_, depths_;
  DominatorParents parents_;
  analysis::IrRevision revision_;
  analysis::CfgRevision cfg_;
};

// A backward query for one disputed continuation in a verified DAG.
// R(target) = true, R(abrupt bypass) = false, R(test) selects its two
// successor conditions. The original arcs are the predicate DAG. Only
// the possible outcomes are memoized; this is not a truth-value proof
// and never licenses replaying a predicate or removing its evaluation.
class ReachingConditions final {
 public:
  ReachingConditions(const ControlAnalysisDomain& domain, std::pmr::memory_resource* memory)
      : domain_(domain), graph_(domain.Graph()), rows_(memory), regions_(memory), affected_(memory),
        stack_(memory) {}

  // Drop every committed contribution, including earlier extensions.
  // Keep the DFS stamps monotonic and reuse storage only in this domain.
  void Reset() { RestoreInitial(0); }

  // The caller separately proves single entry, closure under dominance,
  // and lexical ownership. Never expose a partially resolved candidate.
  static std::optional<ReachingConditions> Analyze(const ControlAnalysisDomain& domain,
      ControlNodeId header, ControlNodeId target, std::pmr::memory_resource* memory) {
    ReachingConditions result(domain, memory);
    if (!result.Extend(header, target)) return {};
    return result;
  }

  // Commit only non-overlapping contributions. Every successful extension
  // consumes a new header, so a repeated ownership conflict terminates
  // without an iteration limit. The original graph and entry set are fixed.
  bool Extend(ControlNodeId header, ControlNodeId target) {
    struct Physical {
      bool ClosedBypass(std::uint32_t) const { return false; }
      std::optional<std::uint32_t> LinearJoin(std::uint32_t) const { return {}; }
    };
    return ExtendDominated(header, target, Physical{});
  }

  // Only supply region proofs for this exact domain with header = idom(target).
  // No strict descendant visited before the cut can then enclose target.
  bool ExtendDominated(ControlNodeId header, ControlNodeId target, const auto& boundaries) {
    if (!domain_.Current() || header == target || header.value >= graph_.NodeCount() ||
        target.value >= graph_.NodeCount() || domain_.Entry(target)) return false;
    if (rows_.empty()) rows_.resize(graph_.NodeCount());
    if (rows_[header.value].role != Role::kNone) return false;
    const auto start = affected_.size();
    // Query-local outcomes never own a committed follow. Advancing the
    // stamp discards even unfinished DFS frames without a second vertex
    // walk. On wrap, invalidate stamps only and keep all accepted roles.
    if (++query_ == 0) {
      for (auto& row : rows_) row.query = 0;
      ++query_;
    }
    const bool accepted = Resolve(header, target, boundaries);
    stack_.clear();
    if (!accepted) {
      affected_.resize(start);
      return false;
    }
    // Each committed header is unique and consumes a graph vertex.
    const auto region = static_cast<std::uint32_t>(regions_.size());
    regions_.push_back({target, 0});
    first_affected_ = start;
    committed_ = affected_.size();
    for (const auto id : Affected()) {
      auto& row = rows_[id.value];
      row.slot = id == header ? region : target.value;
      row.role = id == header ? Role::kHeader :
          (row.outcome & kIndirect) ? Role::kIndirectGuard : Role::kGuard;
    }
    return true;
  }

  bool AppliesTo(const ControlAnalysisDomain& domain) const {
    return &domain_ == &domain && domain.Current();
  }

  // Only the latest accepted contribution changes the layout. Task
  // bounds still decide whether a conditional contribution is active.
  std::span<const ControlNodeId> Affected() const {
    return std::span{affected_}.first(committed_).subspan(first_affected_);
  }

  bool IndirectGuard(std::uint32_t id) const {
    return !rows_.empty() && rows_[id].role == Role::kIndirectGuard;
  }
  bool PrivateJoin(std::uint32_t id, std::uint32_t stop) const {
    return IndirectGuard(id) && rows_[id].slot == stop;
  }

  std::optional<std::uint32_t> Follow(std::uint32_t id, std::uint32_t stop) const {
    if (rows_.empty()) return {};
    const auto& binding = rows_[id];
    if (binding.role == Role::kHeader) return regions_[binding.slot].continuation.value;
    if (binding.role == Role::kGuard && stop == binding.slot) return binding.slot;
    return {};
  }

 private:
  enum class Role : std::uint8_t { kNone, kHeader, kGuard, kIndirectGuard };
  enum class Claim : std::uint8_t { kNone, kInitial, kExtension };
  struct Row {
    // Scratch depth for an unowned vertex, target for a guard, region
    // index for a published header. Keep the per-vertex row compact.
    std::uint32_t slot = 0;
    Role role : 2 = Role::kNone;
    Role suspended : 2 = Role::kNone;
    Claim claim : 2 = Claim::kNone;
    std::uint8_t outcome = 0;
    std::uint16_t query = 0;
  };
  static_assert(sizeof(Row) == 8);
  template<class> friend class ReachingProposals;
  // Only the seed remains visible on a lexical retry. Leave the
  // unpublished tail in place until the next conflict is known.
  void RestoreInitial(std::size_t keep) {
    if (indexed_ > keep) {
      // Contributions are indexed in commit order. The first owner of
      // a shared ancestor survives every rollback to the initial cut.
      while (indexed_ > keep) MarkAncestors(affected_[--indexed_],Claim::kNone,keep != 0);
    }
    for (auto i = keep; i < committed_; ++i) {
      auto& row = rows_[affected_[i].value];
      if (keep) {
        row.suspended = row.role;
        if (row.role == Role::kHeader)
          regions_[row.slot].minimum = static_cast<std::uint32_t>(i);
      }
      row.role = Role::kNone;
    }
    if (!keep) {
      regions_.clear();
      affected_.clear();
    }
    committed_ = initial_ = keep;
    first_affected_ = 0;
  }
  // Resolve records the header last. While the region is suspended
  // its query-local depth slot holds that final rank. Only the next
  // region can match, even if later regions use independent components.
  bool Replay(std::size_t next, ControlNodeId header, ControlNodeId target) {
    const auto& region = regions_[next];
    const auto last = region.minimum;
    if (region.continuation != target || affected_[last] != header) return false;
    first_affected_ = committed_;
    for (; committed_ <= last; ++committed_) {
      auto& row = rows_[affected_[committed_].value];
      row.role = row.suspended;
    }
    return true;
  }
  // A closed suffix contains only dominance descendants. Mark the
  // ancestors of each accepted guard/header once, stopping at shared
  // paths. Reset walks the same paths in reverse state. The open DFS
  // can append speculative guards, so never index past committed_.
  void MarkAncestors(ControlNodeId id, Claim claim, bool retain_initial = false) {
    const auto parents = domain_.Parents();
    for (auto at = id.value; at < rows_.size(); at = parents[at]) {
      auto& row = rows_[at];
      if (claim == Claim::kNone) {
        if (row.claim == Claim::kNone || (retain_initial && row.claim == Claim::kInitial)) break;
      } else if (row.claim != Claim::kNone) break;
      row.claim = claim;
    }
  }
  bool UnclaimedSuffix(ControlNodeId id) {
    if (!committed_) return true;
    if (domain_.Parents().table.empty()) return false;
    // The caller already checked this vertex's role. An abrupt leaf
    // has no descendants and cannot justify materializing the index.
    if (indexed_ < committed_ && !graph_.Successors(id).arc_count) return true;
    while (indexed_ < committed_) {
      const auto owner = indexed_ < initial_ ? Claim::kInitial : Claim::kExtension;
      MarkAncestors(affected_[indexed_++],owner);
    }
    return rows_[id.value].claim == Claim::kNone;
  }
  struct Region {
    ControlNodeId continuation;
    // Query-local, just like Row::outcome. The continuation can reach
    // outside this arm before one cut but not before another.
    std::uint32_t minimum;
  };
  static constexpr std::uint8_t kHit = 1, kBypass = 2, kPending = 4, kIndirect = 8;
  struct Frame {
    ControlNodeId id;
    // Physical arc cursor, or the exclusive node of a sealed region.
    std::uint32_t next;
    std::uint8_t remaining;
    std::uint8_t result = 0;
    bool contracted : 1 = false;
    bool corridor : 1 = false;
    bool direct : 1 = false;
    bool all_arms_hit : 1 = true;
    bool single_entry : 1 = false;
    bool private_branch : 1 = false;
    bool private_hit : 1 = false;

    void Include(std::uint8_t child) {
      result |= child & (kHit | kBypass);
      all_arms_hit &= (child & kHit) != 0;
    }
  };
  bool Enter(ControlNodeId id, bool header, ControlNodeId target,
             std::int64_t& balance, const auto& boundaries) {
    if (!header && domain_.Entry(id)) return false;
    auto& row = rows_[id.value];
    if (domain_.Indexed() && !header) {
      balance -= domain_.Incoming(id);
      // An accepted region owns all entries up to and including its
      // continuation. Its other completions are abrupt. Replace just the
      // proof walk, not the original edges or their evaluation sites.
      std::optional<std::uint32_t> stop;
      if (row.role == Role::kHeader) {
        stop = regions_[row.slot].continuation.value;
      } else if (row.role == Role::kNone && !domain_.Depths().empty()) {
        // All paths through a linear SESE interior meet again before
        // the cut. No arm can be private there, and no abrupt outcome
        // is introduced. Leave the physical cut arcs visible.
        // A proper descendant dominating its entire suffix cannot
        // reach target: the header is target's immediate dominator.
        // Every hidden arc cancels against an interior incoming edge.
        // Keep the entry's full indegree and minimum depth visible,
        // including when another predecessor reuses this outcome.
        // Previously committed guards carry query-specific depth
        // barriers, so never hide them on a later extension.
        if (boundaries.ClosedBypass(id.value) && UnclaimedSuffix(id)) {
          row.query = query_;
          row.outcome = kBypass;
          row.slot = domain_.Depths()[id.value];
          return true;
        }
        stop = boundaries.LinearJoin(id.value);
        if (stop == target.value) stop.reset();
      }
      if (stop) {
        balance += domain_.Incoming({*stop});
        Minimum(row) = std::numeric_limits<std::uint32_t>::max();
        row.query = query_;
        row.outcome = kPending;
        Frame summary{id, *stop, 1};
        summary.contracted = true;
        if (row.role == Role::kHeader) summary.result = kBypass;
        summary.single_entry = domain_.Incoming(id) == 1 && !domain_.Depths().empty();
        stack_.push_back(summary);
        return true;
      }
    }
    const auto node = graph_.Node(id);
    if (header && node.arc_count != analysis::kMaxNormalSuccessors) return false;
    const ControlCompletions local(node);
    if (!local.AllowsLinearRegion(node)) return false;
    Frame frame{id, node.first_arc.value, node.arc_count};
    if (!node.arc_count) {
      if (!local.AllAbrupt() || local.Contains(AbruptKind::kOpaque)) return false;
      frame.result = kBypass;
    }
    if (domain_.Indexed()) {
      balance += node.arc_count;
      frame.single_entry = !header && domain_.Incoming(id) == 1;
      frame.corridor = node.arc_count == 1;
      // The predicate may itself be a join. The enclosing census owns
      // every path into it. Only its outgoing arm needs an exclusive
      // entry to witness separation up to this cut. Keep single_entry
      // strict when exporting this subtree to an enclosing predicate.
      frame.private_branch = !header && node.arc_count == analysis::kMaxNormalSuccessors;
    }
    row.query = query_;
    row.outcome = kPending;
    if (row.role == Role::kNone) row.slot = std::numeric_limits<std::uint32_t>::max();
    stack_.push_back(frame);
    return true;
  }

  std::uint32_t& Minimum(Row& row) {
    return row.role == Role::kHeader ? regions_[row.slot].minimum : row.slot;
  }
  void MergeDepth(ControlNodeId parent, Row& child) {
    auto& row = rows_[parent.value];
    if (row.role != Role::kNone && row.role != Role::kHeader) return;
    auto& minimum = Minimum(row);
    minimum = child.role == Role::kNone || child.role == Role::kHeader
        ? std::min(minimum, Minimum(child)) : 0;
  }

  // A header arm contributes to the target's reaching disjunction iff
  // its successor can reach the target. Direct guards and disjoint
  // arm witnesses are final on DFS return, so
  // no forward replay of the predicate DAG or path expansion is needed.
  bool Resolve(ControlNodeId header, ControlNodeId target, const auto& boundaries) {
    // Every enumerated arc ends in the interior or at target. Each
    // destination contributes its full indegree once. Equality proves
    // there is no unvisited source entering the region, even at a join
    // reached through several cached predecessors. The target's outgoing
    // arcs belong to the enclosing layout and are deliberately excluded.
    std::int64_t balance = 0;
    if (domain_.Indexed()) balance -= domain_.Incoming(target);
    if (!Enter(header, true, target, balance, boundaries)) return false;
    std::size_t incoming = 0;
    while (!stack_.empty()) {
      auto& frame = stack_.back();
      if (frame.remaining) {
        const auto child = frame.contracted ? ControlNodeId{frame.next} : graph_.Arc({frame.next++}).target;
        --frame.remaining;
        if (child == target) {
          // The earlier region already owns every contribution here.
          // A summary is never a new physical guard or a second source.
          if (frame.contracted) return false;
          frame.direct = true;
          ++incoming;
          frame.Include(kHit);
          continue;
        }
        auto& row = rows_[child.value];
        if (row.query != query_) {
          // Continue a straight corridor in its first physical frame.
          // Each private step cancels one incoming and one outgoing
          // contribution. It strictly increases dominance depth, so
          // only the entry and the eventual suffix can lower the minimum.
          // Keep the original last arc: a hit here is not a direct edge
          // from the enclosing predicate. A second visit to an elided
          // single-entry vertex would contradict the physical census.
          if (frame.corridor && row.role == Role::kNone && domain_.Incoming(child) == 1 &&
              !domain_.Entry(child) && graph_.Successors(child).arc_count == 1) {
            const auto site = graph_.Node(child);
            if (!ControlCompletions(site).AllowsLinearRegion(site)) return false;
            row.query = query_;
            row.outcome = kPending;
            frame.next = site.first_arc.value;
            frame.remaining = 1;
            continue;
          }
          if (!Enter(child, false, target, balance, boundaries)) return false;
          // A pending child pushed a frame and may have relocated the
          // stack. A sealed bypass completed inline without pushing.
          if (row.outcome == kPending) continue;
        } else if (row.outcome == kPending) {
          return false;
        }
        MergeDepth(frame.id, row);
        frame.Include(row.outcome);
        continue;
      }
      const auto result = frame.result;
      auto& row = rows_[frame.id.value];
      // One independent arm suffices: no vertex before the cut in
      // that arm can be shared with its sibling. The sibling retains
      // its own private joins. Both arms must actually reach the cut.
      const bool indirect = frame.private_branch && frame.private_hit && !frame.direct &&
          frame.all_arms_hit && (result & kBypass);
      row.outcome = result;
      if (indirect) row.outcome |= kIndirect;
      if (frame.id == header || indirect || (frame.direct && (result & kBypass))) {
        if (row.role != Role::kNone) return false;
        affected_.push_back(frame.id);
      }
      // Two paths merging before a single incoming arc belong to a
      // nearer join. Count actual arcs once, including cached children.
      if (frame.id == header)
        return balance == 0 && frame.all_arms_hit && result == (kHit | kBypass) && incoming > 1;
      // At the first edge leaving v's dominance subtree, the child's
      // immediate dominator is a strict ancestor of v. Its depth is
      // therefore <= depth(v). The minimum over proper descendants
      // detects that escape even when both arms merge inside the cut.
      // Without dominance data only single-predecessor trees qualify.
      bool closed = false;
      if (row.role == Role::kNone || (domain_.Indexed() && row.role == Role::kHeader)) {
        // The inner census proved that every hidden vertex is strictly
        // dominated by the contracted header. Only its continuation can
        // lower the minimum below the header depth. Include that suffix
        // up to this query's cut before publishing a private-arm witness.
        auto& minimum = Minimum(row);
        const auto depths = domain_.Depths();
        if (!depths.empty()) {
          const auto depth = depths[frame.id.value];
          closed = frame.single_entry && minimum > depth;
          minimum = std::min(minimum, depth);
        } else {
          if (!frame.single_entry) minimum = 0;
          closed = minimum != 0;
        }
      }
      stack_.pop_back();
      stack_.back().private_hit |= closed && (result & kHit);
      MergeDepth(stack_.back().id, row);
      stack_.back().Include(result);
    }
    return false;
  }

  const ControlAnalysisDomain& domain_;
  const ControlGraphView& graph_;
  std::pmr::vector<Row> rows_;
  std::pmr::vector<Region> regions_;
  std::pmr::vector<ControlNodeId> affected_;
  std::uint16_t query_ = 0;
  std::pmr::vector<Frame> stack_;
  std::size_t first_affected_ = 0, committed_ = 0, indexed_ = 0, initial_ = 0;
};
// Bound to a single immutable region tree and its exact analysis view.
// Lexical follow choices do not enter the first physical cut proof. Reuse
// its positive or negative answer only for the same header and target.
// Extensions can replay only in the identical physical conflict order.
// Lexical placement is recomputed even for a replayed contribution.
template<class Boundaries>
class ReachingProposals final {
 public:
  ReachingProposals(const ControlAnalysisDomain& domain, const Boundaries& boundaries,
                    std::pmr::memory_resource* memory)
      : proof_(domain,memory), boundaries_(boundaries) {}

  bool Begin(ControlNodeId header, ControlNodeId target) {
    if (!proof_.domain_.Current()) return false;
    next_ = 1;
    if (header_ == header && target_ == target) {
      proof_.RestoreInitial(proof_.initial_);
      return proof_.initial_ != 0;
    }
    proof_.Reset();
    refused_.reset();
    header_ = header;
    target_ = target;
    if (!proof_.ExtendDominated(header,target,boundaries_)) return false;
    proof_.initial_ = proof_.Affected().size();
    return true;
  }
  bool Extend(ControlNodeId header, ControlNodeId target) {
    if (!proof_.initial_ || !proof_.domain_.Current()) return false;
    if (next_ < proof_.regions_.size()) {
      if (proof_.Replay(next_,header,target)) {
        ++next_;
        return true;
      }
      // A different cut can assign new meanings to any scratch slot.
      proof_.regions_.resize(next_);
      proof_.affected_.resize(proof_.committed_);
      refused_.reset();
    }
    // At the end of the replay log the active owners are exactly the
    // ones that participated in the last failed cut. A changed seed,
    // divergent prefix or successful append invalidates this witness.
    if (refused_ && refused_->header == header && refused_->target == target) return false;
    if (!proof_.ExtendDominated(header,target,boundaries_)) {
      refused_ = Refusal{header,target};
      return false;
    }
    refused_.reset();
    ++next_;
    return true;
  }
  const ReachingConditions& Proof() const { return proof_; }

 private:
  struct Refusal { ControlNodeId header, target; };
  std::optional<Refusal> refused_;
  ReachingConditions proof_;
  std::size_t next_ = 1;
  const Boundaries& boundaries_;
  std::optional<ControlNodeId> header_;
  ControlNodeId target_{};
};
}  // namespace abcd::source
#endif
