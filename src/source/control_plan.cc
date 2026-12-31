// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "../analysis/method_analysis_context.h"
#include "forward_control.h"
#include "control_plan.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "control_skeleton.h"
#include "control_reaching.h"
#include "control_forwarding.h"
#include "method_performance.h"
#include "switch_region.h"

namespace abcd::source {
namespace {
using Error = ControlError;
void Require(bool condition, Error error) {
  if (!condition) throw error;
}
// Arena-local persistent task stack. Links are one-based so zero means
// empty. A pop changes only the tip. Claims retain the task that supplied
// their diagnostic bounds, even when a sibling is processed later.
struct RegionTask {
  std::uint32_t first, stop;
  bool retain_stop = false;
  std::optional<ControlArcId> incoming = {};
  std::uint32_t previous = 0;
};
struct RegionOwner {
  std::uint32_t task, previous, pending, extent;
  // Interior decision operands must restart at their enclosing cursor.
  bool Cursor() const { return extent != 0; }
};
struct RegionalPredicate { std::optional<ControlId> id; bool declaration = false; };
struct DecisionTail {
  ControlId predicate, fallback;
  bool declaration;
  // Every prefix in this reduction owns its evaluation entry, shares
  // the same physical successor and ends at this exact fallback.
  bool proven = false;
  bool operator==(const DecisionTail&) const = default;
};
std::uint32_t CommonAncestor(const auto& index, std::size_t levels, std::uint32_t a, std::uint32_t b) {
  if (index.Depth(a) < index.Depth(b)) std::swap(a, b);
  auto distance = index.Depth(a) - index.Depth(b);
  for (std::size_t bit = 0; distance; ++bit, distance >>= 1)
    if (distance & 1U) a = index.Ancestor(a, bit);
  if (a == b) return a;
  for (auto bit = levels; bit != 0; --bit) {
    const auto left = index.Ancestor(a, bit - 1);
    const auto right = index.Ancestor(b, bit - 1);
    if (left != right) { a = left; b = right; }
  }
  return index.Parent(a);
}

class AncestorIndex {
 public:
  explicit AncestorIndex(std::pmr::memory_resource* memory) : depth_(memory), up_(memory) {}
  void Initialize(std::uint32_t root, std::size_t levels) {
    levels_ = levels;
    depth_.resize(root + 1);
    up_.resize((root + 1) * levels);
    std::fill_n(up_.begin() + root * levels, levels, root);
  }
  // Before a vertex is dequeued its first lifting slot is the running
  // meet of its already attached predecessors. No ancestor lookup may
  // start at this vertex until all incoming arcs have been consumed.
  void IncludePredecessor(std::uint32_t node, std::uint32_t predecessor, bool first) {
    auto& meet = up_[node * levels_];
    meet = first ? predecessor : Common(meet, predecessor);
  }
  void Attach(std::uint32_t node, std::uint32_t parent) {
    depth_[node] = depth_[parent] + 1;
    auto* row = up_.data() + node * levels_;
    row[0] = parent;
    for (std::size_t i = 1; i < levels_; ++i) row[i] = Ancestor(row[i - 1], i - 1);
  }
  std::uint32_t Depth(std::uint32_t node) const { return depth_[node]; }
  std::span<const std::uint32_t> Depths() const { return depth_; }
  DominatorParents Parents() const { return {up_,levels_}; }
  std::uint32_t Parent(std::uint32_t node) const { return Ancestor(node, 0); }
  std::uint32_t Common(std::uint32_t a, std::uint32_t b) const {
    return CommonAncestor(*this, levels_, a, b);
  }
  std::uint32_t Ancestor(std::uint32_t node, std::size_t level) const {
    return up_[node * levels_ + level];
  }
 private:
  std::size_t levels_ = 0;
  std::pmr::vector<std::uint32_t> depth_, up_;
};

// The postdominator relation is also the lexical follow relation on a
// suffix with one physical sink. No private straight arm can end before
// its sibling joins it, and a closed shared terminal dominates that
// sink, so the sibling must reach it too. This holds for every successor
// of the suffix. A normal-only suffix also keeps its physical parents:
// neither abrupt preference can fire and filtering removes no path.
//
// Rows are installed in reverse topological order. The virtual root and
// every unindexed node borrow immutable lifting rows from the same view.
class FollowIndex {
 public:
  FollowIndex(const AncestorIndex& post, std::pmr::memory_resource* memory)
      : post_(post), rows_(memory), up_(memory) {}
  void Initialize(std::span<std::uint32_t> positions, std::size_t count, std::size_t levels) {
    positions_ = positions;
    positions_.back() = kBase;
    levels_ = levels;
    rows_.reserve(count);
    up_.resize(count * levels);
  }
  void Index(std::uint32_t id, bool override_parent) {
    if (!override_parent) {
      positions_[id] = kBase;
      return;
    }
    positions_[id] = static_cast<std::uint32_t>(rows_.size());
    rows_.push_back({id, 0, 0});
  }
  struct Row {
    std::uint32_t node;
    std::uint32_t depth;
    std::uint32_t published;
  };
  std::span<const Row> Overrides() const { return rows_; }
  // A filtered relation may borrow rows only when the excluded
  // subtrees have the same parents all the way to the virtual root.
  void InitializeSubset(std::span<std::uint32_t> positions, const FollowIndex& source,
                        const auto& selected) {
    const auto rows = source.Overrides();
    Initialize(positions, std::ranges::count_if(rows, selected), source.levels_);
    std::ranges::fill(positions_, kBase);
    for (const auto& row : rows)
      if (selected(row)) Index(row.node, true);
  }
  std::uint32_t Published(std::uint32_t id) const {
    const auto i = positions_[id];
    return i == kBase ? post_.Parent(id) : rows_[i].published;
  }
  void Publish(std::uint32_t id, std::uint32_t parent) {
    rows_[positions_[id]].published = parent;
  }
  void Attach(std::uint32_t id, std::uint32_t parent) {
    const auto i = positions_[id];
    rows_[i].depth = Depth(parent) + 1;
    auto* row = up_.data() + i * levels_;
    row[0] = parent;
    for (std::size_t bit = 1; bit < levels_; ++bit) row[bit] = Ancestor(row[bit - 1], bit - 1);
  }
  std::uint32_t Depth(std::uint32_t id) const {
    const auto i = positions_[id];
    return i == kBase ? post_.Depth(id) : rows_[i].depth;
  }
  std::uint32_t Parent(std::uint32_t id) const { return Ancestor(id, 0); }
  std::uint32_t Ancestor(std::uint32_t id, std::size_t level) const {
    const auto i = positions_[id];
    return i == kBase ? post_.Ancestor(id, level) : up_[i * levels_ + level];
  }
  std::uint32_t Common(std::uint32_t a, std::uint32_t b) const {
    if (positions_[a] == kBase && positions_[b] == kBase) return post_.Common(a, b);
    return CommonAncestor(*this, levels_, a, b);
  }

 private:
  static constexpr auto kBase = std::numeric_limits<std::uint32_t>::max();
  const AncestorIndex& post_;
  std::span<std::uint32_t> positions_;
  std::size_t levels_ = 0;
  std::pmr::vector<Row> rows_;
  std::pmr::vector<std::uint32_t> up_;
};

// An edge controls the half-open path [target, ipdom(source)) on the
// postdominator tree. No materialized quadratic lists of dependent pairs.
struct ControlDependenceIndex {
  const AncestorIndex& post;
  bool Controls(ControlLink edge, std::uint32_t node) const {
    return post.Depth(node) > post.Depth(post.Parent(edge.source.value)) &&
           post.Common(node, edge.target.value) == node;
  }
};

// The minimum lexical depth required by endpoints in a dominator subtree.
// The declaration needs its common scope with the capture. The capture
// itself only marks membership: its own depth cannot request any widening
// at that vertex or at any of its ancestors. Both facts fit in one word.
class ScopeDemandIndex {
 public:
  explicit ScopeDemandIndex(std::pmr::memory_resource* memory) : depth_(memory), reachable_(memory) {}
  void Initialize(std::span<const ControlScopeDemand> demands, std::uint32_t root,
                  const AncestorIndex& dom) {
    if (demands.empty()) return;
    depth_.resize(root + 1, kAbsent);
    for (std::size_t i = 0; i < demands.size(); ++i) {
      const auto& demand = demands[i];
      const auto declaration = demand.declaration.value, capture = demand.capture.value;
      Require(declaration < root && capture < root, Error::kInvalidGraph);
      const auto common = dom.Common(declaration,capture);
      if (i == 0) uniform_ = common;
      else if (common != uniform_) uniform_ = kAbsent;
      Include(declaration, dom.Depth(common));
      Include(capture, dom.Depth(capture));
    }
  }
  bool Empty() const { return depth_.empty(); }
  bool Intersects(std::uint32_t id) const { return !Empty() && depth_[id] != kAbsent; }
  void Finish(std::uint32_t id, const AncestorIndex& dom) {
    if (Intersects(id)) Include(dom.Parent(id), depth_[id]);
  }
  bool NeedsParent(std::uint32_t id, const AncestorIndex& dom) const {
    return Intersects(id) && depth_[id] < dom.Depth(id);
  }
  // Called only for a disputed cut with a reachable lexical endpoint.
  // Attach the *pair* to both endpoints. A path reaching only the capture
  // must still account for a declaration outside this activation.
  bool ConfinedTo(std::uint32_t header, std::uint32_t stop, ControlGraphView graph,
                  std::span<const std::uint32_t> order, std::span<const ControlScopeDemand> demands,
                  const AncestorIndex& dom, const auto& reaches_scope) {
    // The header reaches at least one endpoint. If the stop reaches
    // none, it cannot dominate all those endpoints. A uniform pair
    // ancestor is the meet of any nonempty subset of the demands.
    if (!reaches_scope(stop)) return false;
    if (uniform_ != kAbsent) return dom.Common(stop,uniform_) == stop;
    if (reachable_.empty()) {
      reachable_.resize(order.size(),kAbsent);
      const auto merge = [&](std::uint32_t id, std::uint32_t incoming) {
        auto& current = reachable_[id];
        if (incoming == kAbsent || incoming == current) return;
        current = current == kAbsent ? incoming : dom.Common(current,incoming);
      };
      for (const auto& demand : demands) {
        const auto common = dom.Common(demand.declaration.value,demand.capture.value);
        merge(demand.declaration.value,common);
        merge(demand.capture.value,common);
      }
      // A shared suffix can escape the dominator subtree. Accumulate
      // over actual successors, independently of lexical follow choices.
      for (auto i = order.size(); i-- > 0;) {
        const auto id = order[i];
        if (!reaches_scope(id)) continue;
        const auto node = graph.Successors({id});
        for (unsigned e = 0; e < node.arc_count; ++e)
          merge(id,reachable_[graph.Arc({node.first_arc.value+e}).target.value]);
      }
    }
    const auto common = reachable_[header];
    return common != kAbsent && dom.Common(stop,common) == stop;
  }
 private:
  static constexpr auto kAbsent = std::numeric_limits<std::uint32_t>::max();
  void Include(std::uint32_t id, std::uint32_t depth) {
    depth_[id] = std::min(depth_[id], depth);
  }
  std::uint32_t uniform_ = kAbsent;
  std::pmr::vector<std::uint32_t> depth_, reachable_;
};

// Dominator closure and lexical reachability answer different questions.
// A vertex can reach a shared tail that it does not dominate.
struct SuffixFacts {
  bool closed : 1 = false;
  bool reaches_scope : 1 = false;
  bool multiple_sinks : 1 = false;
  bool straight_terminal : 1 = false;
  bool private_terminal : 1 = false;
  bool shared_terminal : 1 = false;
  // A shared continuation is always one of the two original arcs.
  // Store its direction, never a second copy of its target ID.
  bool follow_first : 1 = false;
  bool follow_second : 1 = false;
};
static_assert(sizeof(SuffixFacts) == 1);

// One method-local row per physical vertex, shared by structural
// analysis and predicate recovery. The exclusive stop is the real
// postdominator, never a lexical follow selected by a later proposal.
struct ControlSite {
  enum class Kind : std::uint8_t { kEmpty, kPrefix, kDeclaration, kQuery };
  std::uint32_t index = 0;
  Kind kind = Kind::kEmpty;
  // The region proof is immutable after the boundary census. A prefix
  // consumed by a predicate query never changes its region membership.
  bool opens_region : 1 = false;
  bool blocked : 1 = false;
  bool linear_suffix : 1 = false;
  bool closed_bypass : 1 = false;
  enum class Follow : std::uint8_t { kKeep, kFirst, kSecond };
  Follow terminal_follow = Follow::kKeep;
  ControlPrefixPlacement placement = ControlPrefixPlacement::kExcluded;
  std::uint32_t enclosing = 0;
  // An entry may itself head a nested decision. A later predecessor
  // consumes its prefix, never the reduction of that decision.
  std::uint32_t reduction = 0;
  bool HasPrefix() const { return kind == Kind::kPrefix || kind == Kind::kDeclaration; }
};
static_assert(sizeof(ControlSite) == 4 * sizeof(std::uint32_t));

// Conservative, node-bounded SESE regions of the acyclic control view.
// The real exit is excluded. Mutual immediate dominance/postdominance
// proves there can be no second entry into the interior: it could reach
// the exit without crossing the header. A virtual exit proves no such fact.
class RegionTree {
 public:
  RegionTree(const AncestorIndex& dom, const AncestorIndex& post,
             std::pmr::vector<ControlSite>& sites)
      : dom_(dom), post_(post), sites_(sites) {}

