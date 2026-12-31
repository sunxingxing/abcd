// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"
#include "abcd/graph/dense_components.h"

#include <algorithm>
#include <utility>

namespace abcd::native {
void PlanOpenProgress(std::span<const Point> points, ControlLayout& layout) {
  if (points.size() != layout.points.size()) return;
  struct Transparent {
    std::span<const Point> points;
    std::size_t Size() const { return points.size(); }
    bool Includes(std::uint32_t id) const {
      const auto& op = points[id].operation;
      return op && (op->op == Op::kNop || (op->PlainJump() && !op->register_target));
    }
    std::uint32_t First(std::uint32_t id) const {
      const auto next = points[id].operation->op == Op::kNop ? id + 1 : points[id].target;
      return next < Size() ? static_cast<std::uint32_t>(next) : UINT32_MAX;
    }
    std::uint32_t Next(std::uint32_t, std::uint32_t) const { return UINT32_MAX; }
    std::uint32_t Target(std::uint32_t, std::uint32_t edge) const { return edge; }
  } view{points};
  bool candidate = false;
  for (std::size_t i = 0; i < points.size(); ++i) {
    layout.points[i].open_progress = false;
    if (points.size() <= UINT32_MAX && view.Includes(i) && points[i].target <= i &&
        points[i].operation->PlainJump() && view.Includes(points[i].target)) candidate = true;
  }
  if (!candidate) return;
  // Every vertex has at most one successor. Each cyclic component is
  // a single cycle and its highest ID must jump back into the component.
  graph::VisitDenseComponents(view, *std::pmr::get_default_resource(),
      [&](std::span<const std::uint32_t> members, bool cycle) {
        if (cycle) layout.points[*std::max_element(members.begin(), members.end())].open_progress = true;
      });
}

namespace {
// Simulate the lexical program on the existing physical instruction IDs.
// A continuation is the next observable instruction (including predicates
// and calls), a plain return, or the absence of a normal successor.
class ControlReplay {
  using Id = std::size_t;
  using Kind = LayoutRange::Kind;
  static constexpr Id none = SIZE_MAX, invalid = none - 1, returning = none - 2;
  struct Region {
    enum Tag { kThen, kElse, kLoop, kScope } tag;
    Id exit, header = none, latch = none;
    Id outer = none;
    bool post_test = false;
    // Outermost loop whose header can reach the saved exit without
    // consuming an evaluation point. none means no such path.
    Id silent_exit = none;
  };
  std::span<const Point> graph_;
  std::span<const LayoutPoint> steps_;
  std::optional<unsigned> implicit_return_;
  std::vector<Region> regions_;
  std::vector<graph::PredicateFrame> predicates_;
  std::vector<Id> redirects_;
  // Consecutive blocks cover every physical position, including leaves
  // consumed inside BranchStep. Only a gap needs a visited suffix.
  Id prefix_ = 0;
  std::vector<bool> seen_;
  Id next_ = none, loop_ = none, scope_ = none, silent_ = none;

  // Stack indices increase with nesting. A silent path from an outer
  // header is also silent from each intervening header. At a join the
  // oldest possible origin therefore represents the entire may-set.
  bool SaveExit(Id at, Id destination) {
    auto& region = regions_[at];
    if (destination != none && silent_ < at)
      region.silent_exit = std::min(region.silent_exit, silent_);
    return Merge(region.exit, destination);
  }
  bool JoinExit(const Region& region) {
    silent_ = std::min(silent_, region.silent_exit);
    return Merge(next_, region.exit);
  }

  LayoutPoint Step(Id id) const { return steps_.empty() ? LayoutPoint{} : steps_[id]; }
  Id Redirect(Id id) const {
    return graph_[id].operation->op == Op::kNop ? id + 1 : graph_[id].target;
  }
  // Collapse only no-ops and effect-free local jumps. A jump-only
  // cycle needs an explicit evaluation point in the emitted loop.
  Id KnownAnchor(Id id) const {
    if (id >= graph_.size() || !graph_[id].operation) return invalid;
    const auto& op = *graph_[id].operation;
    // Only the implicit destination can be folded into a shared return.
    // Distinct explicit operands must retain their own evaluation sites.
    if (op.PlainReturn() && (!implicit_return_ || op.left == *implicit_return_)) return returning;
    if (Step(id).open_progress && op.PlainJump() && !op.register_target) return id;
    if (op.op != Op::kNop && (!op.PlainJump() || op.register_target)) return id;
    return redirects_.empty() ? none : redirects_[id];
  }
  Id Anchor(Id id) {
    const auto known = KnownAnchor(id);
    return known == none ? ResolveChain(id) : known;
  }
  Id ResolveChain(Id id) {
    if (redirects_.empty()) redirects_.assign(graph_.size(), none);
    const auto first = id;
    Id result;
    bool linear = true;
    do {
      redirects_[id] = invalid;
      const auto next = Redirect(id);
      linear &= next == id + 1;
      id = next;
      result = KnownAnchor(id);
    } while (result == none);
    if (result == invalid) return invalid;
    // Preserve each re-entry label as a synchronization point. A
    // continue there must not bypass the following call.
    if (linear) {
      for (auto i = id; i != first;) {
        --i;
        if (!steps_.empty() && steps_[i].label) result = i;
        redirects_[i] = result;
      }
      return result;
    }
    auto pending = first;
    if (!steps_.empty()) {
      for (auto i = first; i != id; i = Redirect(i)) {
        if (!steps_[i].label) continue;
        while (pending != i) {
          redirects_[pending] = i;
          pending = Redirect(pending);
        }
        redirects_[i] = i;
        pending = Redirect(i);
      }
    }
    for (; pending != id; pending = Redirect(pending)) redirects_[pending] = result;
    return redirects_[first];
  }

