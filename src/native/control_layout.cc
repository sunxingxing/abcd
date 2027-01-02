// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/control_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <memory_resource>
#include <stdexcept>
#include <tuple>

#include "abcd/graph/ordered_region.h"
#include "abcd/graph/predicate_graph.h"
#include "condition_values.h"
#include "normal_control.h"
#include "scalar_transfer.h"

namespace abcd::native {
std::optional<StructuredFunction::StoreRun> StructuredFunction::RepeatedStores(
    std::size_t first, std::size_t end) const {
  // A braced loop takes three lines. Keep shorter straight-line runs.
  if (open || !layout.reading_origins || layout.open_call_base || cleanups || cleanup_body ||
      !layout.address_uses.empty() || !layout.frame.accesses.empty() ||
      !layout.stateful.entry_reads.empty() || !layout.joined_fields.empty() ||
      !layout.local_dereferences.empty() || !layout.packed_words.empty() || layout.store_operand ||
      end > graph.size() || first >= end || end - first <= 3 ||
      !graph[first].operation || !graph[first + 1].operation) return {};
  const auto& store = *graph[first].operation;
  if (store.op != Op::kStore || !store.PlainDataTransfer() || !store.TransferBytes() ||
      store.memory.stack || store.memory.mode != AddressMode::kOffset ||
      layout.NamedBase(store, nullptr)) return {};
  // Displacements and runtime addresses add modulo the machine word.
  // Only the generated loop counter must be unable to wrap.
  auto displacement = static_cast<std::uint64_t>(store.displacement);
  const auto delta = static_cast<std::uint64_t>(graph[first + 1].operation->displacement) - displacement;
  if (!delta) return {};
  const bool descending = delta > INT64_MAX;
  const auto stride = descending ? 0 - delta : delta;
  const auto maximum_count = UINT64_MAX / stride;
  const auto vector_words = layout.reading_origins->NamedVectorWords(first, store);
  const auto& bindings = layout.scalars.bindings;
  auto same_source = [&](std::size_t site, unsigned reg) {
    const auto* initial = layout.scalars.PairOperand(first, reg);
    const auto* current = layout.scalars.PairOperand(site, reg);
    if (!initial || !current) return initial == current;
    return initial->producer == current->producer && initial->component == current->component;
  };
  auto site = first;
  for (; site < end && site - first < maximum_count; ++site) {
    const auto& point = graph[site];
    if (!point.operation || (site != first && point.leader) ||
        point.Word(site) != graph[first].Word(first) + (site - first)) break;
    if (!layout.points.empty()) {
      const auto& step = layout.points[site];
      if (step.transfer != Transfer::kOriginal ||
          (site != first && (step.closes || step.label || step.loop != LoopKind::kNone)))
        break;
    }
    const auto& op = *point.operation;
    if (op.op != Op::kStore || !op.PlainDataTransfer() || op.memory.stack ||
        op.memory.mode != AddressMode::kOffset || op.left != store.left ||
        op.data_view != store.data_view || op.bits != store.bits || op.dst != store.dst ||
        op.memory.bits != store.memory.bits || op.memory.pair != store.memory.pair ||
        (op.memory.pair && op.memory.second != store.memory.second) ||
        static_cast<std::uint64_t>(op.displacement) != displacement) break;
    if (!bindings.empty()) {
      const auto& b = bindings[site];
      const auto& initial = bindings[first];
      // A named field consumes its displacement internally. It cannot be
      // advanced by adding a byte offset to the physical address.
      if (b.right != initial.right || b.left != initial.left || b.accumulator != initial.accumulator ||
          b.entry_object || b.loaded_address || b.frame_write_anchor || b.loaded_field ||
          b.relative_frame_field || b.reloaded_field || b.response_field ||
          b.reading_subscript || b.HasReadingArrays()) break;
    }
    if ((!op.GeneralData() && layout.reading_origins->NamedVectorWords(site, op) != vector_words) ||
        !same_source(site, op.left) ||
        (op.GeneralData() && (!same_source(site, op.dst) ||
                              (op.memory.pair && !same_source(site, op.memory.second))))) break;
    displacement += delta;
  }
  if (site - first <= 3) return {};
  return StoreRun{site, stride, descending};
}

static auto SelectionKey(unsigned base, artifact::AddressIndex index) {
  return std::tuple{base, index.input, index.width, index.sign, index.coefficient};
}

void ControlLayout::PlanRepeatedElements(std::uint32_t mixed) {
  repeated_elements.clear();
  for (std::size_t slot = 0; slot < indexed_accesses.size(); ++slot)
    if (mixed & (1u << indexed_accesses[slot].base)) repeated_elements.push_back(slot);
  auto key = [&](std::size_t slot) {
    const auto& access = indexed_accesses[slot];
    return SelectionKey(access.base, access.index);
  };
  std::ranges::sort(repeated_elements, {}, key);
  std::size_t kept = 0;
  for (std::size_t i = 0; i < repeated_elements.size();) {
    const auto first = i++;
    const auto selection = key(repeated_elements[first]);
    while (i < repeated_elements.size() && key(repeated_elements[i]) == selection) ++i;
    if (i - first > 1) repeated_elements[kept++] = repeated_elements[first];
  }
  repeated_elements.resize(kept);
}

std::size_t ControlLayout::RepeatedElement(unsigned base, artifact::AddressIndex index) const {
  if (repeated_elements.empty()) return 0;
  const auto it = std::ranges::lower_bound(repeated_elements, SelectionKey(base, index), {},
      [&](std::size_t slot) {
        const auto& access = indexed_accesses[slot];
        return SelectionKey(access.base, access.index);
      });
  if (it == repeated_elements.end()) return 0;
  const auto& access = indexed_accesses[*it];
  return access.base == base && access.index == index ? 1 + (it - repeated_elements.begin()) : 0;
}

const FieldBaseUse* ControlLayout::FieldBaseAt(std::size_t definition) const {
  if (field_bases.empty()) return nullptr;
  const auto use = std::ranges::lower_bound(field_bases, definition, {}, &FieldBaseUse::definition);
  return use != field_bases.end() && use->definition == definition ? &*use : nullptr;
}

const SubobjectUse* ControlLayout::SubobjectAt(std::size_t site) const {
  const auto& uses = subobject_uses;
  if (uses.empty()) return nullptr;
  const auto use = std::ranges::lower_bound(uses, site, {}, &SubobjectUse::site);
  return use != uses.end() && use->site == site ? &*use : nullptr;
}

const artifact::AddressField* ControlLayout::Field(unsigned base, std::int64_t displacement,
                                                   artifact::AddressIndex index) const {
  const auto key = std::pair{base, displacement};
  const auto it = std::ranges::lower_bound(address_fields, key, {}, [](const auto& field) {
    return std::pair{field.base, field.displacement};
  });
  if (it == address_fields.end() || it->base != base || it->displacement != displacement ||
      it->index != index) return nullptr;
  return &*it;
}

namespace {
using Incoming = graph::EntryBounds;
enum class ReturnPath : unsigned char { kUnknown, kVisiting, kReturns, kOther };
struct Boundary {
  Incoming sources;
  std::size_t latch = 0;
  std::size_t test_end = 0;
  graph::Junction junction = graph::Junction::kLeaf;
  bool multiple_backedges = false;
  ReturnPath path = ReturnPath::kUnknown;
};
// A frame covers [start,end). The delimiter (else jump or loop latch)
// belongs to the frame and cannot be swallowed by a nested region.
struct Region {
  std::size_t start, end, delimiter;
  bool loop;
  Incoming entries{}, arm{};
  bool valid = true;
};

// Relative predicate polarity has already been consumed by OrientPredicate.
// Complement the normalized expression without changing any evaluation point.
void Complement(std::span<LayoutPoint> terms) {
  for (auto& leaf : terms) {
    leaf.negated = !leaf.negated;
    if (leaf.after != PredicateJoin::kLeaf)
      leaf.after = leaf.after == PredicateJoin::kAnd ? PredicateJoin::kOr : PredicateJoin::kAnd;
  }
}

ControlLayout BuildLayout(std::span<const Point> graph,
                          detail::NormalControl& control,
                          std::optional<unsigned> implicit_return = {}) {
  std::vector<Boundary> edges;
  for (std::size_t i = 0; i < graph.size(); ++i) {
    const auto& p = graph[i];
    if (!p.operation || !Branch(p.operation->op) || p.target == i + 1) continue;
    if (edges.empty()) edges.resize(graph.size());
    auto& target = edges[p.target];
    target.sources.Include({i, i});
    if (p.target <= i) {
      target.multiple_backedges = target.latch != 0;
      target.latch = i + 1;
    }
  }
  if (edges.empty()) return {};
  ControlLayout result;
  auto& layout = result.points;
  layout.resize(graph.size());
  auto forward = [&](std::size_t i) {
    const auto& p = graph[i];
    return p.operation && Branch(p.operation->op) &&
           p.operation->op != Op::kBranch && p.target > i + 1;
  };
  auto term = [&](std::size_t i) -> LayoutPoint& { return layout[i]; };
  graph::ReduceOrderedPredicates(
      graph.size(),
      [&](std::size_t i) -> std::optional<std::size_t> {
        if (forward(i)) return graph[i].target;
        return {};
      },
      [&](std::size_t first, std::size_t split) {
        return edges[split].sources.Inside(first, split);
      },
      [&](std::size_t i) -> Boundary& { return edges[i]; }, term);
  auto last_test = [&](std::size_t i) {
    return std::max(i, edges[i].test_end);
  };
  auto destination = [&](std::size_t i) { return graph[last_test(i)].target; };
  std::vector<Region> stack;
  std::vector<graph::OrderedGuard> rejected;
  // Each explicit incoming edge contributes to its innermost interval.
  // Propagate extremes to the parent even when the child was rejected.
  for (std::size_t i = 0; i <= graph.size(); ++i) {
    while (!stack.empty() && stack.back().end == i) {
      auto region = stack.back();
      stack.pop_back();
      if (region.loop) {
        if (region.arm.Inside(region.start, region.end)) {
          auto& header = layout[region.start];
          const auto& head = graph[region.start];
          if (graph[i - 1].operation->op != Op::kBranch) {
            // An early backedge bypasses the latch. Make the final test
            // explicit when no other branch needs to enter that test.
            if (edges[region.start].multiple_backedges &&
                edges[i - 1].sources.first == SIZE_MAX) {
              header.loop = LoopKind::kUnconditional;
              layout[i - 1].transfer = Transfer::kExitTest;
            } else {
              header.loop = LoopKind::kPostTest;
              layout[i - 1].transfer = Transfer::kRepeat;
              layout[i - 1].exclusive_latch = edges[i - 1].sources.first == SIZE_MAX;
            }
          } else {
            layout[i - 1].transfer = Transfer::kLoopEnd;
            if (Branch(head.operation->op) &&
                head.operation->op != Op::kBranch &&
                destination(region.start) == i) {
              header.loop = LoopKind::kPreTest;
              header.transfer = Transfer::kWhile;
            } else {
              header.loop = LoopKind::kUnconditional;
            }
          }
        }
      } else {
        // A guard may use an earlier lexical stop if the delimiter
        // transfers unconditionally to the original destination.
        const auto split = std::min(i, destination(region.start));
        if (region.valid &&
            region.arm.Inside(split == i ? region.start : split, i)) {
          layout[region.start].transfer = Transfer::kGuard;
          if (split != i) layout[split - 1].transfer = Transfer::kElse;
          ++layout[i].closes;
        } else {
          rejected.push_back({region.start, split, i});
        }
      }
      if (!stack.empty()) {
        stack.back().entries.Include(region.entries);
        stack.back().arm.Include(region.entries);
      }
    }
    if (i == graph.size()) break;
    auto limit = stack.empty() ? graph.size() : stack.back().delimiter;
    const auto latch = edges[i].latch;
    if (latch && latch <= limit) {
      limit = latch - 1;
      stack.push_back({i, latch, limit, true});
    }
    const auto incoming = edges[i].sources;
    if (!stack.empty()) {
      auto& top = stack.back();
      top.entries.Include(incoming);
      // The header admits outside entries. For else, the only explicit
      // predecessor of its first instruction was checked at discovery.
      if (i != top.start && (top.loop || i != destination(top.start)))
        top.arm.Include(incoming);
      // The closing jump still belongs to the first arm. Validate its
      // incoming edges before resetting the interval for the second arm.
      if (!top.loop && i == top.delimiter) {
        top.valid = top.arm.Inside(top.start, i);
        top.arm = {};
        top.delimiter = top.end;
      }
    }
    if (!forward(i)) continue;
    const auto start = i;
    // No interior test can be an entry, a delimiter or a backward latch.
    i = last_test(start);
    const auto split = graph[i].target;
    if (split > limit) {
      if (!stack.empty() && !stack.back().loop && split == stack.back().end &&
          i + 1 < limit && graph[limit].operation &&
          graph[limit].operation->PlainJump() &&
          control.SharesContinuation(stack.back().start, start, limit, split))
        stack.push_back({start, limit, limit, false});
      continue;
    }
    const auto& jump = graph[split - 1];
    const auto sources = edges[split].sources;
    if (jump.operation && jump.operation->op == Op::kBranch &&
        jump.target > split && jump.target <= limit &&
        sources.Inside(start, i + 1) &&
        (edges[split - 1].sources.first == SIZE_MAX ||
         (edges[split - 1].sources.Inside(i + 1, split - 1) &&
          control.OwnsJoin(start, split - 1, jump.target))))
      stack.push_back({start, jump.target, split - 1, false});
    else
      stack.push_back({start, split, split, false});
  }
  // Only the nearest enclosing loop can own an unlabelled transfer.
  // A post-test continue executes the latch predicate, not the header.
  std::vector<std::size_t> loops;
  for (std::size_t i = 0; i < graph.size(); i = last_test(i) + 1) {
    if (!loops.empty() && edges[loops.back()].latch == i) loops.pop_back();
    if (layout[i].loop != LoopKind::kNone) {
      loops.push_back(i);
    }
    const auto& p = graph[i];
    if (!p.operation || !Branch(p.operation->op) || p.target == i + 1 ||
        layout[i].transfer != Transfer::kOriginal || loops.empty())
      continue;
    const auto head = loops.back();
    const auto end = edges[head].latch;
    const auto restart =
        layout[head].loop == LoopKind::kPostTest ? end - 1 : head;
    if (destination(i) == end)
      layout[i].transfer = Transfer::kBreak;
    else if (destination(i) == restart)
      layout[i].transfer = Transfer::kContinue;
  }
  // A shared epilogue is transparent only through unconditional branches
  // and no-ops. Follow the original graph, never the proposed layout.
  // Resolve each chain once, including cycles, without a recursion stack.
  auto next = [&](std::size_t i) {
    return graph[i].operation->op == Op::kBranch ? graph[i].target : i + 1;
  };
  auto returns = [&](std::size_t start) {
    auto cursor = start;
    while (cursor < graph.size() &&
           edges[cursor].path == ReturnPath::kUnknown) {
      auto& path = edges[cursor].path;
      const auto& op = graph[cursor].operation;
      if (!op || (op->op != Op::kNop && !op->PlainJump())) {
        path = op && op->PlainReturn() && (!implicit_return || op->left == *implicit_return)
                   ? ReturnPath::kReturns : ReturnPath::kOther;
        break;
      }
      path = ReturnPath::kVisiting;
      cursor = next(cursor);
    }
    const bool done =
        cursor < graph.size() && edges[cursor].path == ReturnPath::kReturns;
    for (auto j = start;
         j < graph.size() && edges[j].path == ReturnPath::kVisiting;
         j = next(j))
      edges[j].path = done ? ReturnPath::kReturns : ReturnPath::kOther;
    return done;
  };
  bool folded = false;
  auto deferred = graph.size();
  for (std::size_t i = 0; i < graph.size(); i = last_test(i) + 1) {
    auto& step = layout[i];
    if (step.transfer == Transfer::kOriginal) {
      const auto& p = graph[i];
      if (!p.operation || !Branch(p.operation->op) || p.target == i + 1)
        continue;
      if (p.operation->op == Op::kBranch && p.target > i &&
          std::none_of(
              graph.begin() + i + 1, graph.begin() + p.target,
              [](const Point& point) { return point.operation.has_value(); })) {
        // Embedded data has no statement or control boundary.
        step.transfer = Transfer::kFallthrough;
      } else if (returns(destination(i))) {
        step.transfer = Transfer::kReturn;
        folded = true;
      } else {
        // Keep the predicate proof for scheduling. Label ownership is
        // settled only after the remaining layout candidates are known.
        deferred = std::min(deferred, i);
        if (last_test(i) != i)
          graph::OrientPredicate(i, last_test(i), false, term);
      }
      if (step.transfer != Transfer::kReturn) continue;
    }
    if (last_test(i) != i || step.transfer == Transfer::kGuard ||
        step.transfer == Transfer::kWhile)
      graph::OrientPredicate(i, last_test(i),
                             step.transfer == Transfer::kGuard ||
                                 step.transfer == Transfer::kWhile,
                             term);
    // Adjacent continues may also share a backwards target.
    if (step.transfer == Transfer::kContinue && i && !step.closes &&
        step.loop == LoopKind::kNone && edges[i].sources.first == SIZE_MAX &&
        layout[i - 1].transfer == Transfer::kContinue &&
        graph[i - 1].target == graph[i].target &&
        graph[i - 1].operation->op != Op::kBranch &&
        graph[i].operation->op != Op::kBranch)
      layout[i - 1].after = PredicateJoin::kOr;
  }
  // The incumbent owns its original instructions until a complete
  // alternative has passed edge replay. Never split an accepted predicate.
  if (deferred < graph.size()) {
    const auto plan = control.RecoverOrder(layout);
    if (!plan.empty()) {
      result.ranges.reserve(plan.size());
      for (std::size_t at = 0; at < plan.size(); ++at) {
        auto event = plan[at];
        using Kind = LayoutRange::Kind;
        using Action = graph::Structure;
        if (event.kind == Action::kLeave) {
          result.ranges.push_back({Kind::kLeave, event.block});
          continue;
        }
        bool pretest = false;
        if (event.kind == Action::kLoop) {
          if (control.LocalScope(event.block))
            result.ranges.push_back({Kind::kBeginScope, event.block});
          // A verified header with only a predicate and a direct local
          // exit can express its complementary arm as the loop condition.
          // Never move a computation prefix or an enclosing-loop exit.
          if (plan.size() - at >= 4 &&
              control.Original(event.block).instruction_count == 1 &&
              (plan[at + 1].kind == Action::kIfTaken ||
               plan[at + 1].kind == Action::kIfFallthrough) &&
              plan[at + 1].block == event.block &&
              plan[at + 2].kind == Action::kBreak &&
              plan[at + 2].block == event.block &&
              plan[at + 3].kind == Action::kEnd &&
              plan[at + 3].block == event.block) {
            event = plan[at + 1];
            at += 3;
            pretest = true;
          }
        }
        if (event.kind == Action::kLoop || event.kind == Action::kBreak ||
            event.kind == Action::kContinue) {
          result.ranges.push_back({event.kind == Action::kLoop ? Kind::kLoop
                                   : event.kind == Action::kBreak
                                       ? Kind::kBreak
                                       : Kind::kContinue});
          continue;
        }
        if (event.kind == Action::kLoopEnd) {
          // A closing loop already resumes at its header.
          if (result.ranges.back().kind == Kind::kContinue)
            result.ranges.pop_back();
          result.ranges.push_back({Kind::kEnd});
          if (control.LocalScope(event.block))
            result.ranges.push_back({Kind::kEndScope, event.block});
          continue;
        }
        if (event.kind == graph::Structure::kEnd ||
            event.kind == graph::Structure::kElse) {
          result.ranges.push_back({event.kind == graph::Structure::kEnd
                                       ? Kind::kEnd
                                       : Kind::kElse});
          continue;
        }
        const auto& block = control.Original(event.block);
        const auto test = block.first_instruction + block.instruction_count - 1;
        auto last = test;
        while (layout[last].after != PredicateJoin::kLeaf) ++last;
        result.ranges.push_back(
            {Kind::kBlock, block.first_instruction, last + 1});
        std::fill(layout.begin() + block.first_instruction,
                  layout.begin() + test, LayoutPoint{});
        if (event.kind == graph::Structure::kSequence) {
          layout[test] = {};
          if (Branch(graph[test].operation->op))
            layout[test].transfer = Transfer::kFallthrough;
        } else {
          // Reverse the whole expression by De Morgan without changing
          // grouping, evaluation order or the set of leaves evaluated.
          const bool negate = (event.kind == Action::kIfFallthrough) != pretest;
          if (layout[last].negated != negate)
            Complement(std::span{layout}.subspan(test, last - test + 1));
          for (auto j = test; j <= last; ++j) {
            auto& leaf = layout[j];
            leaf.label = false;
            leaf.closes = 0;
            leaf.loop = LoopKind::kNone;
          }
          layout[test].transfer = pretest ? Transfer::kWhile : Transfer::kGuard;
        }
      }
    }
  }
  if (result.ranges.empty() && deferred < graph.size() && folded && !rejected.empty()) {
    // Keep the physical CFG for SSA, dominance and return proofs. The
    // fallback layout alone no longer enters a folded return's epilogue.
    // Recompute extrema: removing one edge can expose another outer entry.
    for (auto& edge : edges) edge.sources = {};
    for (std::size_t first = 0; first < graph.size(); first = last_test(first) + 1) {
      const auto last = last_test(first);
      for (auto i = first; i <= last; ++i) {
        const auto& point = graph[i];
        if (!point.operation || !Branch(point.operation->op) || point.target == i + 1)
          continue;
        if (layout[first].transfer == Transfer::kReturn && point.target == graph[last].target)
          continue;
        edges[point.target].sources.Include({i, i});
      }
    }
    graph::RecheckOrderedGuards(rejected, [&](auto i) { return edges[i].sources; },
        [&](const graph::OrderedGuard& guard, bool left, bool right) {
          const auto first = guard.first, split = guard.split;
          if (!left || layout[first].transfer != Transfer::kOriginal) return;
          // Keep a terminal delimiter as a real return. The alternative
          // can then follow the guard instead of being captured by else.
          const bool paired = split < guard.end && right &&
                              layout[split - 1].transfer == Transfer::kOriginal;
          if (paired) layout[split - 1].transfer = Transfer::kElse;
          ++layout[paired ? guard.end : split].closes;
          layout[first].transfer = Transfer::kGuard;
          Complement(std::span{layout}.subspan(first, last_test(first) - first + 1));
        });
  }
  if (result.ranges.empty()) {
    // Unstructured branches must retain each original condition and target.
    for (auto i = deferred; i < graph.size(); i = last_test(i) + 1) {
      const auto& p = graph[i];
      if (layout[i].transfer != Transfer::kOriginal || !p.operation ||
          !Branch(p.operation->op) || p.target == i + 1)
        continue;
      for (auto j = i; j <= last_test(i); ++j) {
        layout[graph[j].target].label = true;
        layout[j].negated = false;
        layout[j].grouping = 0;
        layout[j].after = PredicateJoin::kLeaf;
      }
    }
  }
  return result;
}
}  // namespace

static std::span<const LocalArgument> AtCall(std::span<const LocalArgument> rows,
                                              std::size_t site) {
  auto first = std::ranges::lower_bound(rows, site, {}, &LocalArgument::site);
  auto last = first;
  while (last != rows.end() && last->site == site) ++last;
  return {first, last};
}

std::uint64_t ScalarPlan::LiteralAt(std::size_t site) const {
  if (!folded_literals.empty() && folded_literals.back().site == site)
    return folded_literals.back().value;
  const auto it = std::ranges::lower_bound(folded_literals, site, {}, &FoldedLiteral::site);
  if (it == folded_literals.end() || it->site != site)
    throw std::logic_error("missing folded scalar literal");
  return it->value;
}

std::span<const LocalArgument> ScalarPlan::ArgumentsAt(std::size_t site) const {
  return AtCall(call_arguments, site);
}

std::span<const LocalArgument> ScalarPlan::OutputsAt(std::size_t site) const {
  return AtCall(call_outputs, site);
}

bool ScalarPlan::ImmutableReadingOperand(std::uint32_t definition) const {
  if (!definition) return false;
  if (definition > bindings.size()) {
    const auto index = definition - bindings.size() - 1;
    return index < call_outputs.size() && call_outputs[index].inline_observation &&
           !call_outputs[index].joined_reply;
  }
  const auto& producer = bindings[definition - 1];
  return producer.destination == definition && producer.initialize &&
         !producer.reuse_name && !producer.inline_next;
}

std::optional<std::uint32_t> ControlLayout::ReplySite(std::uint32_t definition, unsigned reg) const {
  if (reading_calls.empty() || !scalars.ImmutableReadingOperand(definition)) return {};
  if (definition > scalars.bindings.size()) {
    const auto& snapshot = scalars.call_outputs[definition - scalars.bindings.size() - 1];
    if (snapshot.reg != reg || snapshot.deferred_reply || snapshot.definition != definition) return {};
    return snapshot.site;
  }
  const auto& producer = scalars.bindings[definition - 1];
  if (reg != reading_register || !producer.call_result_bits || producer.selected ||
      producer.entry_value || scalars.selection.phi == definition) return {};
  return definition - 1;
}

const ScalarPlan::PairRead* ScalarPlan::PairOperand(std::size_t site, unsigned reg) const {
  if (pair_reads.empty()) return nullptr;
  auto it = std::ranges::lower_bound(pair_reads, site, {}, &PairRead::site);
  for (; it != pair_reads.end() && it->site == site; ++it)
    if (it->reg == reg) return &*it;
  return nullptr;
}

namespace {
// Both result and local selections invert the lexical guard. Check the
// complete short-circuit tree against physical edges before doing so.
bool VerifySelectionGuard(const ControlLayout& layout, std::span<const Point> graph,
                          std::size_t first, std::size_t last,
                          std::vector<graph::PredicateFrame>& stack) {
  if (!layout.points[last].negated) return false;
  for (auto i = first; i <= last; ++i) {
    const auto& step = layout.points[i];
    if (!graph[i].operation || step.label || step.loop != LoopKind::kNone ||
        (i != first && step.closes))
      return false;
    const auto test = graph[i].operation->op;
    if (test != Op::kZero && test != Op::kNonzero && test != Op::kBitClear &&
        test != Op::kBitSet && test != Op::kCompareBranch)
      return false;
  }
  return graph::VerifyOrderedPredicate(
      first, last, [&](auto i) -> const LayoutPoint& { return layout.points[i]; },
      [&](auto i) { return graph::PredicateGraph<std::size_t>::Outcomes{graph[i].target, i + 1}; },
      stack);
}

// A selection produces either the return value or a single local Phi.
// Keep the shared continuation after the selection, including repeated uses.
// A dead definition has no surviving operand links. Require the same
// side-effect and binding proof for result and local selections.
bool ElidableSelectionStep(const Operation& op, const ScalarBinding& binding,
                           const RegisterRoles& roles) {
  if (binding.initialize || binding.local || binding.left || binding.right ||
      binding.destination || binding.inline_next || binding.accumulator ||
      binding.publish || binding.call_result_bits || binding.selected)
    return false;
  return op.op == Op::kNop ||
         (binding.dead && !op.flags &&
          (op.op == Op::kConstant || ScalarBinding::PlainBinary(op, roles)));
}

ScalarPlan::Selection PlanSelection(const ControlLayout& layout, std::span<const Point> graph,
                                    const RegisterRoles& roles) {
  const auto& plan = layout.scalars;
  const auto& scalar = plan.interface_facts;
  if (!scalar.result_bits || plan.constant_result || plan.extra_outputs ||
      graph.size() < 3 || graph.size() > UINT32_MAX || layout.points.size() != graph.size() ||
      !layout.ranges.empty() || layout.points.front().transfer != Transfer::kGuard ||
      (!plan.bindings.empty() && plan.bindings.size() != graph.size()) ||
      !roles.Valid() || !graph.back().operation || !graph.back().operation->PlainReturn())
    return {};
  std::size_t last = 0;
  while (last < graph.size() - 2 && layout.points[last].after != PredicateJoin::kLeaf) ++last;
  std::vector<graph::PredicateFrame> stack;
  if (last >= graph.size() - 2 || !VerifySelectionGuard(layout, graph, 0, last, stack)) return {};
  const auto split = graph[last].target;
  const auto terminal = graph.size() - 1;
  if (split <= last + 1 || split > terminal) return {};
  const bool bypass = split == terminal || layout.points[split - 1].transfer != Transfer::kElse;
  ScalarPlan::Selection selection;
  if (!bypass && (split < last + 3 || !graph[split - 1].operation ||
                  !graph[split - 1].operation->PlainJump() || graph[split - 1].operation->register_target))
    return {};
  const auto first_end = bypass ? split : split - 1;
  const auto join = bypass ? split : graph[split - 1].target;
  if ((!bypass && join <= split) || join > terminal || layout.points[join].closes != 1 ||
      !graph[join - 1].operation)
    return {};
  for (const auto& point : layout.points)
    if (point.label || point.loop != LoopKind::kNone) return {};
  auto binding_at = [&](std::size_t i) {
    return plan.bindings.empty() ? ScalarBinding{} : plan.bindings[i];
  };
  // Zero certifies an unchanged path. A failed proof has no value. Validate
  // boundaries before skipping a site, including an otherwise empty leader.
  auto path = [&](std::size_t first, std::size_t end, bool continuation,
                  std::uint32_t name) -> std::optional<std::uint32_t> {
    bool transparent = true;
    std::uint32_t prior = 0;
    for (auto i = first; i < end; ++i) {
      const auto& point = layout.points[i];
      if (!graph[i].operation || (i != first && graph[i].leader) ||
          point.transfer != Transfer::kOriginal || (point.closes && i != join))
        return std::nullopt;
      const auto& op = *graph[i].operation;
      const auto binding = binding_at(i);
      if (binding.accumulator || binding.publish || binding.call_result_bits) return std::nullopt;
      if (plan.Elided(i, op)) {
        transparent &= op.op == Op::kNop;
        if (!ElidableSelectionStep(op, binding, roles)) return std::nullopt;
        continue;
      }
      const bool initial = !continuation && !prior;
      if (op.dst != scalar.result_register || (op.bits != 32 && op.bits != 64) ||
          (!ScalarBinding::PlainBinary(op, roles) && !(initial && op.op == Op::kConstant)))
        return std::nullopt;
      if (prior) {
        const auto producer = binding_at(prior - 1);
        if (name != prior || !producer.initialize) return std::nullopt;
        if (!continuation && !producer.inline_next) selection.scoped = true;
      }
      const bool left = op.left == scalar.result_register;
      const bool right = !op.immediate && op.right == scalar.result_register;
      if ((!initial && !left && !right) || binding.left != (left ? name : 0) ||
          binding.right != (right ? name : 0))
        return std::nullopt;
      if (continuation && !prior) {
        selection.phi_use = static_cast<std::uint32_t>(i);
        selection.left = left;
        selection.right = right;
      }
      name = binding.destination;
      prior = static_cast<std::uint32_t>(i + 1);
    }
    if (!prior && !transparent) return std::nullopt;
    if (!prior) return 0;
    const auto final = binding_at(prior - 1);
    if (final.inline_next || final.initialize || ((join == terminal || continuation) && name))
      return std::nullopt;
    return prior;
  };
  const auto first = path(last + 1, first_end, false, 0);
  const auto second = path(split, join, false, 0);
  if (!first || !second || (!*first && !*second)) return {};
  const auto fallthrough = *first;
  const auto taken = *second;
  if (!fallthrough || !taken) {
    if (scalar.result_register >= 32) return {};
    const auto bit = std::uint32_t{1} << scalar.result_register;
    if (!(scalar.inputs & bit) || ((plan.ignored_inputs | plan.local_outputs) & bit)) return {};
    selection.entry_bits = scalar.wide_inputs & bit ? 64 : 32;
    selection.fallthrough_entry = !fallthrough;
  }
  const auto width = [&](std::uint32_t id) -> unsigned {
    return id ? graph[id - 1].operation->bits : selection.entry_bits;
  };
  const auto joined_bits = std::max(width(fallthrough), width(taken));
  const auto name = fallthrough ? binding_at(fallthrough - 1).destination : 0u;
  if (name != (taken ? binding_at(taken - 1).destination : 0u)) return {};
  const auto result = path(join, terminal, true, name);
  if (!result) return {};
  if (!*result) {
    if (name || joined_bits != scalar.result_bits || (selection.entry_bits && selection.entry_bits != 64))
      return {};
  } else {
    if (width(*result) != scalar.result_bits) return {};
    if (selection.entry_bits) {
      selection.phi = fallthrough ? fallthrough : taken;
    } else {
      if ((name != fallthrough && name != taken) || width(name) != joined_bits) return {};
      selection.phi = name;
    }
    selection.phi_bits = static_cast<std::uint8_t>(joined_bits);
  }
  selection.predicate_count = static_cast<std::uint32_t>(last + 1);
  selection.fallthrough_end = static_cast<std::uint32_t>(first_end);
  selection.target = static_cast<std::uint32_t>(split);
  selection.join = static_cast<std::uint32_t>(join);
  return selection;
}

// A local diamond leaves the shared continuation in the normal layout.
// Pair independent expressions by destination, never by instruction order.
std::optional<LocalSelection> LocalDiamond(const ControlLayout& layout,
                                           std::span<const Point> graph,
                                           const RegisterRoles& roles, std::uint32_t guard,
                                           std::uint32_t last,
                                           std::vector<graph::PredicateFrame>& stack,
                                           std::pmr::vector<SelectionValue>* values = nullptr) {
  const auto& steps = layout.points;
  const auto& plan = layout.scalars;
  const auto& bindings = plan.bindings;
  const ScalarBinding empty{};
  auto binding_at = [&](std::size_t i) -> const ScalarBinding& {
    return bindings.empty() ? empty : bindings[i];
  };
  const auto target = graph[last].target;
  if (target >= graph.size() || target <= std::size_t{last} + 2 ||
      steps[target - 1].transfer != Transfer::kElse ||
      !VerifySelectionGuard(layout, graph, guard, last, stack))
    return {};
  const auto& jump = graph[target - 1];
  const auto join = jump.target;
  if (!jump.operation || !jump.operation->PlainJump() || jump.operation->register_target ||
      jump.leader || steps[target - 1].label || steps[target - 1].closes ||
      join <= target || join >= graph.size() ||
      !graph[join].operation || steps[join].closes != 1)
    return {};
  // Only multi-result diamonds need a pairing table. Register masks use
  // the same domain as the scalar interface. No temporary AST is built.
  std::uint32_t outputs = 0, reads = 0, paired = 0;
  std::uint32_t slot[32];
  if (values) values->clear();
  auto match = [&](std::size_t first, std::size_t second) {
    const auto& a = binding_at(first - 1);
    const auto& b = binding_at(second - 1);
    const auto name = a.destination;
    const auto& lhs = *graph[first - 1].operation;
    const auto& rhs = *graph[second - 1].operation;
    return name == b.destination && (!name || name == first || name == second) &&
           !a.inline_next && !b.inline_next && !a.initialize && !b.initialize &&
           lhs.dst == rhs.dst && a.write_state == b.write_state &&
           (!a.write_state || (name && !plan.BodyInterface().result_bits)) &&
           (!name || graph[name - 1].operation->bits == std::max(lhs.bits, rhs.bits));
  };
  auto pair_value = [&](bool taken, std::uint32_t begin, std::uint32_t end) {
    const auto reg = graph[end - 1].operation->dst;
    const auto name = binding_at(end - 1).destination;
    if (!values || !name || reg >= 32) return false;
    const auto bit = std::uint32_t{1} << reg;
    if (!taken) {
      if (outputs & bit) return false;
      outputs |= bit;
      slot[reg] = static_cast<std::uint32_t>(values->size());
      values->push_back({name, begin, end, 0, 0});
    } else {
      if (!(outputs & bit) || (paired & bit)) return false;
      auto& value = (*values)[slot[reg]];
      if (!match(value.fallthrough_end, end)) return false;
      paired |= bit;
      value.taken_begin = begin;
      value.taken_end = end;
    }
    return true;
  };
  auto arm = [&](std::size_t begin, std::size_t end, bool taken) -> std::uint32_t {
    auto start = static_cast<std::uint32_t>(begin);
    std::uint32_t prior = 0;
    for (auto i = begin; i < end; ++i) {
      const auto& step = steps[i];
      if (!graph[i].operation || (i != begin && graph[i].leader) ||
          step.transfer != Transfer::kOriginal || step.label || step.closes ||
          step.loop != LoopKind::kNone)
        return 0;
      const auto& op = *graph[i].operation;
      const auto& binding = binding_at(i);
      if (binding.publish || binding.local || binding.call_result_bits || binding.accumulator ||
          binding.entry_value || (binding.write_state && (binding.inline_next || binding.dead)))
        return 0;
      if (plan.Elided(i, op)) {
        if (!ElidableSelectionStep(op, binding, roles)) return 0;
        continue;
      }
      if (prior && !binding_at(prior - 1).inline_next) {
        if (!pair_value(taken, start, prior)) return 0;
        start = static_cast<std::uint32_t>(i);
        prior = 0;
      }
      if ((op.bits != 32 && op.bits != 64) || op.flags || !op.GeneralData() ||
          op.dst >= roles.size || op.dst == roles.zero ||
          (!ScalarBinding::PlainBinary(op, roles) && !(op.op == Op::kConstant && !prior)))
        return 0;
      if (prior && (!binding_at(prior - 1).initialize ||
                    ((binding.left == prior) == (binding.right == prior))))
        return 0;
      if (op.op != Op::kConstant) {
        if (op.left < 32) reads |= std::uint32_t{1} << op.left;
        if (!op.immediate && op.right < 32) reads |= std::uint32_t{1} << op.right;
      }
      prior = static_cast<std::uint32_t>(i + 1);
    }
    if (prior && outputs && !pair_value(taken, start, prior)) return 0;
    return prior;
  };
  const auto first = arm(last + 1, target - 1, false);
  if (!first) return {};
  const auto second = arm(target, join, true);
  if (!second) return {};
  if (outputs) {
    // Hoisting the predicate and delaying architectural writes cannot
    // change either arm's operands. Every output must have both inputs.
    if (outputs != paired || (reads & outputs)) return {};
    return LocalSelection{guard, last, static_cast<std::uint32_t>(target),
                          static_cast<std::uint32_t>(join), values->front().name, 0, 0,
                          static_cast<std::uint32_t>(values->size())};
  }
  if (!match(first, second)) return {};
  const auto name = binding_at(first - 1).destination;
  if (!name) {
    const auto& lhs = *graph[first - 1].operation;
    const auto& rhs = *graph[second - 1].operation;
    // Both pinned writes must initialize the same output at entry. Its
    // lifetime includes every return. Only one guard can own this suffix.
    if (guard || lhs.dst >= 32 || !plan.computation.result_bits || !layout.scalar_calls.empty())
      return {};
    const auto bit = std::uint32_t{1} << lhs.dst;
    if (!(plan.local_outputs & plan.extra_outputs & bit) ||
        ((plan.computation.inputs | plan.ignored_inputs | plan.entry_constants) & bit) ||
        (std::max(lhs.bits, rhs.bits) == 64) != bool(plan.wide_local_outputs & bit))
      return {};
    for (auto i = join; i < graph.size(); ++i) {
      if (!graph[i].operation || steps[i].label) return {};
      const auto& op = *graph[i].operation;
      if (Branch(op.op) && graph[i].target < join) return {};
      if (op.dst == lhs.dst && !binding_at(i).destination && !plan.Elided(i, op))
        return {};
    }
    return LocalSelection{guard, last, static_cast<std::uint32_t>(target),
                          static_cast<std::uint32_t>(join), 0, lhs.dst};
  }
  return LocalSelection{guard, last, static_cast<std::uint32_t>(target),
                        static_cast<std::uint32_t>(join), name};
}

void PlaceLocals(ControlLayout& layout, std::span<const Point> graph,
                 const RegisterRoles& roles) {
  auto& bindings = layout.scalars.bindings;
  layout.local_selections.clear();
  layout.selection_values.clear();
  layout.local_declarations.clear();
  const auto& pairs = layout.scalars.pair_reads;
  bool place_pairs = false;
  for (const auto& read : pairs) {
    if (!read.declare_snapshot) continue;
    // Restore the SSA fallback before replanning a different layout.
    bindings[read.producer].capture_pair = true;
    place_pairs = true;
  }
  place_pairs &= !layout.reading_calls.empty() && layout.ranges.empty() &&
                 graph.size() == bindings.size() && graph.size() < UINT32_MAX;
  bool candidates = layout.scalars.output_names != 0 || place_pairs;
  bool joined = false;
  if (layout.reading_origins) layout.reading_origins->join_reads.clear();
  for (auto& output : layout.scalars.call_outputs) {
    output.inline_observation = output.deferred_reply = false;
    joined |= output.joined_reply;
  }
  for (auto& binding : bindings) {
    binding.initialize = binding.selected = false;
    binding.declares_mutable = binding.declared_in_body = false;
    if (binding.destination) binding.inline_next = false;
    candidates |= binding.destination != 0;
  }
  if (!candidates) {
    // A purely pinned web needs no binding or lexical placement table.
    if (!layout.scalars.local_outputs || !layout.ranges.empty() || graph.empty() ||
        graph.size() > UINT32_MAX || layout.points.size() != graph.size() ||
        (!bindings.empty() && bindings.size() != graph.size()) || !roles.Valid() ||
        layout.points.front().transfer != Transfer::kGuard)
      return;
    std::size_t last = 0;
    while (last < graph.size() && layout.points[last].after != PredicateJoin::kLeaf) ++last;
    std::vector<graph::PredicateFrame> stack;
    if (last < graph.size()) {
      if (auto select = LocalDiamond(layout, graph, roles, 0, static_cast<std::uint32_t>(last), stack))
        layout.local_selections.push_back(*select);
    }
    return;
  }
  if (bindings.empty() || (!layout.points.empty() && bindings.size() != layout.points.size())) return;
  // Direct calls may have local arguments in a single straight-line block.
  // No layout table is needed for such a block.
  const LayoutPoint linear{};

  struct Scope {
    std::uint32_t parent, lifetime, first = 0;
    bool closed = false;
    std::uint32_t last_label = 0;
  };
  struct Placement {
    std::uint32_t scope = UINT32_MAX;
    std::uint32_t first_write = 0;
    bool initialize = false;
    bool used = false, adjacent = false;
    std::uint8_t definitions = 0;
  };
  std::byte buffer[1024];
  std::pmr::monotonic_buffer_resource memory(buffer, sizeof(buffer));
  std::pmr::vector<Placement> names(bindings.size() + layout.scalars.output_names,
                                    Placement{}, &memory);
  // A pure reply web has the physical register at each bound use. Sink
  // its copies only when one straight-line use interval covers all reads.
  struct ReplyUse {
    std::uint32_t first = UINT32_MAX;
    unsigned writers = 0;
    bool conflict = false;
  };
  std::pmr::vector<ReplyUse> replies(&memory);
  if (joined && layout.reading_origins && layout.ranges.empty() &&
      graph.size() == bindings.size() && graph.size() < UINT32_MAX)
    replies.resize(layout.scalars.call_outputs.size());
  std::uint32_t read_site = UINT32_MAX, block_start = 0;
  std::pmr::vector<Scope> scopes(&memory);
  // Pair results do not own scalar names. Only allocate this scratch
  // when a physical-order reading view has a snapshot to discharge.
  std::pmr::vector<std::uint32_t> pair_scopes(&memory);
  if (place_pairs) pair_scopes.resize(bindings.size());
  auto pair_read = pairs.begin();
  auto flag_reads = pairs.end();
  std::uint32_t last_label = 0;
  struct Guard {
    std::uint32_t first, last, scope;
  };
  std::pmr::vector<Guard> guards(&memory);
  scopes.push_back({0, 0});
  std::uint32_t current = 0;
  auto enter = [&](bool loop) {
    const auto id = static_cast<std::uint32_t>(scopes.size());
    // A mutable Phi can carry a value between iterations. Do not restart
    // its lifetime on each iteration, even in a nested branch.
    const auto outer = scopes[current].lifetime;
    scopes.push_back({current, loop || outer != current ? outer : id});
    current = id;
  };
  auto leave = [&] {
    if (!current) return false;
    scopes[current].closed = true;
    scopes[current].last_label = last_label;
    current = scopes[current].parent;
    return true;
  };
  const bool chain = graph.size() == bindings.size() && roles.Valid();
  // Single-result helpers use PlanSelection. A stateful body may also
  // own a local Phi, even when it has no projected call interface.
  const bool local_choices = chain && layout.ranges.empty() &&
                             (layout.scalars.extra_outputs || !layout.scalars.BodyInterface().result_bits);
  auto reference = [&](std::uint32_t name, bool definition = false, bool adjacent = false,
                       std::uint32_t write = 0) {
    if (!name) return;
    if (name > bindings.size() && !replies.empty()) {
      auto& use = replies[name - bindings.size() - 1];
      if (definition) {
        use.conflict |= write != 0;  // Includes constant, copy and update bypasses.
        ++use.writers;
      } else {
        use.conflict |= read_site == UINT32_MAX || use.first < block_start;
        if (use.first == UINT32_MAX) use.first = read_site;
      }
    }
    auto& placement = names[name - 1];
    if (placement.scope == UINT32_MAX) {
      placement = {current, write, definition, !definition, false, static_cast<std::uint8_t>(definition)};
      return;
    }
    // Saturate after two definitions. A read before both writes rules out
    // a declaration at the guard, including a loop-carried dependency.
    if (definition)
      placement.definitions = placement.used || placement.definitions >= 2 ? 3 : 2;
    // Every reference counts, including calls, predicates and old
    // destinations. A second read permanently rules out substitution.
    if (!definition) {
      placement.adjacent = !placement.used && adjacent;
      placement.used = true;
    }
    // At each successive use the closest still-open ancestor of the old
    // placement is the common scope. Compress only closed parent links.
    auto& scope = placement.scope;
    if (scopes[scope].closed) placement.first_write = 0;
    if (definition || scopes[scope].closed) placement.initialize = false;
    while (scopes[scope].closed) {
      auto& parent = scopes[scope].parent;
      if (scopes[parent].closed) parent = scopes[parent].parent;
      scope = parent;
    }
  };
  auto operands = [&](const ScalarBinding& binding, std::size_t previous = 0) {
    reference(binding.left, false, binding.left == previous);
    reference(binding.right, false, binding.right == previous);
    reference(binding.accumulator);
  };
  // Joined inputs are reads at the transfer, even if the caller has no
  // proven interface. Include them in the lexical lifetime of the name.
  const auto readings = layout.reading_origins
      ? std::span<const LocalArgument>(layout.reading_origins->producers)
      : std::span<const LocalArgument>{};
  auto visit = [&](std::size_t first, std::size_t end) {
    const auto& outputs = layout.scalars.call_outputs;
    auto reading = std::ranges::lower_bound(readings, first, {}, &LocalArgument::site);
    auto output = std::ranges::lower_bound(outputs, first, {}, &LocalArgument::site);
    const auto& arguments = layout.scalars.call_arguments;
    auto argument = std::ranges::lower_bound(arguments, first, {}, &LocalArgument::site);
    std::size_t previous = 0;
    for (auto i = first; i < end; ++i) {
      const auto& point = layout.points.empty() ? linear : layout.points[i];
      // A goto can bypass an initializer even when the value is dead on
      // that edge. Keep the prologue for unstructured layouts.
      if (point.label && !place_pairs) return false;
      for (auto n = point.closes; n; --n)
        if (!leave()) return false;
      if (point.label) last_label = static_cast<std::uint32_t>(i + 1);
      if (point.loop == LoopKind::kPostTest || point.loop == LoopKind::kUnconditional)
        enter(true);
      // The trailing predicate of do/while is outside its body.
      if (point.transfer == Transfer::kRepeat && !leave()) return false;
      if (place_pairs) {
        if (bindings[i].named_pair && pair_scopes[i] != UINT32_MAX)
          pair_scopes[i] = current;
        auto use = [&](const ScalarPlan::PairRead& read) {
          auto& scope = pair_scopes[read.producer];
          if (scope != UINT32_MAX && (read.producer >= i || scopes[scope].closed))
            scope = UINT32_MAX;
        };
        // A comparison in the body may be rendered a second time in
        // the trailing condition, outside the lifetime of body locals.
        if (graph[i].leader) flag_reads = pairs.end();
        if (point.transfer == Transfer::kRepeat && flag_reads != pairs.end())
          for (auto it = flag_reads; it != pairs.end() && it->site == flag_reads->site; ++it)
            use(*it);
        if (graph[i].operation && graph[i].operation->flags)
          flag_reads = pair_read != pairs.end() && pair_read->site == i ? pair_read : pairs.end();
        while (pair_read != pairs.end() && pair_read->site == i) use(*pair_read++);
      }
      const bool contiguous = chain && i > first && !graph[i].leader && !point.closes &&
                              point.loop == LoopKind::kNone && point.transfer == Transfer::kOriginal &&
                              (layout.points.empty() ||
                               layout.points[i - 1].transfer == Transfer::kOriginal);
      if (!contiguous) previous = 0;
      if (!replies.empty()) {
        if (graph[i].leader || point.closes || point.label || point.loop != LoopKind::kNone)
          block_start = static_cast<std::uint32_t>(i);
        read_site = graph[i].operation && point.transfer == Transfer::kOriginal &&
                    point.loop == LoopKind::kNone && point.after == PredicateJoin::kLeaf
                        ? static_cast<std::uint32_t>(i) : UINT32_MAX;
      }
      operands(bindings[i], previous);
      read_site = UINT32_MAX;
      if (chain && graph[i].operation && !layout.scalars.Elided(i, *graph[i].operation))
        previous = i + 1;
      while (argument != arguments.end() && argument->site == i)
        reference((argument++)->definition);
      while (reading != readings.end() && reading->site <= i) {
        if (reading->site == i && reading->joined_input) reference(reading->definition);
        ++reading;
      }
      reference(bindings[i].destination, true, false, static_cast<std::uint32_t>(i + 1));
      while (output != outputs.end() && output->site == i) {
        reference((output++)->definition, true);
        block_start = static_cast<std::uint32_t>(i + 1);
      }
      const auto first_leaf = i;
      // All short-circuit leaves are evaluated in the enclosing scope.
      while (!layout.points.empty() && layout.points[i].after != PredicateJoin::kLeaf) {
        if (++i == end || layout.points[i].label) return false;
        previous = 0;
        operands(bindings[i]);
      }
      if (local_choices && point.transfer == Transfer::kGuard &&
          scopes[current].lifetime == current &&
          graph.size() <= UINT32_MAX)
        guards.push_back({static_cast<std::uint32_t>(first_leaf),
                          static_cast<std::uint32_t>(i), current});
      switch (point.transfer) {
        case Transfer::kElse:
          if (!leave()) return false;
          [[fallthrough]];
        case Transfer::kGuard:
        case Transfer::kWhile:
          enter(point.transfer == Transfer::kWhile);
          break;
        case Transfer::kLoopEnd:
        case Transfer::kExitTest:
          if (!leave()) return false;
          break;
        default: break;
      }
    }
    return true;
  };
  if (layout.ranges.empty()) {
    if (!visit(0, bindings.size())) return;
  } else {
    using Kind = LayoutRange::Kind;
    for (const auto& range : layout.ranges) {
      switch (range.kind) {
        case Kind::kBlock:
          if (!visit(range.first, range.end)) return;
          break;
        case Kind::kElse:
          if (!leave()) return;
          [[fallthrough]];
        case Kind::kBeginScope:
        case Kind::kLoop:
          enter(range.kind == Kind::kLoop);
          break;
        case Kind::kEndScope:
        case Kind::kEnd:
          if (!leave()) return;
          break;
        default: break;
      }
    }
  }
  if (place_pairs && pair_read == pairs.end() && !current) {
    scopes.front().last_label = last_label;
    for (const auto& read : pairs) {
      if (!read.declare_snapshot) continue;
      const auto id = pair_scopes[read.producer];
      // A jump leaving the scope cannot bypass a declaration inside it.
      if (id != UINT32_MAX && scopes[id].last_label <= read.producer + 1)
        bindings[read.producer].capture_pair = false;
    }
  }
  auto place_replies = [&] {
    if (replies.empty() || current || !layout.local_selections.empty()) return;
    auto& reads = layout.reading_origins->join_reads;
    for (std::size_t index = 0; index < replies.size(); ++index) {
      const auto& use = replies[index];
      auto& output = layout.scalars.call_outputs[index];
      if (!output.joined_reply || use.conflict || use.writers < 2 || use.first == UINT32_MAX ||
          output.definition != bindings.size() + index + 1) continue;
      reads.emplace_back(use.first, output.reg, output.definition);
      output.deferred_reply = true;
    }
    std::ranges::sort(reads, {}, [](const LocalArgument& read) {
      return std::pair{read.site, read.definition};
    });
  };
  if (last_label) return place_replies();  // Preserve the existing scalar prologue.
  std::size_t count = 0;
  bool nested = false;
  for (auto i = names.size(); i-- > 0;) {
    auto& placement = names[i];
    if (placement.scope == UINT32_MAX) continue;
    if (i >= bindings.size() && !layout.reading_calls.empty()) {
      auto& output = layout.scalars.call_outputs[i - bindings.size()];
      if (!output.joined_reply && placement.initialize && placement.definitions == 1) {
        output.inline_observation = true;
        placement.scope = UINT32_MAX;
        continue;
      }
    }
    if (i < bindings.size() && bindings[i].destination != i + 1) continue;
    if (i < bindings.size() && bindings[i].entry_value) {
      placement.scope = 0;
      placement.initialize = false;
    }
    if (i < bindings.size() && placement.initialize) {
      bindings[i].initialize = true;
      if (placement.adjacent && placement.definitions == 1 && graph[i].operation) {
        // These intervals are disjoint: each starts at a live producer
        // and stops at the next live operation within its layout range.
        auto use = i + 1;
        while (use < graph.size() && graph[use].operation &&
               layout.scalars.Elided(use, *graph[use].operation))
          ++use;
        if (use < graph.size() && graph[use].operation &&
            bindings[i].CanSubstitute(static_cast<std::uint32_t>(i + 1), bindings[use]))
          bindings[i].inline_next = ScalarBinding::CanChain(
              *graph[i].operation, *graph[use].operation, roles, bindings[use].inline_next);
      }
      continue;
    }
    // All reads (including the old destination) were visited before the
    // write. A surviving first write therefore precedes all references in
    // its still-open scope. Never restart a loop-carried lifetime.
    if (chain && layout.ranges.empty() && i < bindings.size() && !bindings[i].entry_value &&
        placement.first_write && placement.definitions > 1 && placement.used &&
        scopes[placement.scope].lifetime == placement.scope) {
      const auto site = placement.first_write - 1;
      auto& first = bindings[site];
      const auto& op = graph[site].operation;
      if (op && (layout.points.empty() || layout.points[site].transfer == Transfer::kOriginal) &&
          !first.local && !first.dead && !first.discard_result && !first.direct_return &&
          !first.call_result_bits && !first.publish && !first.entry_value &&
          detail::ScalarTransfer::Describe(*op, roles)) {
        first.declares_mutable = true;
        bindings[i].declared_in_body = true;
        continue;
      }
    }
    nested |= scopes[placement.scope].lifetime != 0;
    ++count;
  }
  std::vector<graph::PredicateFrame> stack;
  std::pmr::vector<SelectionValue> values(&memory);
  for (const auto guard : guards) {
    auto select = LocalDiamond(layout, graph, roles, guard.first, guard.last, stack, &values);
    if (!select) continue;
    auto eligible = [&](std::uint32_t name) {
      const auto& placement = names[name - 1];
      return placement.scope == guard.scope && placement.definitions == 2 && placement.used;
    };
    if (select->value_count) {
      // Commit all names together. A rejected group leaves no selected
      // bindings or side-table entries behind.
      if (!std::ranges::all_of(values, eligible, &SelectionValue::name)) continue;
      select->first_value = static_cast<std::uint32_t>(layout.selection_values.size());
      layout.selection_values.insert(layout.selection_values.end(), values.begin(), values.end());
      for (const auto& value : values) bindings[value.name - 1].selected = true;
    } else if (select->name) {
      if (!eligible(select->name)) continue;
      bindings[select->name - 1].selected = true;
    }
    layout.local_selections.push_back(*select);
  }
  place_replies();
  if (!nested) return;
  // Only nested declarations need buckets. Reuse scope as the next link.
  for (auto i = names.size(); i-- > 0;) {
    auto& placement = names[i];
    if (placement.scope == UINT32_MAX) continue;
    if (i < bindings.size() && (bindings[i].destination != i + 1 || bindings[i].initialize ||
                               bindings[i].selected || bindings[i].declared_in_body))
      continue;
    auto& head = scopes[scopes[placement.scope].lifetime].first;
    placement.scope = head;
    head = static_cast<std::uint32_t>(i + 1);
  }
  layout.local_declarations.reserve(count);
  for (std::uint32_t id = 0; id < scopes.size(); ++id)
    for (auto name = scopes[id].first; name; name = names[name - 1].scope)
      layout.local_declarations.push_back({id, name});
}

struct PredicateProof {
  using FlagInputs = PredicateCursor::FlagInputs;
  std::span<const Point> graph;
  const ControlLayout& layout;
  const RegisterRoles& roles;
  bool allow_body_local = false;
  bool needs_body = false;