  // Both dominator trees are final for this vertex at attachment.
  // A distinct successor other than stop must be immediately dominated
  // by header: any outside entry could otherwise reach stop without
  // passing through header. Equal targets give an empty interior.
  void Open(std::uint32_t header, std::uint32_t stop, bool distinct) {
    sites_[header].opens_region = distinct && stop != sites_.size() &&
        dom_.Parent(stop) == header;
  }
  void Build(std::span<const std::uint32_t> order) {
    root_ = static_cast<std::uint32_t>(sites_.size());
    // Pop at the exclusive boundary. An entry has no enclosing region.
    for (const auto id : order) {
      const auto parent = dom_.Parent(id);
      sites_[id].enclosing = parent == root_ ? root_ :
          (sites_[parent].opens_region && post_.Parent(parent) != id
              ? parent : sites_[parent].enclosing);
    }
  }
  // Observe each physical arc in the terminal sweep, including those
  // of projected entries. Reject the shortcut for the whole view if a
  // crossing is unproved. The ordinary layout remains available.
  void ObserveSite(std::uint32_t id, bool linear) {
    // Reverse order seals nested interiors first. The exclusive stop
    // belongs to its enclosing region and is always visited separately.
    auto& site = sites_[id];
    site.blocked |= !linear;
    if (site.blocked && site.enclosing != root_) sites_[site.enclosing].blocked = true;
  }
  std::optional<std::uint32_t> LinearJoin(std::uint32_t id) const {
    return sites_[id].blocked ? std::nullopt : Join(id);
  }
  // Unlike a SESE interior, an abrupt suffix has no common physical
  // stop. Check every descendant, including those beyond nested joins.
  void SealSuffix(std::uint32_t id, bool linear, bool closed, ControlCompletions exits) {
    auto& site = sites_[id];
    site.linear_suffix = linear;
    site.closed_bypass = closed && linear && exits.AllAbrupt() && !exits.Contains(AbruptKind::kOpaque);
  }
  bool ClosedBypass(std::uint32_t id) const { return sites_[id].closed_bypass; }
  void ObserveArc(std::uint32_t source, std::uint32_t target) {
    const auto from = sites_[source].enclosing;
    const auto to = sites_[target].enclosing;
    if (from == to || to == source) return;
    if (from == root_ || post_.Parent(from) != target || sites_[from].enclosing != to)
      closed_ = false;
  }
  std::optional<std::uint32_t> Join(std::uint32_t header) const {
    if (!closed_ || !sites_[header].opens_region) return {};
    return post_.Parent(header);
  }
 private:
  const AncestorIndex& dom_;
  const AncestorIndex& post_;
  std::pmr::vector<ControlSite>& sites_;
  std::uint32_t root_ = 0;
  bool closed_ = true;
};

// The entry of a predicate prefix has exactly one incoming arc. Store its
// query directly there, including for projections with multiple entry roots.
struct PredicateGraph {
  // A prefix with a unique predecessor has a single consumer. After
  // that predecessor installs its query, no earlier vertex can extend
  // through the same entry. Reuse the consumed slot for DFS lookup.
  using Slot = ControlSite;
  struct Reduction {
    std::optional<ControlDecision> decision;
    DecisionTail tail{};
    bool operator==(const Reduction&) const = default;
  };
  enum class Resolution : std::uint8_t { kLinear, kClosed, kFollow };
  struct Query {
    static constexpr auto kIdle = std::numeric_limits<std::uint32_t>::max();
    // The physical edge pair never changes across lexical proposals.
    ControlArcId incoming;
    std::uint32_t shared;
    // No physical id equals kIdle. Compact the optional predicate
    // to leave room for an independent reduction dependency link.
    ControlId predicate{kIdle};
    bool declaration;
    Resolution resolution;
    // One-based prefix entry in the regional worklist.
    std::uint32_t next = kIdle;
    // Zero excludes an invariant reduction. Otherwise the next query
    // index is strictly greater than this one, or kIdle ends the list.
    std::uint32_t retry = 0;

    void Resolve(RegionalPredicate result) {
      predicate = result.id.value_or(ControlId{kIdle});
      declaration = result.declaration;
    }
  };
  static_assert(sizeof(Query) <= 6 * sizeof(std::uint32_t));
  // Transient links are confined to one recovery domain. The virtual
  // root is not a real child or predicate. Depth zero means no barrier.
  struct Frame {
    std::uint32_t node, child;
    std::array<std::uint32_t, analysis::kMaxNormalSuccessors> previous{};
    std::uint32_t previous_statement = 0, previous_declaration = 0;
    bool entered = false;
  };
  PredicateGraph(std::pmr::vector<ControlSite>& sites, std::pmr::memory_resource* memory)
      : slots(sites), queries(memory), reductions(memory),
        first_child(memory), next_child(memory), nearest(memory), stack(memory) {}
  void Add(std::uint32_t source, std::uint32_t entry, ControlArcId edge, std::uint32_t shared,
           Resolution resolution, RegionalPredicate result = {}) {
    queries.push_back({edge, shared, result.id.value_or(ControlId{Query::kIdle}), result.declaration, resolution});
    slots[source].reduction = static_cast<std::uint32_t>(queries.size());
    slots[entry].index = slots[source].reduction - 1;
    slots[entry].kind = Slot::Kind::kQuery;
    if (resolution == Resolution::kFollow) Schedule(entry, queries.back());
    crosses_region |= resolution == Resolution::kClosed;
  }
  Query* At(std::uint32_t entry) {
    const auto& slot = slots[entry];
    return slot.kind == Slot::Kind::kQuery ? &queries[slot.index] : nullptr;
  }
  void Schedule(std::uint32_t entry, Query& query) {
    if (query.next != Query::kIdle) return;
    query.next = pending;
    pending = entry + 1;
  }
  std::uint32_t TakePending() {
    const auto entry = pending - 1;
    auto& query = queries[slots[entry].index];
    pending = query.next;
    query.next = Query::kIdle;
    return entry;
  }
  const Reduction& Reduced(std::uint32_t id) const {
    const auto slot = slots[id].reduction;
    return slot ? reductions[slot - 1] : empty;
  }
  const std::optional<ControlDecision>& Decision(std::uint32_t id) const {
    return Reduced(id).decision;
  }
  std::pmr::vector<Slot>& slots;
  std::pmr::vector<Query> queries;
  std::pmr::vector<Reduction> reductions;
  const Reduction empty{};
  std::pmr::vector<std::uint32_t> first_child, next_child, nearest;
  std::pmr::vector<Frame> stack;
  std::uint32_t pending = 0;
  std::uint32_t retry_head = Query::kIdle;
  bool crosses_region = false;
};
}  // namespace
}  // namespace abcd::source