  static bool Merge(Id& into, Id from) {
    if (from == invalid || into == invalid) return false;
    if (into == none) into = from;
    return from == none || into == from;
  }
  bool Alternate() {
    if (regions_.empty() || regions_.back().tag != Region::kThen) return false;
    regions_.back().tag = Region::kElse;
    std::swap(next_, regions_.back().exit);
    std::swap(silent_, regions_.back().silent_exit);
    return true;
  }
  void Loop(Id header, Id exit = none, bool post_test = false) {
    regions_.push_back({Region::kLoop, exit, header, none, loop_, post_test});
    loop_ = regions_.size() - 1;
    silent_ = std::min(silent_, loop_);
  }
  bool Close(bool loop, Id latch = none) {
    if (regions_.empty()) return false;
    const auto region = regions_.back();
    if (region.tag == Region::kScope || loop != (region.tag == Region::kLoop)) return false;
    regions_.pop_back();
    if (!loop) return JoinExit(region);
    // A synthetic backedge must not spin without consuming a physical
    // evaluation point, even if the continuation IDs happen to coincide.
    if (region.header == none || (next_ != none && silent_ != none) ||
        region.post_test != (latch != none) ||
        !Merge(next_, region.header)) return false;
    if (latch == none) latch = region.header;
    if (!Merge(latch, region.latch)) return false;
    next_ = region.exit;
    silent_ = region.silent_exit;
    loop_ = region.outer;
    return true;
  }
  bool LoopEdge(bool restart, Id destination) {
    if (loop_ == none) return false;
    auto& region = regions_[loop_];
    // A post-test continue still evaluates its physical latch. Other
    // continues transfer directly back to the header.
    if (!restart) return SaveExit(loop_, destination);
    if (destination != none && !region.post_test && silent_ != none) return false;
    return Merge(region.latch, destination);
  }
  bool Boundary(const LayoutRange& range) {
    switch (range.kind) {
      case Kind::kBlock: return Block(range.first, range.end);
      case Kind::kElse: return Alternate();
      case Kind::kEnd: return Close(!regions_.empty() && regions_.back().tag == Region::kLoop);
      case Kind::kLoop: Loop(next_); return true;
      case Kind::kBreak:
      case Kind::kContinue:
        if (!LoopEdge(range.kind == Kind::kContinue, std::exchange(next_, none))) return false;
        silent_ = none;
        return true;
      case Kind::kBeginScope:
        regions_.push_back({Region::kScope, none, range.first, none, scope_});
        scope_ = regions_.size() - 1;
        return true;
      case Kind::kEndScope:
        if (scope_ == none || scope_ + 1 != regions_.size() || regions_.back().header != range.first ||
            !JoinExit(regions_.back())) return false;
        scope_ = regions_.back().outer;
        regions_.pop_back();
        return true;
      case Kind::kLeave:
        for (auto at = scope_; at != none; at = regions_[at].outer)
          if (regions_[at].header == range.first) {
            if (!SaveExit(at, std::exchange(next_, none))) return false;
            silent_ = none;
            return true;
          }
        return false;
    }
    return false;
  }

