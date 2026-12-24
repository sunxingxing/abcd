// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <memory_resource>

#include "abcd/graph/value_flow.h"
#include "abcd/ir/control_flow.h"
#include "abcd/ir/value_inputs.h"
#include "abcd/native/recover.h"
#include "condition_values.h"
#include "scalar_transfer.h"

namespace abcd::native {
namespace {
using Id = std::uint32_t;
constexpr Id absent = ir::UseChains::end;
constexpr Id unknown = 0;
constexpr Id zero = 1;

using Locations = std::uint64_t;
constexpr unsigned flags = 32;
Locations Bit(unsigned reg) { return reg <= flags ? Locations{1} << reg : 0; }

bool ReadsFlags(Op op) {
  return detail::UpdatesFlags(op) || detail::Selects(op) ||
         detail::ConditionalCompare(op) || detail::UsesCarry(op);
}

using detail::ScalarTransfer;

std::optional<ScalarTransfer> Describe(const Operation& op,
                                       const RegisterRoles& roles) {
  if (detail::UpdatesFlags(op.op)) {
    if (op.op == Op::kEvaluateFlags && op.field.width != 8 &&
        op.field.width != 16)
      return {};
    if (!detail::UsesFlagSource(op.op)) return ScalarTransfer{};
    if (op.left >= roles.size) return {};
    return ScalarTransfer{op.left, 0, 1};
  }
  if (!ReadsFlags(op.op)) return ScalarTransfer::Describe(op, roles);
  if (!op.GeneralData() || op.left_view != RegisterView::kGeneral ||
      (op.bits != 32 && op.bits != 64) || op.condition >= 16 ||
      op.left >= roles.size ||
      (op.immediate ? !detail::ConditionalCompare(op.op)
                    : op.right >= roles.size))
    return {};
  return ScalarTransfer{op.left, op.right, op.immediate ? 1u : 2u};
}

// A value can lose precision but cannot regain it in this immutable view.
// Pending is distinct from an unknown input on a reachable path.
enum class Kind : unsigned char { kPending, kExact, kUnknown };
struct Fact {
  std::uint64_t bits = 0;
  Kind kind = Kind::kPending;
  bool Merge(Fact input, bool flag_set = false) {
    if (flag_set && kind == Kind::kExact && input.kind == Kind::kExact) {
      const auto old = bits;
      bits |= input.bits;
      return bits != old;
    }
    if (kind == Kind::kUnknown || input.kind == Kind::kPending) return false;
    if (kind == Kind::kPending)
      *this = input;
    else if (input.kind == Kind::kUnknown || input.bits != bits)
      kind = Kind::kUnknown;
    else
      return false;
    return true;
  }
};

struct Definition {
  Fact fact;
  // The first use indexes the original ordered operand occurrences.
  Id first_use = absent;
  bool flag_set = false;
  const Operation* transform = nullptr;
};
struct Incoming {
  ir::EdgeId edge;
  Id next;
};
struct Phi {
  Id block;
  unsigned reg;
  Id value;
};
struct Use {
  Id definition;
  Id consumer;
};
struct Read {
  std::size_t instruction;
  Id value;
};

// Build the register slice used for addressing after all indirect edges
// are resolved. The ABI consumes immutable results, not a register file
// copied at every worklist step.
class RegisterValues {
 public:
  RegisterValues(const Flow& flow, const RegisterRoles& roles)
      : flow_(flow), roles_(roles) {}

  StackIndexFacts Run() {
    SelectRegisters();
    if (!tracked_) return {};
    const auto width = std::popcount(tracked_);
    if (flow_.leaders >= absent || flow_.leaders > outgoing_.max_size() / width)
      throw std::length_error("register projection overflow");
    outgoing_.assign(flow_.leaders * width, absent);
    first_.assign(flow_.leaders, absent);
    Define({0, Kind::kUnknown});
    Define({0, Kind::kExact});
    Lift();
    Seal();
    Solve();
    StackIndexFacts result;
    result.reads.reserve(reads_.size());
    for (const auto& read : reads_) {
      const auto fact = values_[read.value].fact;
      if (fact.kind == Kind::kExact)
        result.reads.push_back({read.instruction, fact.bits});
    }
    return result;
  }