namespace abcd::analysis {
using namespace abcd::source;
// A recovery lives for one immutable control view. Projected loop bodies
// and exception components never borrow a normal graph's vertex IDs.
class MethodAnalysisContext::StructuralRecovery final {
 public:
  StructuralRecovery(ControlGraphView graph, std::span<const ControlId> entries, std::span<const ControlScopeDemand> scopes = {})
      : graph_(graph), entries_(entries), exit_(graph.NodeCount()),
        levels_(std::bit_width(exit_)), scope_demands_(scopes) {}
  ControlPlan Build() {
    Require(exit_ != 0 && exit_ < std::numeric_limits<std::uint32_t>::max(), Error::kInvalidGraph);
    indegree_.resize(exit_);
    order_.resize(exit_ + 1);
    positions_.resize(exit_ + 1);
    Require(levels_ != 0 && exit_ + 1 <= std::numeric_limits<std::size_t>::max() / levels_,
            Error::kResourceLimit);
    owned_.resize(exit_);
    owners_.resize(exit_);
    sites_.resize(exit_);
    exits_.resize(exit_);
    suffix_.resize(exit_);
    plan_.view = graph_.Kind();
    plan_.revision = graph_.Revision();
    plan_.cfg_revision = graph_.CfgRevision();
    Require(!entries_.empty() && entries_.size() <= exit_, Error::kInvalidGraph);
    plan_.entry = entries_.front();
    plan_.nodes.resize(exit_);
    plan_.edges.resize(graph_.ArcCount());
    OrderAndDominance();
    NormalPostdominators();
    const auto overrides = TerminalRegions();
    // Kahn counts and reachability meets are dead. Reuse that storage
    // for the block-to-override mapping for the remainder of recovery.
    regions_.Initialize(positions_, overrides, levels_);
    IndexPredicates();
    Postdominators();
    CompleteFollows();
    Decisions();
    // Preserve every successful layout. A duplicate in the deterministic
    // region census may expose a shared abrupt tail hidden by the old
    // single-predecessor summary. Refine follows before final verification;
    // never retry a failed verifier or delete/duplicate an original vertex.
    if (auto conflict = Regions()) ResolveConflict(*conflict);
    return std::move(plan_);
  }
 private:
  void ResolveConflict(ControlFailure initial) {
    std::optional<ControlFailure> conflict{initial};
    enum class Proposal { kAbrupt, kNormal, kCombined };
    const auto retry = [&](Proposal proposal) {
      const bool intact = proposal != Proposal::kCombined;
      const bool next_refined = proposal != Proposal::kNormal;
      completion_follows_ = proposal != Proposal::kAbrupt;
      // Adding only normal ports preserves every earlier concrete choice.
      // An abrupt proposal may change which arms participate in the meet,
      // even if the last proposal also used abrupt preferences.
      const bool extend_normal = completion_follows_ && refined_ == next_refined;
      refined_ = next_refined;
      claims_.resize(exit_);
      // The follow and predicate walks normally borrow the ownership
      // bitmap. On a retry retain the previous claims until their inputs
      // have been compared. Both walks clear all their temporary marks.
      // An extension visits only mixed rows. Clear prior proposal
      // marks outside that subset too, including abrupt-only operands.
      if (extend_normal && !changes_.empty()) std::ranges::fill(changes_, 0);
      else changes_.resize(exit_ + 1);
      changed_decision_ = changed_follow_ = false;
      invalidated_ = 0;
      owned_.swap(claims_);
      if (extend_normal) ExtendNormalFollows();
      else {
        Postdominators();
        CompleteFollows();
      }
      Decisions();
      owned_.swap(claims_);
      // Identical inputs reproduce the original typed refusal.
      if (!changed_decision_ && !changed_follow_) return conflict;
      // A different queued component may have changed without touching
      // any cursor, operand or stop consulted before this duplicate.
      // Keep the original witness only while all those claims survive.
      if (intact && !invalidated_) return conflict;
      if (const auto restart = RewindDirty(invalidated_)) return Regions(nullptr, restart);
      ResetLayout();
      return Regions();
    };
    bool abrupt_candidate = RefineSharedTerminals(conflict->control.node.node);
    if (abrupt_candidate) conflict = retry(Proposal::kAbrupt);
    if (!conflict) return;
    if (has_normal_successor_) {
      // Preserve both successful old passes. Completion follows are a
      // separate proposal, not mixed with shared-abrupt layout preferences.
      conflict = retry(Proposal::kNormal);
    }
    if (!conflict) return;
    // Keep the established diagnostic and query priority. A later
    // proposal can expose a different duplicate in a sibling region.
    const auto preferred = conflict->control.node.node;
    auto active = preferred;
    // Preserve the original structured layout whenever it succeeded.
    // A closed suffix with distinct terminal leaves is a weaker layout
    // preference. Do not let it displace a normal completion follow.
    if (!multiple_exits_.empty()) {
      bool changed = false;
      for (auto id : multiple_exits_) {
        if (dominance_.Common(id, preferred) == id) continue;
        suffix_[id].shared_terminal = true;
        changed = true;
      }
      if (changed) {
        abrupt_candidate = true;
        const auto remaining = retry(Proposal::kAbrupt);
        if (!remaining) return;
        active = remaining->control.node.node;
      }
    }
    ReachingProposals reaching(*domain_, boundaries_, &scratch_);
    const bool combine = abrupt_candidate && selected_normal_follow_;
    if (RecoverContinuation(preferred, reaching, active != preferred || combine))
      return;
    if (active != preferred && RecoverContinuation(active, reaching, combine))
      return;

    // A single projection can have independent components requiring
    // different policies. Retain concrete abrupt follows and fill only
    // still-virtual joins with proven normal completions. Do not try
    // this combination if the normal pass supplied no concrete follow.
    if (combine) {
      try {
        // A failed reaching proposal can leave only a prefix of the
        // original claims and the active duplicate may have moved.
        const auto remaining = retry(Proposal::kCombined);
        if (!remaining) return;
        if ((changed_decision_ || changed_follow_) &&
            RecoverContinuation(remaining->control.node.node, reaching, false)) return;
      } catch (const ControlFailure&) {
        // A decision prefix could not honor this proposed stop.
      } catch (Error error) {
        if (error != Error::kUncoveredBlock) throw;
      }
    }
    throw *conflict;
  }
  void UndoClaim() {
    const auto id = last_owned_;
    last_owned_ = owners_[id].previous;
    --covered_;
    owned_[id] = 0;
    // The next claim rewrites every outgoing placement. No partial plan
    // can escape the final coverage and independent edge checks.
    plan_.nodes[id] = ControlNode{{id}, {}, {}, {}, {}};
  }
  void ResetLayout() {
    while (covered_) UndoClaim();
    tasks_.clear();
    pending_ = 0;
  }
  // Follow and decision publication already visits each dependency.
  // Mark a prior claim at most once, regardless of how many inputs changed.
  static constexpr std::uint8_t kDirtyClaim = 2;
  void InvalidateClaim(std::uint32_t id) {
    if (claims_[id] == 1) {
      claims_[id] = kDirtyClaim;
      ++invalidated_;
    }
  }
  void Schedule(RegionTask task) {
    Require(tasks_.size() < std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
    task.previous = pending_;
    tasks_.push_back(task);
    pending_ = static_cast<std::uint32_t>(tasks_.size());
  }
  std::optional<std::uint32_t> ReachingFollow(const ReachingConditions& reaching,
                                              std::uint32_t id, std::uint32_t stop) const {
    // Do not displace a settled decision or a nearer lexical join.
    // Use the same predicate when rewinding claims and rebuilding them.
    if (reaching.PrivateJoin(id, stop) && regions_.Published(id) == exit_ &&
        !predicates_.Decision(id)) return stop;
    return reaching.Follow(id, stop);
  }
  std::optional<std::uint32_t> ResumeAt(const ReachingConditions& reaching) {
    // A lexical follow can precede its physical dominator in claim order.
    // Find the earliest affected claim, including any such follow, without
    // scanning the unaffected prefix. Each affected vertex occurs once.
    std::size_t remaining = 0;
    bool indirect = false;
    for (const auto id : reaching.Affected()) {
      indirect |= reaching.IndirectGuard(id.value);
      if (!owned_[id.value]) continue;
      const auto& owner = owners_[id.value];
      const auto stop = tasks_[owner.task].stop;
      // A decision consumes its final predicate without a separate
      // cursor. Its new cut proof can change the enclosing head's join.
      if ((!owner.Cursor() && reaching.PrivateJoin(id.value, stop)) ||
          ReachingFollow(reaching, id.value, stop)) {
        owned_[id.value] = kDirtyClaim;
        ++remaining;
      }
    }
    // Direct follows are read only at their own cursor. An indirect
    // guard can also enable a decision at a different head. Without a
    // known affected cursor retain the cold path for that dependency.
    if (!remaining && indirect) return {};
    return RewindDirty(remaining);
  }
  std::optional<std::uint32_t> RewindDirty(std::size_t remaining) {
    // A combined proposal or a direct cut can change only queued work.
    // After rollback the pending tip may point into discarded tasks.
    // Replay the last surviving cursor to reconstruct it, even when
    // none of the surviving claims themselves were invalidated.
    // Operand claims immediately follow their decision head. Rewind
    // through that cursor even when only an internal operand changed.
    // UndoClaim clears every temporary mark, including on the cold path.
    while (covered_) {
      const auto id = last_owned_;
      if (owned_[id] == kDirtyClaim) --remaining;
      if (!remaining && owners_[id].Cursor()) {
        // The task may have queued children before this cursor. Its
        // saved handles reference only earlier, still-live task rows.
        const auto saved = owners_[id];
        UndoClaim();
        tasks_.resize(saved.extent);
        pending_ = saved.pending;
        active_ = saved.task;
        return id;
      }
      UndoClaim();
    }
    return {};
  }
  bool RecoverContinuation(std::uint32_t target, ReachingProposals<RegionTree>& proposals, bool rollback) {
    const auto candidate = [&](std::uint32_t node) -> std::optional<ControlNodeId> {
      if (roots_[node] || indegree_[node] < 2) return {};
      const auto header = dominance_.Parent(node);
      // ReachingConditions verifies incoming edges up to the actual
      // continuation. Later joins may have unrelated outside predecessors.
      if (header == exit_ || post_.Common(header, node) == node) return {};
      // Only the prefix changes owners. Keep all lexical pairs inside
      // the unchanged continuation, including those on bypass paths.
      if (suffix_[header].reaches_scope &&
          !scopes_.ConfinedTo(header,node,graph_,std::span(order_).first(exit_),
                              scope_demands_,dominance_,
                              [&](auto id) { return suffix_[id].reaches_scope; })) return {};
      return ControlNodeId{header};
    };
    auto header = candidate(target);
    if (!header) return false;
    if (!proposals.Begin(*header, {target})) return false;
    const auto& reaching = proposals.Proof();
    auto prefix = covered_;
    try {
      for (;;) {
        // A subsequent duplicate may belong to an independent region.
        // A rejected extension preserves the first refusal.
        const auto resume = ResumeAt(reaching);
        if (!resume) ResetLayout();
        prefix = std::min(prefix, covered_);
        const auto failure = Regions(&reaching, resume);
        if (!failure) return true;
        target = failure->control.node.node;
        header = candidate(target);
        if (!header || !proposals.Extend(*header, {target})) break;
      }
    } catch (const ControlFailure&) {
      // This candidate could not preserve a decision prefix.
    } catch (Error error) {
      if (error != Error::kUncoveredBlock) throw;
    }
    // Only Regions invoked with an active proof can see its follows.
    // Begin hides extensions until the same conflicts recur in order.
    if (rollback) {
      // Only earlier claims can be reused. The next proposal must
      // rewind to a surviving cursor (which restores its task handles)
      // or take the cold path. Never resume a discarded task directly.
      while (covered_ > prefix) UndoClaim();
    }
    return false;
  }
  void OrderAndDominance() {
    std::size_t next_edge = 0, branches = 0;
    for (std::size_t b = 0; b < exit_; ++b) {
      const auto& block = graph_.Successors({static_cast<std::uint32_t>(b)});
      branches += block.arc_count == analysis::kMaxNormalSuccessors;
      Require(block.first_arc.value == next_edge && block.arc_count <= analysis::kMaxNormalSuccessors &&
          block.arc_count <= graph_.ArcCount() - next_edge, Error::kInvalidGraph);
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        const auto& edge = graph_.Arc({static_cast<std::uint32_t>(next_edge++)});
        Require(edge.source.value == b && edge.successor == e && edge.target.value < exit_ &&
                (edge.kind == analysis::FlowEdgeKind::kTaken ||
                 edge.kind == analysis::FlowEdgeKind::kFallthrough), Error::kInvalidGraph);
        ++indegree_[edge.target.value];
      }
      plan_.nodes[b].block = {static_cast<std::uint32_t>(b)};
    }
    Require(next_edge == graph_.ArcCount(), Error::kInvalidGraph);
    // Only branch arcs schedule work. In an accepted layout each task
    // claims a distinct entry. Failed layouts may grow past this estimate.
    tasks_.reserve(std::min(exit_, entries_.size() + 2 * branches));
    // Kahn visits each predecessor exactly once before its successors.
    // Fold incoming dominators here instead of materializing a transpose
    // and walking it again. Each scoped entry has a virtual predecessor.
    dominance_.Initialize(exit_, levels_);
    roots_.resize(exit_);
    for (const auto entry : entries_)
      if (entry.value < exit_) roots_[entry.value] = 1;
    auto& remaining = positions_;
    std::size_t count = 0;
    for (std::size_t b = 0; b < exit_; ++b) {
      remaining[b] = indegree_[b];
      if (indegree_[b] == 0) order_[count++] = b;
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto id = order_[i];
      const auto parent = roots_[id] || !indegree_[id] ?
          static_cast<std::uint32_t>(exit_) : dominance_.Parent(id);
      dominance_.Attach(id, parent);
      const auto block = graph_.Successors({id});
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        const auto target = graph_.Arc({block.first_arc.value + e}).target.value;
        if (!roots_[target])
          dominance_.IncludePredecessor(target, id, remaining[target] == indegree_[target]);
        if (--remaining[target] == 0) order_[count++] = target;
      }
    }
    Require(count == exit_, Error::kCycle);
    // Preserve cycle-before-entry diagnostic precedence.
    for (const auto entry : entries_) Require(entry.value < exit_, Error::kInvalidGraph);
    domain_.emplace(graph_, roots_, indegree_, dominance_.Depths().first(exit_), dominance_.Parents());
  }
  bool MutableFollow(std::uint32_t id) const {
    return suffix_[id].multiple_sinks && !exits_[id].OnlyNormal();
  }
  // A record entry can throw on a failed guard and publish a module
  // binding on success. Keep the success corridor in its enclosing scope.
  // Straight, single-entry arms of different guards are disjoint. This is
  // only a layout choice: record lowering still checks every first store.
  bool GuardedModuleTail(std::uint32_t tail, std::uint32_t guard) const {
    if (!suffix_[guard].straight_terminal ||
        !suffix_[tail].straight_terminal || !exits_[guard].Contains(AbruptKind::kThrow) ||
        !exits_[tail].Contains(AbruptKind::kReturn)) return false;
    for (;;) {
      if (!graph_.NormalSource() && graph_.Node({tail}).module_store) return true;
      for (const auto& op : graph_.Operations({tail}))
        if (op.life == analysis::ValueLife::kLive &&
            std::holds_alternative<analysis::ValueModuleWrite>(op.operation)) return true;
      const auto links = graph_.Successors({tail});
      if (links.arc_count != 1) return false;
      tail = graph_.Arc(links.first_arc).target.value;
    }
  }
  std::size_t TerminalRegions() {
    std::size_t overrides = 0;
    // ReachMeet is the LCA of every vertex reachable from a candidate.
    // The reverse sweep overwrites Kahn counts before lexical follows
    // take ownership of this storage. AllAbrupt excludes normal ports
    // and nonterminating wrappers. No physical arc is removed.
    auto& meet = positions_;
    const auto& roots = roots_;
    // The exit can follow the header in topological order. Its entry
    // dominator must already be final before opening a region.
    boundaries_.Build(std::span(order_).first(exit_));
    scopes_.Initialize(scope_demands_, static_cast<std::uint32_t>(exit_), dominance_);
    for (std::size_t i = exit_; i-- > 0;) {
      const auto id = order_[i]; const auto block = graph_.Node({id});
      sites_[id].placement = block.prefix;
      has_lexical_stores_ |= block.lexical_store;
      // A dominated suffix must expose a deferred declaration whose capture
      // lies above the suffix. Propagate each demand once in the existing
      // reverse order, then a branch can query either successor directly.
      scopes_.Finish(id, dominance_);
      bool reaches_scope = scopes_.Intersects(id);
      meet[id] = id;
      ControlCompletions exits(block);
      bool linear = exits.AllowsLinearRegion(block);
      boundaries_.ObserveSite(id, linear);
      std::array<std::uint32_t,analysis::kMaxNormalSuccessors> successors;
      for (std::uint8_t e = 0; e < block.arc_count; ++e) {
        const auto target = graph_.Arc({block.first_arc.value + e}).target.value;
        successors[e] = target;
        boundaries_.ObserveArc(id, target);
        linear &= sites_[target].linear_suffix;
        reaches_scope |= suffix_[target].reaches_scope;
        exits.Include(exits_[target]);
        meet[id] = dominance_.Common(meet[id], meet[target]);
      }
      exits_[id] = exits;
      overrides += MutableFollow(id);
      has_normal_successor_ |= block.arc_count && exits.HasNormal();
      suffix_[id].closed = meet[id] == id;
      boundaries_.SealSuffix(id, linear, suffix_[id].closed, exits);
      suffix_[id].reaches_scope = reaches_scope;
      // A multi-entry tail may still belong to one enclosing decision.
      // ReachMeet proves that every descendant is dominated by this tail;
      // every path ends abruptly, even if different leaves return or throw.
      // Its immediate dominator supplies the common decision boundary; one
      // arm reaches it on every path (also through split/conditional prefixes). All
      // incoming arcs remain in the layout and are checked independently.
      if (!roots[id] && indegree_[id] > 1 && exits_[id].AllAbrupt() && suffix_[id].closed &&
          dominance_.Parent(id) < exit_) {
        const auto owner = graph_.Successors({dominance_.Parent(id)});
        for (std::uint8_t e = 0; e < owner.arc_count; ++e) {
          const auto edge = graph_.Arc({owner.first_arc.value + e});
          if (post_.Common(id, edge.target.value) != id) continue;
          // All paths end at the same terminal iff the highest actual
          // postdominator is a sink. No per-node terminal-set propagation.
          if (!suffix_[id].multiple_sinks) {
            suffix_[id].shared_terminal = true;
            ++shared_candidates_;
            break;
          }
          if (control_.Controls(edge, id)) {
            multiple_exits_.push_back(id);
            break;
          }
        }
      }
      suffix_[id].straight_terminal = indegree_[id] == 1 &&
          ((block.arc_count == 0 && block.termination == ControlTermination::kAbrupt) ||
           (block.arc_count == 1 && suffix_[successors[0]].straight_terminal));
      suffix_[id].private_terminal = !roots[id] && indegree_[id] == 1 && exits_[id].AllAbrupt() && meet[id] == id;
      if (block.arc_count == analysis::kMaxNormalSuccessors && exits_[id].AllAbrupt()) {
        const auto [a,b] = successors;
        if (suffix_[a].private_terminal && suffix_[b].private_terminal) {
          // Both meets are the respective children, dominated by id.
          // A straight arm already fixes the follow. Only two branching
          // subtrees can benefit from the alternative height comparison.
          compare_terminal_heights_ |= !suffix_[a].straight_terminal && !suffix_[b].straight_terminal;
          continue;
        }
        // Private(t) and !Dominates(branch, ReachMeet(c)): c reaches a normal
        // successor also reachable from outside this branch. Every node in t
        // is dominated by t, so t cannot reach that shared successor. Two
        // privately terminal arms cannot satisfy this predicate.
        if (suffix_[a].private_terminal && dominance_.Common(id, meet[b]) != id) suffix_[id].follow_second = true;
        else if (suffix_[b].private_terminal && dominance_.Common(id, meet[a]) != id) suffix_[id].follow_first = true;
      }
    }
    return overrides;
  }
  bool RefineSharedTerminals(std::uint32_t continuation) {
    // Closure is proved in TerminalRegions. The only candidates that
    // contain the disputed node are on its immediate-dominator chain,
    // including the node itself. The physical dominators never change
    // when lexical follows are retried.
    for (auto id = continuation; shared_candidates_ && id != exit_; id = dominance_.Parent(id)) {
      if (!suffix_[id].shared_terminal) continue;
      suffix_[id].shared_terminal = false;
      --shared_candidates_;
    }
    refined_ = shared_candidates_ != 0;
    return refined_;
  }
  static constexpr std::uint8_t kAncestryChanged = 1;
  static constexpr std::uint8_t kDecisionChanged = 2;
  void FollowChanged(std::uint32_t id) {
    changed_follow_ = true;
    InvalidateClaim(id);
    // Each final ancestry row is published once. On entry into refined
    // mode the closed queries are scheduled together in Decisions().
    auto* query = predicates_.At(id);
    if (!query) return;
    using Resolution = PredicateGraph::Resolution;
    if (query->resolution == Resolution::kFollow ||
        (query->resolution == Resolution::kClosed && refined_ && previous_refinement_))
      predicates_.Schedule(id, *query);
  }
  void PublishFollow(std::uint32_t id, std::uint32_t join) {
    // Compare final ancestry only. A provisional virtual exit can be
    // completed back to the previous real follow without invalidating
    // any predicate, region owner or continuation cursor.
    if (!changes_.empty()) {
      const bool changed = regions_.Published(id) != join || (changes_[join] & kAncestryChanged);
      changes_[id] = changed ? kAncestryChanged : 0;
      if (changed) FollowChanged(id);
    }
    regions_.Publish(id, join);
  }
  void SetFollow(std::uint32_t id, std::uint32_t join, bool affected) {
    // The lifting table owns the provisional relation. Keep the last
    // published identity in the overlay until this row's dependencies settle.
    if (affected) {
      owned_[id] = 1;
      affected_.push_back(id);
    }
    if (!changes_.empty()) {
      changes_[id] = 0;
      if (regions_.Published(id) == join && !(changes_[join] & kAncestryChanged)) return;
      changes_[id] = kAncestryChanged;
      if (!affected) FollowChanged(id);
    }
    if (!affected) regions_.Publish(id, join);
    regions_.Attach(id, join);
  }
  void Postdominators() {
    // A DAG permits the follow-tree recurrence in one reverse topological
    // pass. Private abrupt arms do not constrain the continuing join: nested
    // guards may return/continue while their ordinary arms share a suffix.
    // Binary-lifted LCA avoids iterative sets / per-block walks. This lexical
    // choice is checked against every original arc, not a claim that the
    // chosen join postdominates paths which have already left the region.
    // The virtual exit is a real additional tree node, not an absent-ID sentinel.
    affected_.clear();
    normal_seed_ = false;
    for (const auto& row : regions_.Overrides()) {
      const auto id = row.node;
      // Inside a strict region every normal path reaches the same real
      // boundary. No interior arm can be a straight private terminal.
      // Refined abrupt layouts are separate proposals; keep their census.
      const auto boundary = refined_ ? std::nullopt : boundaries_.Join(id);
      if (boundary) {
        // The only ancestry dependency of a closed region is its exit.
        SetFollow(id, *boundary, owned_[*boundary]);
        continue;
      }
      const auto block = graph_.Successors({id});
      std::uint32_t join = exit_;
      if (block.arc_count != analysis::kMaxNormalSuccessors) {
        // Linear rows have exactly one ancestry dependency. A physical
        // sink only appears here in the dense reference implementation.
        if (block.arc_count) join = graph_.Arc(block.first_arc).target.value;
        SetFollow(id, join, join != exit_ && owned_[join]);
        continue;
      }
      const auto a = graph_.Arc(block.first_arc).target.value;
      const auto b = graph_.Arc({block.first_arc.value + 1}).target.value;
      const auto early = [&](std::uint32_t arm, std::uint32_t sibling) {
        return suffix_[arm].straight_terminal || (refined_ && suffix_[arm].shared_terminal &&
               post_.Common(sibling, arm) != arm);
      };
      const bool left = early(a, b), right = early(b, a);
      // Two early arms still meet at their real common ancestor.
      join = left == right ? regions_.Common(a, b) : (left ? b : a);
      // A concrete choice is frozen for this proposal. Only its own
      // parent chain can change the lifting row, never the other arm.
      // A virtual choice needs another meet only if a child can change.
      // Otherwise only an independent completion proof can refine it.
      normal_seed_ |= join == exit_ && exits_[id].HasNormal();
      const bool affected = join != exit_ ? owned_[join] :
          (exits_[id].AllAbrupt() && (owned_[a] || owned_[b] ||
              suffix_[id].follow_first || suffix_[id].follow_second)) ||
          (completion_follows_ && exits_[id].HasNormal());
      SetFollow(id, join, affected);
    }
  }
  std::uint32_t NormalFollow(std::uint32_t id) {
    // Only mixed rows can acquire a different normal follow.
    IndexNormalCompletions();
    const auto join = completion_.Parent(id);
    selected_normal_follow_ |= join != exit_;
    return join;
  }
  void ExtendNormalFollows() {
    // The previous proposal has already frozen concrete follows. Abrupt
    // suffixes cannot depend on any normal port. In reverse topological
    // order, only a virtual normal follow or a changed parent chain needs
    // work. No provisional ancestry or second edge census is necessary.
    if (!normal_seed_) return;
    IndexNormalCompletions();
    // The filtered rows already form the reverse-topological worklist.
    // Every predecessor of a changed mixed suffix is itself mixed.
    for (const auto& row : completion_.Overrides()) {
      const auto id = row.node;
      const auto previous = regions_.Published(id);
      const auto join = previous == exit_ ? NormalFollow(id) : previous;
      if (previous == join && !(changes_[join] & kAncestryChanged)) continue;
      regions_.Attach(id,join);
      PublishFollow(id,join);
    }
  }
  void CompleteFollows() {
    // Layout preference and ownership are distinct. Freeze every concrete
    // follow selected by the existing straight-terminal rule. Only a virtual
    // exit can gain a continuation from the private-region proof. This is a
    // deterministic extension of the follow tree, not a failed-layout retry.
    // A successor's refined ancestry may expose a formerly hidden shared tail.
    // Normal try-exit ports are not abrupt continuations: do not move a port
    // across its enclosing branch using an abrupt-region proof.
    for (const auto id : affected_) {
      owned_[id] = 0;
      const auto provisional = regions_.Parent(id);
      auto join = provisional;
      if (join == exit_ && exits_[id].AllAbrupt()) {
        const auto block = graph_.Successors({id});
        const auto a = graph_.Arc(block.first_arc).target.value;
        const auto b = graph_.Arc({block.first_arc.value + 1}).target.value;
        if (owned_[a] || owned_[b]) join = regions_.Common(a, b);
        if (join == exit_) {
          if (suffix_[id].follow_first) join = a;
          else if (suffix_[id].follow_second) join = b;
        }
      }
      // A normal completion follow is also valid when other paths return or
      // throw. Keep existing concrete preferences; refine only a virtual exit.
      if (completion_follows_ && join == exit_ && exits_[id].HasNormal())
        join = NormalFollow(id);
      // Successors are final in reverse topological order. A stable
      // parent with stable ancestry needs no jump-table updates. Borrow
      // ownership marks until the region census starts.
      if (join != provisional || (join != exit_ && owned_[join])) {
        regions_.Attach(id, join);
        owned_[id] = 1;
      }
      PublishFollow(id,join);
    }
    for (const auto id : affected_) owned_[id] = 0;
  }
  // Height within the enclosing SESE region, excluding its stop. Reuse
  // the claim predecessor before Own initializes it. A branch inside
  // the region can share its enclosing stop without owning that stop.
  // Compose only private interiors, leaving shared operands to the
  // predicate reducer. No physical transfer or lexical follow changes here.
  void IndexRegionDepth(std::uint32_t id, const ControlVertex& node,
                        std::uint32_t a, std::uint32_t b) {
    const auto owner = sites_[id].enclosing;
    auto& local = owners_[id].previous;
    if (node.arc_count == 1) {
      if (owner == exit_) return;
      if (post_.Parent(owner) == a) local = 1;
      else if (indegree_[a] == 1 && sites_[a].enclosing == owner) local = owners_[a].previous;
      return;
    }
    const auto stop = boundaries_.LinearJoin(id);
    const auto region = stop ? id : owner;
    if (region == exit_ || a == b) return;
    const auto end = post_.Parent(region);
    if (stop ? sites_[end].enclosing != owner : post_.Parent(id) != end) return;
    const auto height = [&](std::uint32_t child) {
      return indegree_[child] == 1 && sites_[child].enclosing == region
          ? owners_[child].previous : 0U;
    };
    const auto first = height(a), second = height(b);
    if (a == end || b == end) {
      // The nonempty side must be straight up to this cut. A second
      // test may instead become another term of a single predicate.
      if ((a == end ? second : first) != 1) return;
    } else if (!first || !second) return;
    const auto arms = 1U + std::max(first,second);
    if (!stop) {
      // The enclosing header alone accounts for the shared continuation.
      local = arms;
      return;
    }
    const auto& continuation = owners_[*stop];
    if (owner != exit_ && continuation.previous)
      local = std::max(arms,continuation.previous);
    // The common continuation runs at the level of the header. It can
    // have multiple predecessors even when this whole arm is private.
    if (continuation.extent && continuation.pending) {
      owners_[id].extent = std::max(arms,continuation.extent);
      owners_[id].pending = std::max(arms,continuation.pending);
    }
  }

