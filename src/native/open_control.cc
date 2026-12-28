// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"

#include <utility>

namespace abcd::native {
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
    Id progress = 0;
  };
  std::span<const Point> graph_;
  std::span<const LayoutPoint> steps_;
  std::vector<Region> regions_;
  std::vector<graph::PredicateFrame> predicates_;
  std::vector<Id> redirects_;
  // Consecutive blocks cover every physical position, including leaves
  // consumed inside BranchStep. Only a gap needs a visited suffix.
  Id prefix_ = 0;
  std::vector<bool> seen_;
  Id next_ = none, loop_ = none, scope_ = none, progress_ = 0;

  LayoutPoint Step(Id id) const { return steps_.empty() ? LayoutPoint{} : steps_[id]; }
  Id Redirect(Id id) const {
    return graph_[id].operation->op == Op::kNop ? id + 1 : graph_[id].target;
  }
  // Collapse only no-ops and effect-free local jumps. A jump-only
  // cycle has no anchor, so it cannot acquire a finite path certificate.
  Id Anchor(Id id) {
    const auto first = id;
    Id result = invalid;
    while (id < graph_.size() && graph_[id].operation) {
      const auto& op = *graph_[id].operation;
      if (op.PlainReturn()) { result = returning; break; }
      if (op.op != Op::kNop && (!op.PlainJump() || op.register_target)) {
        result = id;
        break;
      }
      if (redirects_.empty()) redirects_.assign(graph_.size(), none);
      if (redirects_[id] != none) { result = redirects_[id]; break; }
      redirects_[id] = invalid;
      id = Redirect(id);
    }
    if (result != invalid)
      for (auto i = first; i != id; i = Redirect(i)) redirects_[i] = result;
    return result;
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
    return true;
  }
  void Loop(Id header, Id exit = none, bool post_test = false) {
    regions_.push_back({Region::kLoop, exit, header, none, loop_, post_test, progress_});
    loop_ = regions_.size() - 1;
  }
  bool Close(bool loop, Id latch = none) {
    if (regions_.empty()) return false;
    const auto region = regions_.back();
    if (region.tag == Region::kScope || loop != (region.tag == Region::kLoop)) return false;
    regions_.pop_back();
    if (!loop) return Merge(next_, region.exit);
    // A synthetic backedge must not spin without consuming a physical
    // evaluation point, even if the continuation IDs happen to coincide.
    if (region.header == none || region.progress == progress_ ||
        region.post_test != (latch != none) ||
        !Merge(next_, region.header)) return false;
    if (latch == none) latch = region.header;
    if (!Merge(latch, region.latch)) return false;
    next_ = region.exit;
    loop_ = region.outer;
    return true;
  }
  bool LoopEdge(bool restart, Id destination) {
    if (loop_ == none) return false;
    auto& region = regions_[loop_];
    return Merge(restart ? region.latch : region.exit, destination);
  }
  bool Boundary(const LayoutRange& range) {
    switch (range.kind) {
      case Kind::kBlock: return Block(range.first, range.end);
      case Kind::kElse: return Alternate();
      case Kind::kEnd: return Close(!regions_.empty() && regions_.back().tag == Region::kLoop);
      case Kind::kLoop: Loop(next_); return true;
      case Kind::kBreak:
      case Kind::kContinue: return LoopEdge(range.kind == Kind::kContinue, std::exchange(next_, none));
      case Kind::kBeginScope:
        regions_.push_back({Region::kScope, none, range.first, none, scope_});
        scope_ = regions_.size() - 1;
        return true;
      case Kind::kEndScope:
        if (scope_ == none || scope_ + 1 != regions_.size() || regions_.back().header != range.first ||
            !Merge(next_, regions_.back().exit)) return false;
        scope_ = regions_.back().outer;
        regions_.pop_back();
        return true;
      case Kind::kLeave:
        for (auto at = scope_; at != none; at = regions_[at].outer)
          if (regions_[at].header == range.first)
            return Merge(regions_[at].exit, std::exchange(next_, none));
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
        ++progress_;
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
      for (auto n = step.closes; n; --n) if (!Close(false)) return false;
      if (!graph_[i].operation) continue;
      const auto& op = *graph_[i].operation;
      const auto here = Anchor(i);
      if (!Visit(i) || here == invalid || (next_ != none && next_ != here)) return false;
      if (step.loop == LoopKind::kPostTest || step.loop == LoopKind::kUnconditional)
        Loop(here, none, step.loop == LoopKind::kPostTest);
      if (here == i) {
        if (next_ == none && !step.label) return false;
        if (step.transfer != Transfer::kWhile) ++progress_;
      }
      if (Branch(op.op)) {
        if (!BranchStep(i, end, step)) return false;
      } else {
        if (step.transfer != Transfer::kOriginal || step.after != PredicateJoin::kLeaf) return false;
        next_ = LocalPath(op.op) == ir::NormalPath::kTerminal ? none : Anchor(i + 1);
        if (next_ == invalid) return false;
      }
    }
    if (seen_.empty() && first == prefix_) prefix_ = end;
    return true;
  }

 public:
  ControlReplay(std::span<const Point> graph, std::span<const LayoutPoint> steps)
      : graph_(graph), steps_(steps) {}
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

bool VerifyOpenControl(std::span<const Point> graph, const ControlLayout& layout) {
  return ControlReplay(graph, layout.points).Verify(layout.ranges);
}
}  // namespace abcd::native