 private:
  void SelectRegisters() {
    tracked_ = flow_.stack_indices & ~Bit(roles_.zero);
    if (!tracked_) return;
    // Include both operands transitively, even across later backedges.
    std::array<Locations, flags + 1> dependencies{};
    for (const auto& point : flow_.graph) {
      if (!point.operation) continue;
      const auto& op = *point.operation;
      const auto transfer = Describe(op, roles_);
      if (!transfer || !transfer->count) continue;
      auto sources = Bit(transfer->first);
      if (transfer->count == 2) sources |= Bit(transfer->second);
      if (ReadsFlags(op.op)) sources |= Bit(flags);
      sources &= ~Bit(roles_.zero);
      if (op.dst < roles_.size && op.dst != roles_.zero)
        dependencies[op.dst] |= sources;
      if (op.flags) dependencies[flags] |= sources;
    }
    auto pending = tracked_;
    while (pending) {
      const auto sources = dependencies[std::countr_zero(pending)];
      pending &= pending - 1;
      pending |= sources & ~tracked_;
      tracked_ |= sources;
    }
  }

  Id Define(Fact fact = {}, const Operation* transform = nullptr,
            bool flag_set = false) {
    if (values_.size() >= absent)
      throw std::length_error("register value overflow");
    const auto id = static_cast<Id>(values_.size());
    values_.push_back(
        {fact, static_cast<Id>(uses_.size()), flag_set, transform});
    return id;
  }

  Id& Slot(Id block, unsigned reg) {
    return outgoing_[std::size_t{block} * std::popcount(tracked_) +
                     std::popcount(tracked_ & (Bit(reg) - 1))];
  }
  Id ReadValue(Id block, unsigned reg) {
    if (reg == roles_.zero) return zero;
    if (!(tracked_ & Bit(reg))) return unknown;
    auto& slot = Slot(block, reg);
    if (slot == absent) {
      slot = Define({}, nullptr, reg == flags);
      phis_.push_back({block, reg, slot});
    }
    return slot;
  }

  void Edge(Id source, Id ordinal, std::size_t index) {
    const auto target = flow_.graph[index].leader;
    if (incoming_.size() >= absent)
      throw std::length_error("register edge overflow");
    incoming_.push_back({{{source}, ordinal}, first_[target]});
    first_[target] = static_cast<Id>(incoming_.size() - 1);
  }

  void Lift() {
    Id block = 0;
    const auto& points = flow_.graph;
    for (std::size_t i = 0; i < points.size(); ++i) {
      const auto& point = points[i];
      if (!point.operation) continue;
      if (point.leader) block = static_cast<Id>(point.leader);
      const auto& op = *point.operation;
      if (op.memory.stack && op.memory.Indexed() && op.right != roles_.zero)
        reads_.push_back({i, ReadValue(block, op.right)});
      if (op.op == Op::kReturn || op.op == Op::kTailCall) continue;
      if (Branch(op.op)) {
        Edge(block, 0, point.target);
        if (op.op == Op::kBranch) continue;
      } else {
        Write(block, op);
      }
      if (i + 1 < points.size() && points[i + 1].leader)
        Edge(block, Branch(op.op) ? 1 : 0, i + 1);
    }
  }