  // A nested arm ending at a sibling's entry has a concrete stop.
  // Its own optional terminal follow cannot be assumed there. Compute
  // both heights bottom-up and keep the original alternative on ties.
  // Apply the same proof to normal and projected subtrees. Require
  // private arms with only ordinary return/throw leaves, no scope demands
  // and no cleanup, protocol or non-linear projection boundary.
  // Before the first claim, extent and pending hold open and bounded
  // heights (zero means unproved). Own replaces the entire row. Only the
  // direction survives into layout, in the predicate slot's padding.
  void IndexTerminalDepth(std::uint32_t id, const ControlVertex& node,
                          std::uint32_t a, std::uint32_t b) {
    auto& depth = owners_[id].extent;
    auto& bounded = owners_[id].pending;
    owners_[id].previous = depth = bounded = 0;
    if (suffix_[id].reaches_scope || !exits_[id].AllowsLinearRegion(node)) return;
    if (!node.arc_count) {
      if (node.IsSourceTerminal()) depth = bounded = 1;
      return;
    }
    if (sites_[id].opens_region || sites_[id].enclosing != exit_) {
      IndexRegionDepth(id,node,a,b);
      if (depth) return;
    }
    const auto rank = [&](std::uint32_t child) {
      return suffix_[child].private_terminal ? owners_[child].extent : 0U;
    };
    const auto first = rank(a);
    if (!first) return;
    if (node.arc_count == 1) {
      depth = first;
      bounded = owners_[a].pending;
      return;
    }
    const auto second = rank(b);
    if (!second) return;
    // Account for the existing straight-arm follow even inside bounded
    // tasks. A ladder of simple guards is already flat in that layout.
    if (first == 1 || second == 1) {
      depth = std::max(2U,std::max(first,second));
      bounded = std::max(2U,std::max(owners_[a].pending,owners_[b].pending));
      return;
    }
    // With no follow, both arm tasks have the virtual exit as stop.
    // With a follow, only the nested sibling acquires a concrete stop.
    bounded = 1 + std::max(first,second);
    const auto choice = ChooseTerminalLayout(first,second,owners_[first > second ? b : a].pending);
    depth = choice.height;
    if (!choice.use_follow) return;
    using Follow = PredicateGraph::Slot::Follow;
    predicates_.slots[id].terminal_follow = first > second ? Follow::kFirst : Follow::kSecond;
  }
  void IndexPredicates() {
    using Kind = PredicateGraph::Slot::Kind;
    for (std::size_t i = exit_; i-- > 0;) {
      const auto id = order_[i];
      regions_.Index(id, MutableFollow(id));
      const auto node = graph_.Successors({id});
      // Read each physical successor once for the depth and prefix queries.
      const auto a = node.arc_count ? graph_.Arc(node.first_arc).target.value : 0U;
      const auto b = node.arc_count == analysis::kMaxNormalSuccessors
          ? graph_.Arc({node.first_arc.value + 1}).target.value : 0U;
      if (compare_terminal_heights_ && exits_[id].AllAbrupt())
        IndexTerminalDepth(id,graph_.Node({id}),a,b);
      if (node.arc_count == 1 && IsLinearPrefix(sites_[id].placement)) {
        const auto target = a;
        if (indegree_[target] == 1 && !roots_[target]) {
          auto& prefix = predicates_.slots[id];
          const auto& child = predicates_.slots[target];
          prefix.index = child.index;
          prefix.kind = child.kind;
          if (prefix.HasPrefix() && sites_[id].placement == ControlPrefixPlacement::kLinearDeclaration)
            prefix.kind = Kind::kDeclaration;
        }
      }
      if (node.arc_count != analysis::kMaxNormalSuccessors) continue;
      predicates_.slots[id].index = id;
      predicates_.slots[id].kind = Kind::kPrefix;
      for (std::uint8_t e = 0; e < node.arc_count; ++e) {
        const ControlArcId arc{node.first_arc.value + e};
        const auto target = e ? b : a;
        const auto shared = e ? a : b;
        // The original branch and the ending predicate supply distinct
        // incoming arcs. A single-input sibling cannot be their shared arm.
        if (indegree_[target] != 1 || roots_[target] || indegree_[shared] < 2) continue;
        if (!graph_.Successors({target}).arc_count) continue;
        using Resolution = PredicateGraph::Resolution;
        // A single-entry linear prefix has the same nearest matching test
        // under every lexical layout. Its declaration bit includes the
        // entire path up to, but not including, the predicate itself.
        const auto matches = [&](ControlGraphView::ArcRange test) {
          return test.arc_count == analysis::kMaxNormalSuccessors &&
              (graph_.Arc(test.first_arc).target.value == shared ||
               graph_.Arc({test.first_arc.value + 1}).target.value == shared);
        };
        const auto& prefix = predicates_.slots[target];
        if (prefix.HasPrefix() && matches(graph_.Successors({prefix.index}))) {
          predicates_.Add(id, target, arc, shared, Resolution::kLinear,
              {ControlId{prefix.index}, prefix.kind == Kind::kDeclaration});
          continue;
        }
        // A closed conditional prefix can be consumed as one evaluation
        // region. Its interior cannot transfer to the sibling directly.
        const auto stop = boundaries_.Join(target);
        if (stop && sites_[target].placement != ControlPrefixPlacement::kExcluded && matches(graph_.Successors({*stop}))) {
          predicates_.Add(id, target, arc, shared, Resolution::kClosed,
              {ControlId{*stop}, sites_[target].placement == ControlPrefixPlacement::kLinearDeclaration});
        } else {
          predicates_.Add(id, target, arc, shared, Resolution::kFollow);
        }
      }
    }
    predicates_.reductions.resize(predicates_.queries.size());
  }
  void RegionalPredicates() {
    const auto none = static_cast<std::uint32_t>(exit_);
    auto& first_child = predicates_.first_child;
    auto& next_child = predicates_.next_child;
    auto& nearest = predicates_.nearest;
    if (first_child.empty()) {
      first_child.resize(exit_ + 1, none);
      next_child.resize(exit_);
      nearest.resize(exit_, none);
    }
    // Only an ancestor of an unresolved prefix can affect its nearest
    // predicate, declaration or statement barrier. Link each such path
    // up to its first already-linked ancestor. The marks are borrowed
    // between CompleteFollows and Regions and cleared on the way out.
    std::uint32_t height = 0;
    constexpr std::uint8_t kQueryEntry = 2;
    while (predicates_.pending) {
      const auto entry = predicates_.TakePending();
      auto id = entry;
      height = std::max(height, regions_.Depth(id));
      while (id != exit_ && !owned_[id]) {
        owned_[id] = 1;
        const auto parent = regions_.Published(id);
        next_child[id] = first_child[parent];
        first_child[parent] = id;
        id = parent;
      }
      // The entry may already have been linked by a deeper query.
      owned_[entry] = kQueryEntry;
    }
    // Walk the induced tree once. Each query asks for the nearest ancestor
    // predicate with an arc to its shared body. Rollback slots avoid per-node
    // ancestor walks, including deep sequences of conditional value diamonds.
    // A statement-only unit (try wrapper/exit, protocol close) between the
    // evaluated node and its predicate cannot be a condition prefix: the
    // query keeps no regional predicate and planning stays ordinary.
    std::uint32_t statement_level = 0, declaration_level = 0;
    auto& stack = predicates_.stack;
    if (stack.size() <= height) stack.resize(static_cast<std::size_t>(height) + 1);
    std::uint32_t depth = 1;
    stack[0] = {none, first_child[exit_]};
    while (depth) {
      auto& frame = stack[depth - 1]; const auto id = frame.node;
      if (!frame.entered) {
        frame.entered = true;
        frame.previous_statement = statement_level;
        frame.previous_declaration = declaration_level;
        if (id < exit_) {
          const auto node = graph_.Successors({id});
          if (sites_[id].placement == ControlPrefixPlacement::kExcluded) statement_level = depth - 1;
          if (sites_[id].placement == ControlPrefixPlacement::kLinearDeclaration) declaration_level = depth - 1;
          bool abrupt = false;
          if (node.arc_count == analysis::kMaxNormalSuccessors) {
            for (std::uint8_t e = 0; e < node.arc_count; ++e) {
              const auto target = graph_.Arc({node.first_arc.value + e}).target.value;
              frame.previous[e] = nearest[target]; nearest[target] = id;
              abrupt |= suffix_[target].private_terminal;
            }
          }
          // A branch with a private abrupt arm (`if (b) return x;`) is a
          // statement, never a value selection inside a condition prefix: it
          // may be a decision's own final predicate, but no enclosing decision
          // extends across it to a later predicate.
          if (owned_[id] == kQueryEntry) {
            auto* query = predicates_.At(id);
            // An earlier proposal may have found a different predicate.
            // Rejecting this prefix must not leak its stale decision.
            query->Resolve({});
            const auto predicate = nearest[query->shared];
            if (predicate != none && (!abrupt || predicate == id)) {
              // All ancestors to the root are linked, so the existing
              // follow depth equals the predicate's DFS level.
              const auto level = regions_.Depth(predicate);
              if (statement_level <= level)
                query->Resolve({ControlId{predicate}, declaration_level > level});
            }
          }
          if (abrupt) statement_level = depth - 1;
        }
      }
      if (frame.child != none) {
        const auto child = frame.child; frame.child = next_child[child];
        Require(depth < stack.size(), Error::kResourceLimit);
        stack[depth++] = {child, first_child[child]};
      } else {
        // Clear the induced tree as it unwinds, including its virtual
        // root. Sibling links are overwritten before every subsequent use.
        first_child[id] = none;
        if (id < exit_) {
          owned_[id] = 0;
          const auto node = graph_.Successors({id});
          if (node.arc_count == analysis::kMaxNormalSuccessors) {
            for (auto e = node.arc_count; e != 0; --e) {
              const auto target = graph_.Arc({node.first_arc.value + e - 1}).target.value;
              nearest[target] = frame.previous[e - 1];
            }
          }
        }
        statement_level = frame.previous_statement;
        declaration_level = frame.previous_declaration;
        --depth;
      }
    }
  }
  void NormalPostdominators() {
    // Real all-normal-path postdominance, separate from both entry dominance
    // and the frozen lexical follow preference. Every sink reaches the virtual
    // exit; no abrupt arm is omitted. A normal/unknown port remains a port,
    // never an invented return. Standard DAG successor-LCA recurrence.
    post_.Initialize(exit_, levels_);
    for (std::size_t i = exit_; i-- > 0;) {
      const auto id = order_[i]; const auto node = graph_.Successors({id});
      auto parent = static_cast<std::uint32_t>(exit_);
      if (node.arc_count) parent = graph_.Arc(node.first_arc).target.value;
      if (node.arc_count == analysis::kMaxNormalSuccessors) {
        const auto second = graph_.Arc({node.first_arc.value + 1}).target.value;
        const bool distinct = parent != second;
        if (distinct) parent = post_.Common(parent, second);
        boundaries_.Open(id, parent, distinct);
      }
      post_.Attach(id, parent);
      // All paths pass through a real postdominator and inherit its
      // sink set. A nonterminal with only a virtual join reaches at
      // least two distinct sinks, irrespective of completion kind.
      suffix_[id].multiple_sinks = parent == exit_ ? node.arc_count != 0 : suffix_[parent].multiple_sinks;
    }
  }
  RegionalPredicate ResolveCandidate(const PredicateGraph::Query& query, std::uint32_t entry) const {
    if (query.resolution == PredicateGraph::Resolution::kClosed && !refined_)
      return {ControlId{post_.Parent(entry)},
              sites_[entry].placement == ControlPrefixPlacement::kLinearDeclaration};
    if (query.predicate.value == PredicateGraph::Query::kIdle) return {};
    return {query.predicate, query.declaration};
  }
  bool DecisionDirty(const PredicateGraph::Query& query, const RegionalPredicate& candidate,
                     const PredicateGraph::Reduction& current, std::uint32_t entry) const {
    const bool mode_changed = refined_ != previous_refinement_;
    // A linear prefix always reaches its final predicate. Only a
    // regional query can choose another predicate as follows change.
    const bool linear = query.resolution == PredicateGraph::Resolution::kLinear;
    if (!linear && (mode_changed || (changes_[entry] & kAncestryChanged))) return true;
    const auto predicate = candidate.id;
    if (!predicate) return false;
    // The ending test may have a new nested tail, or either of its
    // successors may have changed ancestry while the test kept its join.
    if (changes_[predicate->value] & kDecisionChanged) return true;
    if (!mode_changed && current.decision && current.tail.proven) {
      // A matching nested decision supplies the entire join. Its immutable
      // entry and the refinement veto cannot change in this mode. Stop at
      // the first unchanged reduction, even if a deeper arm was dirty.
      // A leaf instead depends on its two physical successor ancestries.
      if (current.tail.predicate != *predicate) return false;
      return (changes_[query.shared] | changes_[current.tail.fallback.value]) & kAncestryChanged;
    }
    const auto test = graph_.Successors({predicate->value});
    for (std::uint8_t c = 0; c < test.arc_count; ++c) {
      const auto arm = graph_.Arc({test.first_arc.value + c}).target.value;
      if (changes_[arm] & kAncestryChanged) return true;
      // This is the only refinement veto left for a linear query.
      if (mode_changed && arm != query.shared && suffix_[arm].private_terminal && !suffix_[query.shared].closed)
        return true;
    }
    return false;
  }
  // Initial reductions are built downstream first. Exclude a query
  // from later schedules only if its inputs and every nested reduction
  // are invariant across the lexical proposals. Physical single-sink
  // suffixes have no follow overrides anywhere below them.
  bool NeedsRetry(const PredicateGraph::Query& query, const RegionalPredicate& candidate,
                  const PredicateGraph::Reduction& current, ControlLink edge) const {
    using Resolution = PredicateGraph::Resolution;
    if (query.resolution == Resolution::kClosed) return true;
    // A failed follow lookup can acquire a predicate only through a
    // changed ancestry. Closed queries above can also change by mode.
    if (!candidate.id) return MutableFollow(edge.target.value);
    if (query.resolution != Resolution::kLinear || MutableFollow(edge.source.value))
      return true;
    const auto child = sites_[candidate.id->value].reduction;
    if (child && predicates_.queries[child-1].retry) return true;
    // The linear prefix always reaches its predicate. Refinement can
    // veto it only via a private abrupt fallback. Keep that dependency
    // explicit as well as any join sensitive to the enclosing task stop.
    if (!current.decision) return false;
    const auto join = current.decision->join.value;
    return !current.tail.proven || join == exit_ || suffix_[current.tail.fallback.value].private_terminal;
  }
  void Decisions() {
    // Reverse-topological path summaries cross Before/Commit and ordinary
    // linear evaluation without a suffix walk per branch. Independent roots
    // and shared predecessors stop ownership, even in a projected view.
    const bool initial = changes_.empty();
    if (predicates_.queries.empty() ||
        (!initial && predicates_.retry_head == PredicateGraph::Query::kIdle)) return;
    // A retry with identical published ancestry and no mode transition
    // cannot change any prefix or task stop. Initial discovery still
    // evaluates the full set, including purely linear queries.
    if (!initial && !changed_follow_ && refined_ == previous_refinement_ &&
        !predicates_.pending) return;
    if (refined_ && !previous_refinement_ && predicates_.crosses_region) {
      for (auto i = predicates_.retry_head; i < predicates_.queries.size(); i = predicates_.queries[i].retry) {
        auto& query = predicates_.queries[i];
        if (query.resolution == PredicateGraph::Resolution::kClosed)
          predicates_.Schedule(graph_.Arc(query.incoming).target.value, query);
      }
    }
    if (predicates_.pending) RegionalPredicates();
    // Downstream reductions precede their users. An accepted decision
    // contributes its tail in O(1), without re-walking the nested chain.
    // Each branch can own at most one query: entry has exactly one
    // incoming arc and the opposite target has at least two. The query
    // order is therefore already the reverse-topological decision order.
    // Regional discovery is finished, so query storage is stable.
    // Thread only mutable reductions in their existing dependency order.
    auto* link = &predicates_.retry_head;
    for (std::uint32_t i = initial ? 0 : *link; i < predicates_.queries.size();
         i = initial ? i + 1 : predicates_.queries[i].retry) {
      auto& query = predicates_.queries[i];
      const auto edge = graph_.Arc(query.incoming);
      const auto id = edge.source.value;
      const auto shared = query.shared;
      const auto candidate = ResolveCandidate(query, edge.target.value);
      auto& current = predicates_.reductions[i];
      if (!initial) {
        // A single-sink row skips follow publication. Its predicate
        // can still change in refined mode. Retire its old decision
        // mark here before the current reduction reaches its users.
        changes_[id] &= kAncestryChanged;
        // The same reduction can acquire a different effective join
        // when its shared arm or the containing task's stop moves.
        if (current.decision && claims_[id] &&
            ((changes_[shared] | changes_[tasks_[owners_[id].task].stop]) & kAncestryChanged))
          InvalidateClaim(id);
        if (!DecisionDirty(query, candidate, current, edge.target.value)) continue;
      }
      const auto proposal = ReduceDecision(query, candidate, edge, shared);
      if (initial) {
        current = proposal;
        if (NeedsRetry(query,candidate,current,edge)) {
          *link = i;
          query.retry = PredicateGraph::Query::kIdle;
          link = &query.retry;
        }
      } else if (current != proposal) {
        // Stop propagation at the first identical decision and tail.
        current = proposal;
        changes_[id] |= kDecisionChanged;
        changed_decision_ = true;
        InvalidateClaim(id);
      }
    }
    previous_refinement_ = refined_;
  }
  PredicateGraph::Reduction ReduceDecision(const PredicateGraph::Query& query,
      const RegionalPredicate& candidate, ControlLink edge, std::uint32_t shared) const {
    if (!candidate.id) return {};
    const auto evaluate = edge.target.value;
    const auto e = edge.successor;
    const auto predicate = *candidate.id;
    // A refined lexical follow may skip an abrupt arm. It does not prove
    // that a regional decision prefix reaches its final predicate.
    if (refined_ && post_.Common(predicate.value, evaluate) != predicate.value)
      return {};
    const auto child = graph_.Successors({predicate.value});
    if (child.arc_count != analysis::kMaxNormalSuccessors) return {};
    for (std::uint8_t c = 0; c < child.arc_count; ++c) {
      if (graph_.Arc({child.first_arc.value + c}).target.value != shared) continue;
      const auto other = graph_.Arc({child.first_arc.value + (1 - c)}).target.value;
      if (other == shared) continue;
      const auto& nested = predicates_.Reduced(predicate.value);
      const auto& tail = nested.decision;
      // Both arms participate here: the lexical early-exit choice may be
      // the shared arm itself when the other arm terminates privately.
      // Retain the actual arm LCA, or the private other entry at virtual exit.
      // A private abrupt fallback cannot become the follow of a shared
      // continuing arm with an outside entry. Keep this outer guard as
      // ordinary if/else; the inner shared terminal decision remains one
      // region. This changes factoring, never the original arcs.
      if (refined_ && suffix_[other].private_terminal && !suffix_[shared].closed) continue;
      // The child shares this exact arc iff it evaluates the opposite
      // edge. Its join already incorporates all downstream preferences.
      const bool chained = tail && tail->evaluate.value == other &&
          tail->evaluate_on_taken == (c != 0);
      const auto join = [&]() -> ControlId {
        if (chained) return tail->join;
        const auto common = regions_.Common(shared, other);
        // A normally completing shared arm cannot fall into the fallback.
        if (common == exit_ && !exits_[shared].HasNormal()) return {other};
        return {static_cast<std::uint32_t>(common)};
      }();
      if (join.value == shared) continue; // This arm is an unconditional follow, not a decision body.
      auto end = tail ? nested.tail : DecisionTail{predicate, {other}, false};
      // The leaf records the two actual targets above. At an interior
      // predicate, extend only the matching downstream proof. This bit
      // participates in reduction equality and dirty propagation.
      end.proven = indegree_[evaluate] == 1 && (!tail || (chained && nested.tail.proven));
      end.declaration |= candidate.declaration;
      return {ControlDecision{{evaluate}, e == 0, c == 0, join,
          predicate.value == evaluate ? std::nullopt : std::optional<ControlId>{predicate},
          query.resolution == PredicateGraph::Resolution::kLinear ? DecisionPrefix::kLinear : DecisionPrefix::kRegion,
          end.declaration}, end};
    }
    return {};
  }
  void IndexNormalCompletions() {
    // On the verified DAG, a path avoiding stop may end abruptly, but may not
    // escape through a normal/unknown port. Postdominate only paths reaching
    // such ports; abrupt-only successors are the meet identity. This is a
    // completion proof, not permission to duplicate shared effects: Regions
    // and the independent verifier still check every original edge and owner.
    // Build once lazily, O((V+E) log V), rather than walk a suffix per decision.
    if (!completion_ready_) {
      // All topological consumers have finished. The override sequence
      // retains their order. A mixed completion implies multiple distinct
      // sinks, while an all-normal suffix has the original postdominators.
      // Abrupt-only rows are never queried in this filtered relation.
      completion_.InitializeSubset(order_, regions_, [&](const FollowIndex::Row& row) {
        return exits_[row.node].HasNormal() && !exits_[row.node].OnlyNormal();
      });
      completion_ready_ = true;
      for (const auto& row : completion_.Overrides()) {
        const auto id = row.node;
        const auto node = graph_.Successors({id});
        std::optional<std::uint32_t> parent;
        for (std::uint8_t e = 0; e < node.arc_count; ++e) {
          const auto target = graph_.Arc({node.first_arc.value + e}).target.value;
          if (exits_[target].HasNormal()) parent = parent ?
              completion_.Common(*parent, target) : target;
        }
        const auto next = parent.value_or(static_cast<std::uint32_t>(exit_));
        completion_.Attach(id, next);
      }
    }
  }
  bool NormalCompletionReaches(std::uint32_t start, std::uint32_t stop) {
    if (!exits_[start].HasNormal()) return true;
    if (!exits_[stop].HasNormal()) return false;
    if (exits_[start].OnlyNormal()) return post_.Common(start, stop) == stop;
    IndexNormalCompletions();
    return completion_.Common(start, stop) == stop;
  }
  std::optional<std::uint32_t> InvalidPrefix(std::uint32_t id, std::uint32_t shared,
                                              const DecisionTail& tail) const {
    // Discovery established the head's physical shared target. A
    // certified tail needs no second chain walk. On a mismatch recover
    // the original precise diagnostic witness from the physical edges.
    // VerifyControlRegions still checks ownership independently.
    if (tail.proven) return {};
    auto part = id;
    while (predicates_.Decision(part)) {
      const auto& d = *predicates_.Decision(part); const auto b = graph_.Successors({part});
      if (graph_.Arc({b.first_arc.value + (d.evaluate_on_taken ? 1U : 0U)}).target.value != shared)
        return part;
      const auto predicate = d.predicate.value_or(d.evaluate).value;
      const auto p = graph_.Successors({predicate});
      if (p.arc_count != analysis::kMaxNormalSuccessors || indegree_[d.evaluate.value] != 1 ||
          graph_.Arc({p.first_arc.value + (d.shared_on_taken ? 0U : 1U)}).target.value != shared)
        return predicate;
      if (!predicates_.Decision(predicate) && (predicate != tail.predicate.value ||
          graph_.Arc({p.first_arc.value + (d.shared_on_taken ? 1U : 0U)}).target.value != tail.fallback.value))
        return predicate;
      part = predicate;
    }
    return {};
  }