  bool Visit(Id site) {
    if (site < prefix_) return false;
    if (seen_.empty()) return true;
    if (seen_[site - prefix_]) return false;
    seen_[site - prefix_] = true;
    return true;
  }
  bool BranchStep(Id& i, Id end, const LayoutPoint& step) {
    const auto first = i;
    const bool conditional = graph_[i].operation->op != Op::kBranch;
    if (!conditional && (!graph_[i].operation->PlainJump() || graph_[i].operation->register_target))
      return false;
    while (Step(i).after != PredicateJoin::kLeaf) {
      if (!conditional || ++i >= end || !graph_[i].operation || !Visit(i) ||
          LocalPath(graph_[i].operation->op) != ir::NormalPath::kBranch || Step(i).label)
        return false;
    }
    const auto arcs = [&](Id site) {
      return graph::PredicateGraph<Id>::Outcomes{Anchor(graph_[site].target), Anchor(site + 1)};
    };
    if (first != i && !graph::VerifyOrderedPredicate(first, i,
            [&](Id id) -> const auto& { return steps_[id]; }, arcs, predicates_)) return false;
    Id yes = Anchor(graph_[i].target), no = conditional ? Anchor(i + 1) : none;
    if (yes == invalid || no == invalid) return false;
    const auto transfer = step.transfer;
    if (first != i && transfer != Transfer::kGuard && transfer != Transfer::kWhile &&
        transfer != Transfer::kReturn && transfer != Transfer::kBreak &&
        transfer != Transfer::kContinue) return false;
    if (transfer == Transfer::kOriginal) {
      if (graph_[i].target != i + 1 && !Step(graph_[i].target).label) return false;
      // A transfer to the adjacent word emits no goto or label.
      next_ = graph_[i].target == i + 1 ? yes : no;
      if (next_ == none) silent_ = none;
      return true;
    }
    if (transfer == Transfer::kFallthrough) {
      next_ = yes;
      return !conditional || no == yes;
    }
    if (transfer == Transfer::kElse || transfer == Transfer::kLoopEnd) {
      next_ = yes;
      return !conditional && (transfer == Transfer::kElse ? Alternate() : Close(true));
    }
    if (transfer == Transfer::kRepeat || transfer == Transfer::kExitTest) {
      next_ = yes;
      return conditional && LoopEdge(false, no) &&
             Close(true, transfer == Transfer::kRepeat ? i : none);
    }
    if (conditional && Step(i).negated) std::swap(yes, no);
    if (transfer == Transfer::kGuard || transfer == Transfer::kWhile) {
      if (!conditional) return false;
      if (transfer == Transfer::kWhile) {
        Loop(first, no);
        // The predicate precedes the opening brace of a pre-test loop.
        silent_ = none;
      } else regions_.push_back({Region::kThen, no});
      next_ = yes;
      return true;
    }
    next_ = no;
    if (transfer == Transfer::kReturn) return yes == returning;
    return (transfer == Transfer::kBreak || transfer == Transfer::kContinue) &&
           LoopEdge(transfer == Transfer::kContinue, yes);
  }

  bool Block(Id first, Id end) {
    if (first >= end || end > graph_.size()) return false;
    if (seen_.empty() && first != prefix_) seen_.resize(graph_.size() - prefix_);
    for (auto i = first; i < end; ++i) {
      const auto step = Step(i);
      if (step.open_progress && (!graph_[i].operation || !graph_[i].operation->PlainJump() ||
                                 graph_[i].operation->register_target)) return false;
      for (auto n = step.closes; n; --n) if (!Close(false)) return false;
      if (!graph_[i].operation) continue;
      const auto& op = *graph_[i].operation;
      const auto here = Anchor(i);
      if (!Visit(i) || here == invalid || (next_ != none && next_ != here)) return false;
      if (step.loop == LoopKind::kPostTest || step.loop == LoopKind::kUnconditional)
        Loop(here, none, step.loop == LoopKind::kPostTest);
      if (here == i) {
        if (next_ == none && !step.label) return false;
        silent_ = none;
      }
      if (Branch(op.op)) {
        if (!BranchStep(i, end, step)) return false;
      } else {
        if (step.transfer != Transfer::kOriginal || step.after != PredicateJoin::kLeaf) return false;
        // An open replay must cover a possible ordinary reply. A closed
        // graph which pruned that continuation cannot witness this layout.
        const auto path = graph_[i].NormalControl();
        if (op.op == Op::kCall && !ir::HasNext(path)) return false;
        next_ = path == ir::NormalPath::kTerminal ? none : Anchor(i + 1);
        if (next_ == invalid) return false;
      }
    }
    if (seen_.empty() && first == prefix_) prefix_ = end;
    return true;
  }

 public:
  ControlReplay(std::span<const Point> graph, std::span<const LayoutPoint> steps,
                std::optional<unsigned> implicit_return)
      : graph_(graph), steps_(steps), implicit_return_(implicit_return) {}
  bool Verify(std::span<const LayoutRange> ranges) {
    if (graph_.empty() || (!steps_.empty() && steps_.size() != graph_.size())) return false;
    next_ = Anchor(0);
    if (ranges.empty()) {
      if (!Block(0, graph_.size())) return false;
    } else {
      for (const auto& range : ranges) if (!Boundary(range)) return false;
    }
    if (next_ != none || !regions_.empty()) return false;
    for (Id i = prefix_; i < graph_.size(); ++i) {
      if ((!seen_.empty() && seen_[i - prefix_]) || !graph_[i].operation) continue;
      const auto anchor = Anchor(i);
      if (Step(i).label || anchor == i || anchor == invalid) return false;
    }
    return true;
  }
};
}  // namespace

bool VerifyOpenControl(std::span<const Point> graph, const ControlLayout& layout,
                       std::optional<unsigned> implicit_return) {
  return ControlReplay(graph, layout.points, implicit_return).Verify(layout.ranges);
}
}  // namespace abcd::native