  void Write(Id block, const Operation& op) {
    const auto forget = [&](unsigned reg) {
      if (tracked_ & Bit(reg)) Slot(block, reg) = unknown;
    };
    if (op.op == Op::kCall) {
      for (auto bits = tracked_; bits; bits &= bits - 1)
        forget(std::countr_zero(bits));
      return;
    }
    if (op.op == Op::kNop || op.Barrier() || op.op == Op::kClearExclusive ||
        op.op == Op::kAdjustStack)
      return;
    if (op.memory.Writeback() && !op.memory.stack) forget(op.left);
    if (op.ConditionalStore()) forget(op.memory.status);
    const bool writes_flags = op.flags && (tracked_ & Bit(flags));
    const bool writes_data = op.GeneralData() && op.op != Op::kStore;
    if (writes_data && op.memory.pair) forget(op.memory.second);
    const bool writes_dst =
        writes_data && op.dst < roles_.size && (tracked_ & Bit(op.dst));
    if (!writes_dst && !writes_flags) return;
    const auto transfer = Describe(op, roles_);
    if (!transfer) {
      if (writes_flags) forget(flags);
      if (writes_dst) forget(op.dst);
      return;
    }
    // Snapshot all old operands before publishing either result, even
    // when a carry-consuming instruction overwrites both Rd and flags.
    const auto left =
        transfer->count ? ReadValue(block, transfer->first) : absent;
    const auto right =
        transfer->count == 2 ? ReadValue(block, transfer->second) : absent;
    const auto prior = ReadsFlags(op.op) ? ReadValue(block, flags) : absent;
    auto bind = [&](bool flag_set) {
      if (uses_.size() > absent - transfer->count - (prior != absent))
        throw std::length_error("register use overflow");
      const auto result = Define({}, &op, flag_set);
      if (left != absent) uses_.push_back({left, result});
      if (right != absent) uses_.push_back({right, result});
      if (prior != absent) uses_.push_back({prior, result});
      return result;
    };
    if (writes_flags)
      Slot(block, flags) =
          (transfer->count || prior != absent) ? bind(true) : unknown;
    if (writes_dst) {
      auto& dst = Slot(block, op.dst);
      if (!transfer->count)
        dst = Define({ScalarTransfer::Evaluate(op, 0, 0), Kind::kExact});
      else if (ScalarTransfer::Copy(op, roles_))
        dst = right;
      else
        dst = bind(false);
    }
  }

  // Phi inputs contribute independently. A scalar operation instead reads
  // all operands on either notification, including loss of precision.
  Fact Evaluate(const Definition& node) const {
    const auto& op = *node.transform;
    const auto input = [&](Id n) {
      return values_[uses_[node.first_use + n].definition].fact;
    };
    if (detail::UpdatesFlags(op.op)) {
      const bool source = detail::UsesFlagSource(op.op);
      const auto left = source ? input(0) : Fact{0, Kind::kUnknown};
      const auto prior = input(source ? 1 : 0);
      if (left.kind == Kind::kPending || prior.kind == Kind::kPending)
        return {};
      const detail::FlagSet possible =
          prior.kind == Kind::kUnknown ? UINT16_MAX : prior.bits;
      return {detail::UpdateFlags(op, possible,
                                  left.kind == Kind::kExact
                                      ? std::optional{left.bits}
                                      : std::nullopt),
              Kind::kExact};
    }
    const auto left = input(0);
    const bool binary = !op.immediate && op.op != Op::kInsert;
    const auto right = binary ? input(1) : Fact{op.value, Kind::kExact};
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    bool yes = true, no = false;
    if (ReadsFlags(op.op)) {
      const auto prior = input(binary ? 2 : 1);
      if (prior.kind == Kind::kPending) return {};
      const auto possible =
          prior.kind == Kind::kUnknown ? UINT16_MAX : prior.bits;
      const auto test =
          detail::conditions[detail::UsesCarry(op.op) ? 2 : op.condition];
      yes = possible & test;
      no = possible & ~test;
      if (detail::Selects(op.op)) {
        if (yes && left.kind != Kind::kExact) return left;
        if (no && right.kind != Kind::kExact) return right;
        auto other = right.bits;
        if (op.op == Op::kSelectIncrement) ++other;
        if (op.op == Op::kSelectNegate) other = 0 - other;
        if (op.op == Op::kSelectInvert) other = ~other;
        if (yes && no && ((left.bits ^ other) & mask))
          return {0, Kind::kUnknown};
        return {(yes ? left.bits : other) & mask, Kind::kExact};
      }
      if (detail::ConditionalCompare(op.op) && !yes)
        return {detail::Tuple(op.fallback_flags), Kind::kExact};
    }
    if (left.kind != Kind::kExact) return left;
    if (right.kind != Kind::kExact) return right;
    if (detail::UsesCarry(op.op)) {
      const auto rhs = op.op == Op::kSubCarry ? ~right.bits : right.bits;
      auto sum = detail::AddWithFlags(op.bits, left.bits, rhs, yes);
      if (yes && no) {
        if (!node.flag_set) return {0, Kind::kUnknown};
        sum.flags |= detail::AddWithFlags(op.bits, left.bits, rhs, false).flags;
      }
      return {node.flag_set ? sum.flags : sum.result, Kind::kExact};
    }
    if (node.flag_set) {
      if (op.op == Op::kAnd || op.op == Op::kAndNot) {
        const auto result = ScalarTransfer::Evaluate(op, left.bits, right.bits);
        return {detail::Tuple(!result                     ? 4
                              : (result >> (op.bits - 1)) ? 8
                                                          : 0),
                Kind::kExact};
      }
      const bool sub = op.op == Op::kSub || op.op == Op::kCompareSub;
      if (!sub && op.op != Op::kAdd && op.op != Op::kCompareAdd)
        return {0, Kind::kUnknown};
      const auto rhs = ScalarTransfer::RightOperand(op, right.bits);
      auto sum =
          detail::AddWithFlags(op.bits, left.bits, sub ? ~rhs : rhs, sub);
      if (no) sum.flags |= detail::Tuple(op.fallback_flags);
      return {sum.flags, Kind::kExact};
    }
    return {ScalarTransfer::Evaluate(op, left.bits, right.bits), Kind::kExact};
  }