  // The final predicate has two contributing arms and one is private.
  // Its shared successor has at least two physical entries, so only
  // the fallback can be private. Keep the original short circuit and
  // its evaluation sites when both arms can end at the regional cut.
  bool ReachingDecision(const ReachingConditions& reaching, std::uint32_t id,
                        std::uint32_t stop, const PredicateGraph::Reduction& reduction,
                        std::uint32_t shared) const {
    const auto old = reduction.decision->join.value;
    const auto& tail = reduction.tail;
    if (stop == exit_ || tail.declaration || (old != exit_ && old != tail.fallback.value) ||
        !reaching.PrivateJoin(tail.predicate.value, stop)) return false;
    return indegree_[shared] > 1 && dominance_.Common(id, shared) == id &&
        !InvalidPrefix(id, shared, tail);
  }

  std::uint32_t DecisionJoin(std::uint32_t id, const RegionTask& task,
                             const PredicateGraph::Reduction& reduction, std::uint32_t shared) {
    const auto old = reduction.decision->join.value;
    const auto& tail = reduction.tail;
    // The early-exit preference exposes the last fallback as a sibling of
    // all predicates. Keep a private fallback under its declaration when the
    // other arm is abrupt and the decision is already bounded by region exit.
    // Region ownership and tree flow still check all actual predecessors.
    if (task.stop == exit_ && old == tail.fallback.value &&
        exits_[shared].AllAbrupt() && suffix_[old].private_terminal) {
      if (tail.declaration) return task.stop;
      // A regional prefix may contain a lexical initializer after a
      // diamond. Only inspect mandatory sites, never a conditional arm.
      // This is a layout preference, not evidence of a declaration.
      if (has_lexical_stores_) {
        for (auto part = id; const auto& decision = predicates_.Decision(part);) {
          const auto gate = decision->predicate.value_or(decision->evaluate).value;
          if (decision->prefix == DecisionPrefix::kRegion &&
              post_.Common(decision->evaluate.value, gate) == gate) {
            for (auto site = decision->evaluate.value; site != gate && site != exit_;
                 site = post_.Parent(site)) {
              if (graph_.Node({site}).lexical_store) return task.stop;
            }
          }
          part = gate;
        }
      }
    }
    // Only a proven incompatible preference is replaced, before any ownership
    // is committed. All other decisions retain their exact old choice. Prefix
    // entry/edge evidence comes from discovery; the independent region checker
    // rechecks every edge, scope and completion, not these summary flags.
    if (task.stop == exit_ || (old != exit_ &&
        (old != tail.fallback.value || !suffix_[old].private_terminal ||
         dominance_.Common(old, task.stop) == old))) return old;
    if (old == exit_ && !NormalCompletionReaches(tail.fallback.value, task.stop)) return old;
    const auto refuse = [&](DecisionContinuationError reason, std::uint32_t witness) {
      // For this typed cause, current is the proposed arm and previous is the
      // enclosing region, not a claim that either has already acquired nodes.
      throw ControlFailure{Error::kCrossEntry, reason,
          {Location(witness), {}, {Location(shared), Location(old)}, Bounds(task),
           DecisionContinuationEvidence{Location(id), Location(tail.predicate.value), Location(shared),
               Location(tail.fallback.value), Location(old), Location(task.stop), Location(witness)}}};
    };
    const bool reaches = post_.Common(task.stop, shared) == task.stop;
    const bool completes = !reaches && regions_.Common(shared, task.stop) == task.stop &&
        NormalCompletionReaches(shared, task.stop);
    if (reaches || completes) {
      if (const auto bad = InvalidPrefix(id, shared, tail))
        refuse(DecisionContinuationError::kPrefix, *bad);
      return task.stop;
    }
    // Follow ancestry supplies a concrete reachable-stop witness, but does not
    // prove all paths reach it. Never substitute it for actual postdominance.
    if (old != exit_ && regions_.Common(shared, task.stop) == task.stop)
      refuse(DecisionContinuationError::kPostdominator, task.stop);
    return old;
  }
  ControlLocation Location(std::uint32_t id) const { return {id, ControlOriginKind::kBlock, id}; }
  ControlRegionBounds Bounds(const auto& task) const {
    return {Location(task.first), task.stop == exit_ ? std::nullopt :
        std::optional<ControlLocation>{Location(task.stop)}};
  }
  std::optional<ControlFailure> Own(std::uint32_t node, const RegionTask& task,
                                    std::optional<ControlArcId> arc, bool cursor = false) {
    if (owned_[node]) return ControlFailure{Error::kCrossEntry, ControlOwnershipError::kDuplicate,
        {Location(node), arc ? std::optional<std::uint32_t>{arc->value} : std::nullopt,
         Bounds(task), Bounds(tasks_[owners_[node].task])}};
    owned_[node] = 1;
    owners_[node] = {active_, last_owned_, pending_,
                     cursor ? static_cast<std::uint32_t>(tasks_.size()) : 0U};
    last_owned_ = node;
    ++covered_;
    return {};
  }
  std::optional<std::uint32_t> ScopedFollow(std::uint32_t id, const RegionTask& task) {
    if (scopes_.Empty()) return {};
    const auto block = graph_.Successors({id});
    if (block.arc_count != analysis::kMaxNormalSuccessors) return {};
    const auto a = graph_.Arc(block.first_arc).target.value;
    const auto b = graph_.Arc({block.first_arc.value + 1}).target.value;
    const bool taken_required = scopes_.NeedsParent(a, dominance_);
    const bool fallthrough_required = scopes_.NeedsParent(b, dominance_);
    if (taken_required == fallthrough_required) return {};
    // A closed abrupt suffix can be nested in an arm whose lexical stop
    // is unreachable. Every reachable block is dominated by this header,
    // so a stop outside its dominator subtree cannot be a continuation.
    // Keep real joins and retained decision prefixes unchanged.
    if (task.stop != exit_ && (task.retain_stop || !suffix_[id].closed ||
        !exits_[id].AllAbrupt() || dominance_.Common(id, task.stop) == id)) return {};
    const auto [follow, other] = taken_required ? std::pair{a, b} : std::pair{b, a};
    // Keep the demanded suffix in the parent scope only when it has no
    // outside execution entry and the sibling cannot fall through past it.
    // The region verifier still checks each actual prefix and exit edge.
    if (suffix_[follow].closed && exits_[other].AllAbrupt() && dominance_.Common(id, follow) == id)
      return follow;
    return {};
  }
  std::optional<ControlFailure> Regions(const ReachingConditions* reaching = nullptr,
                                        std::optional<std::uint32_t> resume = {}) {
    Require(!reaching || reaching->AppliesTo(*domain_), Error::kInvalidGraph);
    if (!resume) {
      for (const auto entry : entries_) {
        Require(entry.value < exit_, Error::kInvalidGraph);
        Schedule({entry.value, static_cast<std::uint32_t>(exit_)});
      }
    }
    while (resume || pending_) {
      if (!resume) {
        active_ = pending_ - 1;
        pending_ = tasks_[active_].previous;
      }
      // Scheduling children can relocate the backing storage.
      const auto task = tasks_[active_];
      auto cursor = resume.value_or(task.first);
      auto incoming = resume ? std::optional<ControlArcId>{} : task.incoming;
      resume.reset();
      while (cursor != task.stop && cursor != exit_) {
        const auto forced = reaching ? ReachingFollow(*reaching, cursor, task.stop) : std::nullopt;
        const auto scoped_follow = forced ? forced : ScopedFollow(cursor, task);
        const auto& reduction = predicates_.Reduced(cursor);
        const auto& candidate = reduction.decision;
        const auto block = graph_.Successors({cursor});
        const auto shared_target = candidate ? graph_.Arc({block.first_arc.value +
            (candidate->evaluate_on_taken ? 1U : 0U)}).target.value : 0;
        const auto cut = forced.value_or(task.stop);
        const bool bounded = candidate && reaching &&
            ReachingDecision(*reaching, cursor, cut, reduction, shared_target);
        const bool consider = candidate && (bounded || !forced || candidate->join.value == *forced);
        const auto decision_join = bounded ? cut : consider ? DecisionJoin(cursor, task, reduction, shared_target) : 0;
        // A continuation join equal to the shared target leaves the decision
        // with an empty shared arm, which the decision form cannot express.
        // Plan it as an ordinary conditional: an arm reaching the join is
        // omitted and the evaluated branch is planned as its own region.
        // Likewise when the join is the private terminal fallback but the
        // shared arm is not all-abrupt: its normal ports (a try's normal exit)
        // could only end inside a bounded arm, which is never a valid region.
        // Only when the shared target is the lexical follow does the ordinary
        // conditional own it exactly once, as its continuation.
        const bool decision = consider && (!scoped_follow || decision_join == *scoped_follow) &&
            decision_join != shared_target &&
            !(graph_.Kind() == ControlViewKind::kProjection && shared_target == regions_.Published(cursor) &&
              decision_join == reduction.tail.fallback.value && !exits_[shared_target].AllAbrupt());
        if (const auto failure = Own(cursor, task, incoming, true)) return failure;
        auto& node = plan_.nodes[cursor];
        if (block.arc_count == analysis::kMaxNormalSuccessors) {
          auto join = scoped_follow.value_or(regions_.Published(cursor));
          if (decision) {
            join = decision_join;
            auto part = cursor;
            const auto& first = *candidate;
            const auto shared = shared_target;
            while (true) {
              auto& planned = plan_.nodes[part];
              const auto original = part == cursor ? block : graph_.Successors({part});
              const bool taken = part == cursor ? !first.evaluate_on_taken :
                  plan_.nodes[part].arms->taken.has_value();
              planned.arms = ControlArms{taken ? std::optional<ControlId>{{shared}} : std::nullopt,
                  taken ? std::nullopt : std::optional<ControlId>{{shared}}};
              planned.decision = predicates_.Decision(part);
              if (planned.decision) planned.decision->join = {join};
              for (std::uint8_t e = 0; e < original.arc_count; ++e) {
                const auto edge = original.first_arc.value + e;
                plan_.edges[edge] = {{edge}, {part}, e == 0 ? EdgePlacement::kTaken : EdgePlacement::kFallthrough};
              }
              if (!planned.decision) {
                const auto other = graph_.Arc({original.first_arc.value + (taken ? 1U : 0U)}).target.value;
                if (other != join) {
                  if (taken) planned.arms->fallthrough = ControlId{other};
                  else planned.arms->taken = ControlId{other};
                  Schedule({other, join, false, ControlArcId{original.first_arc.value + (taken ? 1U : 0U)}});
                }
                break;
              }
              auto next = planned.decision->evaluate.value;
              incoming = ControlArcId{original.first_arc.value + (planned.decision->evaluate_on_taken ? 0U : 1U)};
              const auto predicate = planned.decision->predicate.value_or(planned.decision->evaluate).value;
              if (planned.decision->prefix == DecisionPrefix::kRegion) {
                Require(next != predicate, Error::kInvalidGraph);
                Schedule({next, predicate, true, incoming});
                next = predicate;
                incoming.reset();
              } else {
                Require(planned.decision->prefix == DecisionPrefix::kLinear, Error::kInvalidGraph);
                while (next != predicate) {
                  Require(indegree_[next] == 1, Error::kCrossEntry);
                  const auto& linear = graph_.Successors({next});
                  Require(linear.arc_count == 1, Error::kInvalidGraph);
                  if (const auto failure = Own(next, task, incoming)) return failure;
                  const auto target = graph_.Arc(linear.first_arc).target;
                  plan_.nodes[next].next = ControlId{target.value};
                  plan_.edges[linear.first_arc.value] = {{linear.first_arc.value}, {next}, EdgePlacement::kNext};
                  next = target.value; incoming = linear.first_arc;
                }
                Require(indegree_[next] == 1, Error::kCrossEntry);
              }
              if (const auto failure = Own(next, task, incoming)) return failure;
              const bool next_taken = planned.decision->shared_on_taken;
              plan_.nodes[next].arms = ControlArms{next_taken ? std::optional<ControlId>{{shared}} : std::nullopt,
                  next_taken ? std::nullopt : std::optional<ControlId>{{shared}}};
              part = next;
            }
            Schedule({shared, join, false, ControlArcId{block.first_arc.value + (first.evaluate_on_taken ? 1U : 0U)}});
            if (join != exit_ && (join != task.stop || task.retain_stop)) node.next = ControlId{join};
            cursor = join; incoming.reset();
            continue;
          }
          // Early-exit structuring: a private terminal region does not
          // force the continuing arm under another if. Compute this summary
          // once in reverse order, not with a graph walk at each guard. Keep
          // bounded-region joins and equal-depth terminal arms unchanged.
          if (join == exit_ && task.stop == exit_) {
            const auto a = graph_.Arc(block.first_arc).target.value;
            const auto b = graph_.Arc({block.first_arc.value + 1}).target.value;
            if (suffix_[a].straight_terminal != suffix_[b].straight_terminal)
              join = suffix_[a].straight_terminal ? b : a;
            else if (GuardedModuleTail(a, b)) join = a;
            else if (GuardedModuleTail(b, a)) join = b;
            else {
              using Follow = PredicateGraph::Slot::Follow;
              const auto preference = predicates_.slots[cursor].terminal_follow;
              if (preference == Follow::kFirst) join = a;
              if (preference == Follow::kSecond) join = b;
            }
          }
          ControlArms arms;
          for (std::uint8_t e = 0; e < block.arc_count; ++e) {
            const auto edge_id = block.first_arc.value + e;
            const auto& edge = graph_.Arc({edge_id});
            const bool taken = edge.kind == analysis::FlowEdgeKind::kTaken;
            plan_.edges[edge_id] = {{edge_id}, {cursor}, taken ? EdgePlacement::kTaken : EdgePlacement::kFallthrough};
            if (edge.target.value != join) {
              const ControlId child{edge.target.value};
              if (taken) arms.taken = child; else arms.fallthrough = child;
              Schedule({child.value, join, false, ControlArcId{edge_id}});
            }
          }
          node.arms = arms;
          if ((join != task.stop || task.retain_stop) && join != exit_) node.next = ControlId{join};
          cursor = join; incoming.reset();
        } else if (block.arc_count == 1) {
          const auto edge_id = block.first_arc.value;
          const auto target = graph_.Arc({edge_id}).target.value;
          const bool joins = target == task.stop;
          const bool follow = !joins || task.retain_stop;
          plan_.edges[edge_id] = {{edge_id}, {cursor}, follow ? EdgePlacement::kNext : EdgePlacement::kJoin};
          if (follow) node.next = ControlId{target};
          cursor = target; incoming = ControlArcId{edge_id};
        } else break;
      }
    }
    Require(covered_ == exit_, Error::kUncoveredBlock);
    return {};
  }
  bool refined_ = false;
  bool previous_refinement_ = false;
  bool changed_decision_ = false, changed_follow_ = false;
  bool completion_follows_ = false;
  bool selected_normal_follow_ = false;
  ControlGraphView graph_;
  std::span<const ControlId> entries_;
  std::size_t exit_;
  std::size_t levels_;
  std::span<const ControlScopeDemand> scope_demands_;
  PhaseArena scratch_;
  std::pmr::vector<std::uint8_t> roots_{&scratch_}, changes_{&scratch_};
  // Only allocated on conflicts. While owned_ is scratch for the new
  // proposal, claims_ holds the previous ownership and its dirty marks.
  std::pmr::vector<std::uint8_t> claims_{&scratch_};
  std::size_t invalidated_ = 0;
  std::optional<ControlAnalysisDomain> domain_;
  std::pmr::vector<std::uint32_t> affected_{&scratch_}, multiple_exits_{&scratch_};
  ScopeDemandIndex scopes_{&scratch_};
  ControlPlan plan_;
  std::pmr::vector<std::uint32_t> indegree_{&scratch_}, order_{&scratch_}, positions_{&scratch_};
  AncestorIndex dominance_{&scratch_}, post_{&scratch_};
  FollowIndex regions_{post_, &scratch_}, completion_{post_, &scratch_};
  ControlDependenceIndex control_{post_};
  std::pmr::vector<ControlSite> sites_{&scratch_};
  RegionTree boundaries_{dominance_, post_, sites_};
  PredicateGraph predicates_{sites_, &scratch_};
  bool completion_ready_ = false;
  bool normal_seed_ = false;
  std::pmr::vector<SuffixFacts> suffix_{&scratch_};
  // Single-sink candidates only. The later multi-exit proposal is
  // independent and never reopens the initial refinement.
  std::uint32_t shared_candidates_ = 0;
  std::pmr::vector<std::uint8_t> owned_{&scratch_};
  // Only kinds propagate. Actual transfer destinations stay in the
  // borrowed view and the original loop/exception projection mapping.
  std::pmr::vector<ControlCompletions> exits_{&scratch_};
  bool has_normal_successor_ = false;
  bool compare_terminal_heights_ = false;
  bool has_lexical_stores_ = false;
  std::pmr::vector<RegionTask> tasks_{&scratch_};
  std::pmr::vector<RegionOwner> owners_{&scratch_};
  std::size_t covered_ = 0;
  std::uint32_t pending_ = 0, active_ = 0;
  std::uint32_t last_owned_ = std::numeric_limits<std::uint32_t>::max();
};
}  // namespace abcd::analysis