  FlagInputs Resolve(std::size_t site, std::size_t last_flag_reader = SIZE_MAX,
                     FlagInputs cached = {});

  // Filter after caching. A later reader may need different flags.
  FlagInputs ForConsumer(std::size_t site, FlagInputs inputs) const {
    if (!inputs.arithmetic_site) inputs.state_inputs = 0;
    if (!inputs.result_site) return inputs;
    const auto op = graph[inputs.result_site - 1].operation->op;
    const auto& reader = *graph[site].operation;
    const bool logical = op == Op::kAnd || op == Op::kAndNot;
    const auto condition = reader.condition;
    const bool sign_or_zero = condition < 2 || condition == 4 || condition == 5;
    const bool supported = detail::UsesCarry(reader.op) ? logical :
        condition < 14 && (logical || sign_or_zero);
    if (!supported || (!inputs.result_name && inputs.arithmetic_site))
      inputs.result_name = inputs.result_site = 0;
    return inputs;
  }
};
}  // namespace

// In a single-block post-test loop every definition executes at least once.
// A mirrored scalar with a surviving declaration can publish its last value
// after the latch if no instruction observes its architectural storage.
void PlanLoopPublications(ControlLayout& layout, std::span<const Point> graph,
                          const RegisterRoles& roles) {
  auto& bindings = layout.scalars.bindings;
  if (graph.size() != bindings.size() ||
      layout.points.size() != graph.size() || graph.size() > UINT32_MAX ||
      !roles.Valid() || roles.size > 32 || layout.scalars.extra_outputs) return;
  // A single physical update must consume and define the same SSA
  // storage. Keep the flag computation in place, reading the old value.
  auto countdown = [&](std::size_t site, std::uint32_t repeated, std::size_t limit) {
    const auto& op = *graph[site].operation;
    auto& update = bindings[site];
    const auto name = update.destination;
    if (op.op != Op::kSub || !op.immediate || op.value != 1 || op.left != op.dst ||
        op.left_stack || op.right_stack || op.left_extension.width || op.distance ||
        op.dst == roles.zero || (repeated & (1u << op.dst)) || !name || name > limit ||
        update.left != name || update.local || update.initialize || update.dead ||
        update.reuse_name || update.inline_next || update.declares_mutable ||
        update.direct_return || update.discard_result) return;
    auto& owner = bindings[name - 1];
    const auto& definition = graph[name - 1].operation;
    if (!definition || definition->dst != op.dst || owner.destination != name ||
        owner.entry_value || owner.selected || owner.initialize || owner.reuse_name ||
        owner.DefinitionBits(definition->bits) != op.bits) return;
    owner.integer_role = ScalarBinding::IntegerRole::kCountdown;
    update.decrement = true;
  };
  for (std::size_t end = 0; end < graph.size(); ++end) {
    if (layout.points[end].transfer == Transfer::kWhile && graph[end].operation &&
        layout.points[end].after == PredicateJoin::kLeaf) {
      // Follow the nonzero edge in the physical graph, even when recovery
      // scheduled the header before a physically earlier body. Only a
      // straight-line body with an optional final side exit is eligible.
      const auto& test = *graph[end].operation;
      if ((test.op != Op::kZero && test.op != Op::kNonzero) ||
          layout.points[end].negated != (test.op == Op::kZero) ||
          test.left_view != RegisterView::kGeneral || test.left >= roles.size ||
          !bindings[end].left) continue;
      const auto first = test.op == Op::kZero ? end + 1 : graph[end].target;
      const auto exit = test.op == Op::kZero ? graph[end].target : end + 1;
      auto update = graph.size();
      for (auto i = first; i < graph.size(); ++i) {
        if (i == end || i == exit || !graph[i].operation || (i != first && graph[i].leader)) break;
        const auto& op = *graph[i].operation;
        if (Branch(op.op)) {
          const bool backedge = op.op == Op::kBranch ? graph[i].target == end
              : (graph[i].target == end && i + 1 == exit) ||
                (graph[i].target == exit && i + 1 == end);
          if (!backedge) break;
        } else {
          if (!detail::ScalarTransfer::Describe(op, roles) || op.destination_stack) break;
          if (op.dst == test.left) {
            if (update != graph.size() || op.bits != test.bits ||
                bindings[i].destination != bindings[end].left) break;
            update = i;
          }
          if (i + 1 != end) continue;
        }
        if (update != graph.size()) countdown(update, 0, graph.size());
        break;
      }
      continue;
    }
    if (!layout.ranges.empty()) continue;
    if (layout.points[end].transfer != Transfer::kRepeat || !graph[end].operation ||
        graph[end].leader || layout.points[end].after != PredicateJoin::kLeaf) continue;
    const auto first = graph[end].target;
    if (first >= end || layout.points[first].loop != LoopKind::kPostTest) continue;
    const auto& latch = *graph[end].operation;
    const auto predicate = detail::PredicateInputs(latch);
    if (latch.op != Op::kConditional &&
        (!predicate.count || latch.left_view != RegisterView::kGeneral)) continue;
    // Physical sites are one-based. SSA names can refer to a different
    // site when the preheader and backedge share a mutable Phi local.
    std::array<std::uint32_t, 32> latest{}, incoming{};
    std::uint32_t writes = 0, repeated = 0, excluded = 1u << roles.zero;
    std::size_t flag_writer = end;
    auto observe = [&](std::size_t i, const detail::ScalarTransfer& transfer) {
      const auto& binding = bindings[i];
      const std::uint32_t inputs[]{binding.left, binding.right, binding.accumulator};
      for (unsigned j = 0; j < transfer.count; ++j) {
        const auto reg = transfer.inputs[j];
        if (reg >= roles.size) {
          excluded = UINT32_MAX;
          break;
        }
        const auto name = inputs[j];
        if (!name || name > end || bindings[name - 1].destination != name ||
            !graph[name - 1].operation || graph[name - 1].operation->dst != reg) {
          excluded |= 1u << reg;
          continue;
        }
        if (latest[reg]) {
          if (bindings[latest[reg] - 1].destination != name) excluded |= 1u << reg;
        } else {
          // Reads before the first write must use the local that will
          // also carry the last definition around the backedge.
          if ((name > first && !bindings[name - 1].entry_value) ||
              (incoming[reg] && incoming[reg] != name)) excluded |= 1u << reg;
          incoming[reg] = name;
        }
      }
    };
    auto i = first;
    for (; i < end; ++i) {
      const auto& point = graph[i];
      if (!point.operation || (i != first && point.leader) ||
          layout.points[i].transfer != Transfer::kOriginal) break;
      const auto& op = *point.operation;
      const auto transfer = detail::ScalarTransfer::Describe(op, roles);
      if (!transfer || op.destination_stack || op.dst >= roles.size) break;
      observe(i, *transfer);
      const auto bit = 1u << op.dst;
      if (layout.stateful.named_result == i) excluded |= bit;
      latest[op.dst] = static_cast<std::uint32_t>(i + 1);
      if (op.flags) flag_writer = i;
      repeated |= writes & bit;
      writes |= bit;
    }
    if (i != end) {
      // This loop cannot defer register publication. A comparison can
      // nevertheless use an immutable body local at its original site.
      // Keep the post-test whenever its outer scope already suffices.
      auto& tail = layout.points[end];
      if (!tail.exclusive_latch || tail.label || tail.closes ||
          latch.op != Op::kConditional || latch.condition >= 14 ||
          (latch.condition >= 4 && latch.condition <= 7)) continue;
      PredicateProof proof{graph, layout, roles, true};
      const auto inputs = proof.ForConsumer(end, proof.Resolve(end));
      if (proof.needs_body && inputs.arithmetic_site && !inputs.result_site &&
          graph[inputs.arithmetic_site - 1].operation->op == Op::kSub) {
        layout.points[first].loop = LoopKind::kUnconditional;
        tail.transfer = Transfer::kExitTest;
      }
      continue;
    }
    // The exit test executes before publication, including on the last
    // iteration. A raw predicate operand must still see its register.
    observe(end, predicate);
    if (latch.op == Op::kConditional && latch.condition == 1 && flag_writer != end)
      countdown(flag_writer, repeated, end);
    if (latch.op == Op::kNonzero && latch.left < roles.size && latest[latch.left]) {
      const auto site = latest[latch.left] - 1;
      if (bindings[end].left == bindings[site].destination && latch.bits == graph[site].operation->bits)
        countdown(site, repeated, end);
    }
    // Decide per register before suppressing even one intermediate write.
    auto pending = writes & ~excluded;
    for (auto bits = pending; bits; bits &= bits - 1) {
      const unsigned reg = std::countr_zero(bits);
      const auto& last = bindings[latest[reg] - 1];
      const auto name = last.destination;
      if (!last.write_state || !name || name > end || (last.reuse_name && !last.constant_web) || last.local ||
          (incoming[reg] && incoming[reg] != name) || layout.stateful.Aliases(reg) ||
          layout.stateful.Joins(reg) || layout.load_result == reg) {
        pending &= ~(1u << reg);
        continue;
      }
      const auto& storage = bindings[name - 1];
      if (storage.destination != name || storage.initialize || storage.selected ||
          (storage.reuse_name && !storage.constant_web) || storage.local || !graph[name - 1].operation ||
          graph[name - 1].operation->dst != reg) pending &= ~(1u << reg);
    }
    if (!pending) continue;
    for (i = first; i < end; ++i) {
      auto& binding = bindings[i];
      const auto reg = graph[i].operation->dst;
      if (!(pending & (1u << reg))) continue;
      if (latest[reg] == i + 1)
        layout.loop_publications.push_back({static_cast<std::uint32_t>(end), reg, binding.destination});
      binding.write_state = false;
    }
  }
}

void PlanLocalDeclarations(ControlLayout& layout, std::span<const Point> graph,
                           const RegisterRoles& roles) {
  PlaceLocals(layout, graph, roles);
  layout.scalars.selection = PlanSelection(layout, graph, roles);
}

namespace {
// Operands here are already evaluated SSA values. In particular, a load
// contributing to a zero product still executes at its original site.
ScalarBinding::Reduction ReduceLiteral(const Operation& op, const ScalarBinding& binding,
                                       ScalarPlan& plan, std::size_t site,
                                       std::span<const Point> graph, const RegisterRoles& roles) {
  using enum ScalarBinding::Reduction;
  if ((op.flags && op.op != Op::kAdd && op.op != Op::kSub) ||
      op.symbolic_pc || (op.distance && op.op != Op::kInsert) ||
      op.left_stack || op.right_stack || op.LogicalStackWrite() ||
      !op.GeneralData() || op.left_view != RegisterView::kGeneral ||
      (op.bits != 32 && op.bits != 64) || binding.selected ||
      binding.member_address || binding.element_address || binding.carried_address ||
      binding.reuse_field_address || binding.entry_value || binding.dead)
    return kNone;
  const std::span<const ScalarBinding> bindings(plan.bindings);
  const auto prior = bindings.first(site);
  const std::uint64_t mask = op.bits == 32 ? UINT32_MAX : UINT64_MAX;
  auto literal = [&](std::uint32_t name) -> std::optional<std::uint64_t> {
    // The widest definition can occur later in physical order. Unlike
    // local copy chains, the sealed web already includes every writer.
    if (name && name <= bindings.size() && bindings[name - 1].constant_web)
      return graph[name - 1].operation->value & mask;
    if (!name || name > prior.size()) return {};
    const auto& source = prior[name - 1];
    if (!source.reuse_name) return {};
    const auto root = source.destination ? source.destination : name;
    if (!prior[root - 1].reuse_name) return {};
    const auto& producer = *graph[root - 1].operation;
    if (prior[root - 1].reduction == kZero) return 0;
    if (prior[root - 1].reduction == kLiteral) return plan.LiteralAt(root - 1) & mask;
    if (producer.op == Op::kConstant) return producer.value & mask;
    return {};
  };
  const auto lhs = literal(binding.left), rhs = literal(binding.right);
  if (!lhs && !rhs) return kNone;
  // Do not strand a pending inline expression or change its grouping.
  for (auto name : {binding.left, binding.right})
    if (name && name <= prior.size() && prior[name - 1].inline_next) return kNone;
  if (!op.flags && lhs && !op.left_extension.width && !op.right_extension.width) {
    // Count logical inputs, including a partial field's old destination.
    // A missing local name alone does not prove a unary operation.
    const auto inputs = detail::ScalarTransfer::Describe(op, roles);
    const bool binary = rhs &&
        (op.op == Op::kAdd || op.op == Op::kSub || op.op == Op::kAnd ||
         op.op == Op::kOr || op.op == Op::kXor || op.op == Op::kAndNot ||
         op.op == Op::kOrNot || op.op == Op::kXorNot);
    if (inputs && (inputs->count == 1 || binary)) {
      const auto value = detail::ScalarTransfer::Evaluate(op, *lhs, rhs.value_or(0));
      if (!value) return kZero;
      plan.folded_literals.push_back({static_cast<std::uint32_t>(site), value});
      return kLiteral;
    }
  }
  if (op.immediate || op.distance) return kNone;
  const bool left = lhs == 0, right = rhs == 0;
  if (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub) {
    const bool no_addend = op.extra == roles.zero || literal(binding.accumulator) == 0;
    if (left || right) return no_addend ? kZero : kAccumulator;
    if (op.op != Op::kMultiplyAdd || !no_addend || op.left_extension.width ||
        op.right_extension.width) return kNone;
    return lhs == 1 ? kRight : rhs == 1 ? kLeft : kNone;
  }
  if (op.left_extension.width || op.right_extension.width) return kNone;
  if (!left && !right) {
    switch (op.op) {
      case Op::kSDiv:
      case Op::kUDiv: return rhs == 1 ? kLeft : kNone;
      case Op::kAnd: return lhs == mask ? kRight : rhs == mask ? kLeft : kNone;
      case Op::kOr: return lhs == mask ? kLeft : rhs == mask ? kRight : kNone;
      case Op::kXorNot:
      case Op::kOrNot: return rhs == mask ? kLeft : kNone;
      case Op::kAndNot: return rhs == mask ? kZero : kNone;
      default: return kNone;
    }
  }
  switch (op.op) {
    case Op::kAnd:
    case Op::kSignedMultiplyHigh:
    case Op::kUnsignedMultiplyHigh:
    case Op::kUDiv:
    case Op::kSDiv:
      return kZero;
    case Op::kAdd:
    case Op::kOr:
    case Op::kXor:
      return left && right ? kZero : left ? kRight : kLeft;
    case Op::kAndNot:
      return left ? kZero : kLeft;
    case Op::kSub:
      return !right ? kNone : left ? kZero : kLeft;
    default: return kNone;
  }
}
}  // namespace

// Run after placement and address proofs. The original operand IDs still
// identify physical reads. Only the expression naming the value changes.
void PlanValueReuse(ControlLayout& layout, std::span<const Point> graph, const RegisterRoles& roles) {
  auto& bindings = layout.scalars.bindings;
  const auto& entry = layout.stateful;
  auto immutable = [](const ScalarBinding& binding) {
    return (binding.initialize || binding.local) && !binding.selected &&
           (!binding.inline_next || binding.ConstantResult()) &&
           !binding.entry_value && !binding.publish && !binding.dead &&
           !binding.direct_return && !binding.discard_result;
  };
  bool has_literal = false;
  for (std::size_t i = 0; i < bindings.size(); ++i) {
    auto& copy = bindings[i];
    has_literal |= copy.constant_web;
    // Apply the same storage decision to every writer. Register publication
    // remains per site, including the existing post-test loop placement.
    if (copy.constant_web) {
      const auto reg = graph[i].operation->dst;
      copy.reuse_name = !entry.Joins(reg) && !entry.Aliases(reg) &&
                        !(entry.named_result && reg == entry.signature.result_register);
      continue;
    }
    if (has_literal && (copy.left || copy.right) && graph[i].operation)
      copy.reduction = ReduceLiteral(*graph[i].operation, copy, layout.scalars, i, graph, roles);
    // Straight-line locals use the physical definition ID implicitly.
    if (!immutable(copy) || (copy.destination && copy.destination != i + 1) ||
        copy.carried_address || copy.member_address || copy.element_address ||
        entry.named_result == i || entry.Joins(graph[i].operation->dst)) continue;
    const auto& op = *graph[i].operation;
    if (!op.flags && copy.ConstantResult() && !entry.Aliases(op.dst)) {
      // Replace a single-use inline producer with the literal itself.
      // No earlier inline expression is pending, as checked in ReduceLiteral.
      copy.inline_next = false;
      copy.reuse_name = true;
      continue;
    }
    if (op.flags || !op.GeneralData() ||
        op.left_stack || op.right_stack || op.left_extension.width ||
        op.LogicalStackWrite() || entry.Aliases(op.dst)) continue;
    if (op.op == Op::kConstant) {
      // A literal has no register or memory dependency. Never substitute a
      // symbolic address or the storage shared by several reaching values.
      copy.reuse_name = !op.symbolic_pc && (op.bits == 32 || op.bits == 64);
      has_literal |= copy.reuse_name;
      continue;
    }
    if (!op.RegisterMove(roles.zero)) continue;
    if (copy.right) {
      // Literal width equality matters even for a W write to an X alias.
      // Mutable Phi names and helper reference outputs are never snapshots.
      if (copy.right > i) continue;
      const auto& source = bindings[copy.right - 1];
      if (!immutable(source) || (!source.reuse_name && source.destination && source.destination != copy.right) ||
          source.DefinitionBits(graph[copy.right - 1].operation->bits) != op.bits) continue;
      copy.destination = source.destination ? source.destination : copy.right;
    } else if (!entry.Reads(i, op.right) || entry.Aliases(op.right) ||
               !(entry.signature.inputs & (1u << op.right)) ||
               entry.signature.ParameterBits(op.right) != op.bits) {
      continue;
    }
    copy.reuse_name = true;
  }
}

PredicateCursor::FlagInputs PredicateCursor::Inputs(std::size_t site) {
  if (!function.layout.jump_entries.empty()) return {};
  const auto& graph = function.graph;
  if (site >= graph.size() || !graph[site].operation) return {};
  const auto op = graph[site].operation->op;
  const bool reusable = detail::Selects(op) || detail::UsesCarry(op);
  if (!reusable && op != Op::kConditional && !detail::ConditionalCompare(op)) return {};
  PredicateProof proof{graph, function.layout, roles};
  const auto result = proof.Resolve(site, last_flag_reader, cached);
  if (reusable && !graph[site].operation->flags) {
    last_flag_reader = site;
    cached = result;
  }
  return proof.ForConsumer(site, result);
}

PredicateProof::FlagInputs PredicateProof::Resolve(std::size_t site,
                                                  std::size_t last_flag_reader, FlagInputs cached) {
  const auto& bindings = layout.scalars.bindings;
  if ((!bindings.empty() && bindings.size() != graph.size()) ||
      (!layout.points.empty() && layout.points.size() != graph.size())) return {};
  const bool repeat = !layout.points.empty() && layout.points[site].transfer == Transfer::kRepeat;
  // An unbound operand in a register-state body still reads the actual
  // register. A projected argument, deferred publication or open adapter
  // cannot use this witness. Entry snapshots are proved separately below.
  const bool state = !layout.open_call_base && !layout.scalars.BodyInterface().result_bits &&
                     !layout.scalars.computation.result_bits && !layout.scalars.local_outputs &&
                     !layout.scalars.result_storage_bits && !layout.load_result &&
                     !layout.store_operand && layout.loop_publications.empty();
  auto physical = [&](unsigned reg) -> std::uint32_t {
    return state && reg < 32 && reg != roles.zero ? std::uint32_t{1} << reg : 0;
  };
  std::uint32_t changed = 0;
  // Mutable Phi storage outlives a loop by construction in
  // PlanLocalDeclarations. Only a root bucket or a proved enclosing
  // initializer can witness that lifetime at a trailing predicate.
  auto visible = [&](std::uint32_t name) {
    return !repeat || (name <= bindings.size() && bindings[name - 1].declared_in_body) ||
           layout.local_declarations.empty() ||
           std::ranges::binary_search(layout.local_declarations, std::pair{0u, name}, {},
               [](auto declaration) { return std::pair{declaration.scope, declaration.name}; });
  };
  auto overwritten = [&](std::size_t first, std::uint32_t left, std::uint32_t right = 0) {
    for (auto j = first; j < site; ++j) {
      const auto write = bindings[j].destination;
      if (write && (write == left || write == right)) return true;
    }
    return false;
  };
  // A select or carry reader can overwrite an operand without changing
  // NZCV. A cached comparison must survive the reader's own write too.
  for (auto i = site; i; ) {
    if (graph[i].leader) return {};
    if (!layout.points.empty() && (layout.points[i].label || layout.points[i].closes ||
        layout.points[i].loop != LoopKind::kNone)) return {};
    --i;
    if (!graph[i].operation) return {};
    const auto& op = *graph[i].operation;
    if (!op.flags) {
      // Preserve the access and faults at their original site. A vector
      // destination never kills the same-numbered W/X comparison input.
      // Writeback changes the address register in either bank's transfer.
      if (state && (op.PlainIntegerTransfer() ||
                    (!layout.reading_calls.empty() && op.PlainVectorTransfer()))) {
        detail::VisitTransferWrites(op, [&](unsigned reg, detail::TransferWrite) {
          changed |= physical(reg);
        });
        continue;
      }
      if (op.op != Op::kNop) changed |= physical(op.dst);
      if (state && op.op == Op::kConstant) continue;
      if (detail::Selects(op.op) || detail::UsesCarry(op.op)) {
        // Encounter the cached site along the actual predecessor chain.
        // Reordered visits work cold. A loop latch outside the body must
        // recheck the lifetime of the operands at its own lexical point.
        if (i == last_flag_reader && !repeat) {
          // Inputs and result can be killed independently, including
          // by the cached reader's own destination.
          if (cached.result_site) {
            const auto dst = graph[cached.result_site - 1].operation->dst;
            if (cached.result_name ? overwritten(i, cached.result_name) : (physical(dst) & changed))
              cached.result_name = cached.result_site = 0;
          }
          if (cached.state_inputs & changed) cached.arithmetic_site = 0;
          if (cached.arithmetic_site && !bindings.empty()) {
            const auto& source = bindings[cached.arithmetic_site - 1];
            if ((source.left || source.right) && overwritten(i, source.left, source.right))
              cached.arithmetic_site = 0;
          }
          return cached;
        }
        continue;
      }
      // Shifts on logical operands leave the flags untouched.
      if (op.op != Op::kNop && op.op != Op::kXor && op.op != Op::kOr && op.op != Op::kAnd &&
          !ScalarBinding::PlainBinary(op, roles)) return {};
      continue;
    }
    if (!op.GeneralData() || (op.bits != 32 && op.bits != 64)) return {};
    // A straight-line comparison of entry parameters need not allocate
    // scalar bindings. It still has exact entry reads at the producer.
    const auto producer = bindings.empty() ? ScalarBinding{} : bindings[i];
    FlagInputs result;
    // A physical input must survive both the producer and all intervening
    // instructions. W and X writes invalidate the same physical identity.
    auto stable = [&](unsigned reg, std::uint32_t name) {
      if (!name) {
        if (reg == roles.zero) return true;
        // A linear pair snapshot is immutable even if its architectural
        // destination has since changed or the function names its return.
        if (layout.scalars.PairOperand(i, reg)) return true;
        if (layout.stateful.Reads(i, reg)) return !layout.stateful.Aliases(reg);
        const auto bit = physical(reg);
        if (!bit || (bit & changed) || op.dst == reg || layout.stateful.Aliases(reg) ||
            layout.stateful.Joins(reg) || layout.stateful.named_result) return false;
        result.state_inputs |= bit;
        return true;
      }
      if (name > bindings.size()) {
        // The comparison already consumes this normal-edge observation.
        // The walk rejects intervening calls and scope boundaries.
        const auto ordinal = name - bindings.size() - 1;
        const auto& outputs = layout.scalars.call_outputs;
        if (!state || layout.reading_calls.empty() || ordinal >= outputs.size()) return false;
        const auto& output = outputs[ordinal];
        if (output.definition != name || output.reg != reg || output.bits < op.bits) return false;
        // A joined location has no unique writer. Its representative may
        // even follow the use in layout order. Check storage writes from
        // the flag producer itself. Loop latches require a visible root.
        if (output.joined_reply) return visible(name) && !overwritten(i, name);
        if (output.site >= i || !graph[output.site].operation ||
            graph[output.site].operation->op != Op::kCall) return false;
        if (repeat) needs_body = true;
        return !repeat || allow_body_local;
      }
      const auto& input = bindings[name - 1];
      if (input.inline_next || input.selected || input.dead || input.direct_return) return false;
      if (input.local || input.initialize) {
        if (repeat) needs_body = true;
        // A rotated block can precede its producer in the binary. PlaceLocals
        // proves a unique initializer visible at every use in emission order.
        // A raw local without that witness still requires physical order.
        const bool placed = input.initialize && input.destination == name && !layout.ranges.empty();
        return (!repeat || allow_body_local) && (name <= i || placed) && !input.entry_value &&
               (!input.reuse_name || graph[name - 1].operation->op == Op::kConstant) &&
               (!input.destination || input.destination == name);
      }
      // A mutable name identifies storage, not the site of its first
      // definition. The producer already reads it. Include its own write
      // in the interval, e.g. SUBS counter, counter, #1.
      return input.destination == name && !input.reuse_name && visible(name) &&
             !overwritten(i, name);
    };
    if (detail::HasPredicateOperands(op, state) &&
        stable(op.left, producer.left) && (op.immediate || stable(op.right, producer.right)))
      result.arithmetic_site = static_cast<std::uint32_t>(i + 1);
    const bool logical = op.op == Op::kAnd || op.op == Op::kAndNot;
    if ((!logical && op.op != Op::kAdd && op.op != Op::kSub) ||
        op.dst == roles.zero || layout.stateful.Joins(op.dst) || layout.stateful.named_result == i)
      return result;
    // A private scalar is emitted under its own site identity. Only
    // shared storage requires an explicit destination.
    auto name = producer.destination;
    if (!name && producer.local && producer.OwnsDefinition(i + 1))
      name = static_cast<std::uint32_t>(i + 1);
    if (!name && (physical(op.dst) & ~changed) &&
        !producer.discard_result && !producer.dead && !producer.inline_next &&
        !producer.selected && !producer.local && !producer.initialize && !producer.direct_return &&
        !layout.stateful.Aliases(op.dst) && !op.destination_stack)
      result.result_site = static_cast<std::uint32_t>(i + 1);
    if (!name || name > bindings.size() || producer.dead || producer.discard_result || producer.inline_next ||
        producer.selected || producer.direct_return || bindings[name - 1].reuse_name) return result;
    if (overwritten(i + 1, name) || !visible(name) ||
        (repeat && (producer.local || bindings[name - 1].initialize))) return result;
    result.result_site = static_cast<std::uint32_t>(i + 1);
    result.result_name = name;
    return result;
  }
  return {};
}

std::vector<PackedWord> PlanPackedWords(std::span<const Point> graph) {
  using enum Op;
  using enum RegisterView;
  if (graph.size() > UINT32_MAX) return {};
  // Track only definitions expressible as two words. An unsupported step
  // ends the run. No assumption about a live-in register or a later load.
  std::array<std::uint32_t, 32> current{};
  std::vector<PackedWord> rows;
  for (std::size_t i = 0; i < graph.size(); ++i) {
    const auto& point = graph[i];
    if (!point.operation || point.leader) return {};
    const auto& op = *point.operation;
    const auto site = static_cast<std::uint32_t>(i);
    if (op.dst >= current.size()) return {};
    auto& dst = current[op.dst];
    if (op.PlainVectorTransfer() && op.data_view == kVectorLow && op.bits == 64 &&
        op.memory.bits == 64 && !op.memory.pair && !op.memory.discard_result &&
        !op.memory.sign && op.memory.mode == AddressMode::kOffset) {
      if (op.op == kLoad) {
        rows.push_back({site, 0, 0});
        dst = static_cast<std::uint32_t>(rows.size());
      } else if (dst && graph[rows[dst - 1].site].operation->op == kInsertLane) {
        rows.push_back({site, dst, 0, true});
      }
      continue;
    }
    if (!op.element_bits || op.immediate || op.flags || op.indexed_right ||
        op.input_element_bits || op.lane_pattern != LanePattern::kIndependent ||
        op.left_view != kVectorFull || op.left >= current.size() || op.right >= current.size()) {
      current.fill(0);
      continue;
    }
    const bool insert = op.op == kInsertLane && op.bits == 128 && op.element_bits == 32 &&
                        op.data_view == kVectorLow && op.extra == op.dst &&
                        op.source_lane < 2 && op.destination_lane < 2;
    const bool arithmetic = op.element_bits == 32 && (op.op == kAdd || op.op == kSub);
    const bool bitwise = op.op == kXor || op.op == kAnd || op.op == kOr;
    if (!insert && !(op.data_view == kVectorFull && op.bits == 64 && (arithmetic || bitwise))) {
      current.fill(0);
      continue;
    }
    // Both operands precede the architectural write, including INS aliases.
    const auto left = insert ? dst : current[op.left];
    const auto right = current[insert ? op.left : op.right];
    dst = 0;
    if (left && right) {
      rows.push_back({site, left, right});
      dst = static_cast<std::uint32_t>(rows.size());
    }
  }
  // Only materialize producers feeding a stored lane merge. Resolve row
  // references before compaction, while indices are still stable.
  for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
    auto& row = *it;
    if (!row.required) continue;
    for (auto* input : {&row.left, &row.right}) {
      if (!*input) continue;
      auto& source = rows[*input - 1];
      source.required = true;
      *input = source.site + 1;
    }
  }
  std::erase_if(rows, [](const auto& row) { return !row.required; });
  return rows;
}

ControlLayout PlanControl(std::span<const Point> graph, std::optional<unsigned> implicit_return) {
  detail::NormalControl control(graph);
  return BuildLayout(graph, control, implicit_return);
}

bool PlanCleanupControl(CleanupPath& path) {
  detail::NormalControl control(path.graph);
  if (path.has_backward_edge && !control.AllReachResume()) return false;
  path.layout = BuildLayout(path.graph, control);
  return true;
}
}  // namespace abcd::native