  void Seal() {
    // Reading an untouched predecessor can append another phi, including
    // a loop header. Publish its ID before following any predecessor.
    for (std::size_t i = 0; i < phis_.size(); ++i) {
      const auto phi = phis_[i];
      const auto bind = [&](std::optional<Id> edge) {
        if (uses_.size() >= absent)
          throw std::length_error("register use overflow");
        const ir::PhiInput<Id, Id, Id> input{phi.value, edge,
                                             static_cast<Id>(uses_.size())};
        // Project the edge-specific operand only after predecessor writes
        // have been sealed. Parallel edges retain separate use ordinals.
        uses_.push_back({unknown, input.phi});
        if (input.edge) {
          const auto& arc = incoming_[*input.edge].edge;
          uses_[input.use].definition = ReadValue(arc.source.value, phi.reg);
        }
      };
      if (phi.block == 0) bind(std::nullopt);
      for (auto e = first_[phi.block]; e != absent; e = incoming_[e].next)
        bind(e);
    }
  }

  void Solve() {
    ir::UseChains users(memory_);
    users.Reset(values_.size(), uses_.size());
    for (Id u = 0; u < uses_.size(); ++u) users.Link(uses_[u].definition, u);
    std::pmr::vector<Id> pending(&memory_);
    std::pmr::vector<std::uint8_t> queued(values_.size(), 0, &memory_);
    graph::PropagateValues(
        pending,
        [&](Id id, Fact input) {
          return values_[id].fact.Merge(input, values_[id].flag_set);
        },
        [&](const auto& schedule, const auto&) {
          for (Id id = 0; id < values_.size(); ++id)
            if (values_[id].fact.kind != Kind::kPending) schedule(id);
        },
        [&](Id source, const auto& offer) {
          for (auto u : users.Occurrences(source)) {
            const auto consumer = uses_[u].consumer;
            const auto& node = values_[consumer];
            if (node.fact.kind == Kind::kUnknown) continue;
            offer(consumer,
                  node.transform ? Evaluate(node) : values_[source].fact);
          }
        },
        [&](Id id) -> auto& { return queued[id]; });
  }

  const Flow& flow_;
  const RegisterRoles& roles_;
  Locations tracked_ = 0;
  std::array<std::byte, 2048> local_;
  std::pmr::monotonic_buffer_resource memory_{local_.data(), local_.size()};
  std::pmr::vector<Id> outgoing_{&memory_}, first_{&memory_};
  std::pmr::vector<Incoming> incoming_{&memory_};
  std::pmr::vector<Definition> values_{&memory_};
  std::pmr::vector<Phi> phis_{&memory_};
  std::pmr::vector<Use> uses_{&memory_};
  std::pmr::vector<Read> reads_{&memory_};
};
}  // namespace

StackIndexFacts ProveStackIndices(const Flow& flow,
                                  const RegisterRoles& roles) {
  if (!roles.Valid() || roles.size > 32) return {};
  return RegisterValues(flow, roles).Run();
}

std::optional<std::uint64_t> StackIndexFacts::At(
    std::size_t instruction) const {
  const auto found = std::lower_bound(reads.begin(), reads.end(), instruction,
                                      [](const Read& read, std::size_t index) {
                                        return read.instruction < index;
                                      });
  if (found == reads.end() || found->instruction != instruction) return {};
  return found->value;
}
}  // namespace abcd::native