namespace abcd::source {
using StructuralRecovery = analysis::MethodAnalysisContext::StructuralRecovery;
ControlPlan BuildControlSkeleton(const analysis::ValueProgram& graph,
    std::span<const ControlId> entries) {
  Require(graph.phases.empty(), Error::kInvalidGraph);
  return BuildControlSkeleton(ControlGraphView{graph}, entries);
}
ControlPlan BuildControlSkeleton(ControlGraphView graph,
    std::span<const ControlId> entries, std::span<const ControlScopeDemand> scopes) {
  return StructuralRecovery(graph, entries, scopes).Build();
}

ControlResult BuildControlPlan(
    const analysis::ValueProgram& graph) {
  return BuildControlPlan(graph, {});
}
ControlResult BuildControlPlan(
    const analysis::ValueProgram& graph,
    std::span<const ControlScopeDemand> scopes) {
  const MethodPerformanceScope performance(MethodPhase::kControl);
  try {
    const ControlId entry{0};
    bool tried_forward = false;
    const auto forward = [&] {
      tried_forward = true;
      try { return BuildForwardControl(graph, scopes); }
      catch (Error error) {
        if (error != Error::kCycle) throw;
        return BuildLoopForwardControl(graph, scopes);
      }
    };
    const auto structured = [&] {
      try {
        try {
          Require(graph.phases.empty(), Error::kInvalidGraph);
          return StructuralRecovery(ControlGraphView{graph}, {&entry, 1}, scopes).Build();
        }
        catch (Error error) {
          if (error != Error::kCycle) throw;
          return BuildLoopControl(graph, scopes);
        }
      } catch (const ControlFailure& failure) {
        try { return BuildForwardingControl(graph, failure); }
        catch (const ControlFailure& remaining) {
          try { return BuildSwitchControl(graph, remaining); }
          catch (const ControlFailure& last) {
            // Keep successful structured recovery unchanged. A verified normal
            // DAG may retain shared suffixes with lexical forward exits instead
            // of duplicating operations or discarding phi-bearing edges.
            try { return forward(); }
            catch (Error error) {
              if (error == Error::kResourceLimit || error == Error::kWorkLimit) throw;
              throw last; // Unsupported projections retain the original typed refusal.
            }
          }
        }
      }
    };
    // A raw indegree refusal or independent verification can discover
    // a second entry without an ownership witness. No witness is needed
    // for the general lexical layout. Verify it against the same graph.
    try {
      auto plan = structured();
      const auto checked = VerifyControlPlan(graph, plan);
      const auto* error = std::get_if<ControlError>(&checked);
      if (!error) return plan;
      if (*error != Error::kCrossEntry || plan.forward_regions) return *error;
    } catch (Error error) {
      if (error != Error::kCrossEntry) throw;
    }
    if (tried_forward) return Error::kCrossEntry;
    auto plan = forward();
    const auto checked = VerifyControlPlan(graph, plan);
    if (const auto* error = std::get_if<ControlError>(&checked)) return *error;
    return plan;
  } catch (ControlFailure& failure) {
    if (failure.control.decision) MapControlLocations(failure.control, [&](ControlLocation& location) {
      if (location.origin != ControlOriginKind::kBlock || location.source >= graph.blocks.size()) return;
      const auto& block = graph.blocks[location.source];
      if (!block.op_count || block.first_op.value >= graph.ops.size()) return;
      const auto& op = graph.ops[block.first_op.value];
      if (op.origin.value >= graph.origins.size()) return;
      const auto& origin = graph.origins[op.origin.value];
      location.working_pc = origin.pc; location.pc = origin.original.value_or(origin.pc);
    });
    return std::move(failure);
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
