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
#include "scalar_transfer.h"

namespace abcd::native {
namespace {
using Id = std::uint32_t;
constexpr Id absent = ir::UseChains::end;
constexpr Id unknown = 0;
constexpr Id zero = 1;

Id Bit(unsigned reg) { return reg < 32 ? Id{1} << reg : 0; }

using detail::ScalarTransfer;

// A value can lose precision but cannot regain it in this immutable view.
// Pending is distinct from an unknown input on a reachable path.
enum class Kind : unsigned char { kPending, kExact, kUnknown };
struct Fact {
  std::uint64_t bits = 0;
  Kind kind = Kind::kPending;
  bool Merge(Fact input) {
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
    std::array<Id, 32> dependencies{};
    for (const auto& point : flow_.graph) {
      if (!point.operation) continue;
      const auto& op = *point.operation;
      if (op.dst >= roles_.size || op.dst == roles_.zero) continue;
      const auto transfer = ScalarTransfer::Describe(op, roles_);
      if (!transfer || !transfer->count) continue;
      auto sources = Bit(transfer->first);
      if (transfer->count == 2) sources |= Bit(transfer->second);
      dependencies[op.dst] |= sources & ~Bit(roles_.zero);
    }
    auto pending = tracked_;
    while (pending) {
      const auto sources = dependencies[std::countr_zero(pending)];
      pending &= pending - 1;
      pending |= sources & ~tracked_;
      tracked_ |= sources;
    }
  }

  Id Define(Fact fact = {}, const Operation* transform = nullptr) {
    if (values_.size() >= absent)
      throw std::length_error("register value overflow");
    const auto id = static_cast<Id>(values_.size());
    values_.push_back({fact, static_cast<Id>(uses_.size()), transform});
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
      slot = Define();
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
    if (!op.GeneralData() || op.op == Op::kStore) return;
    if (op.memory.pair) forget(op.memory.second);
    if (!(tracked_ & Bit(op.dst))) return;
    auto& dst = Slot(block, op.dst);
    const auto transfer = ScalarTransfer::Describe(op, roles_);
    if (!transfer) {
      dst = unknown;
    } else if (!transfer->count) {
      dst = Define({ScalarTransfer::Evaluate(op, 0, 0), Kind::kExact});
    } else if (ScalarTransfer::Copy(op, roles_)) {
      dst = ReadValue(block, transfer->second);
    } else {
      const auto left = ReadValue(block, transfer->first);
      const auto right =
          transfer->count == 2 ? ReadValue(block, transfer->second) : absent;
      if (uses_.size() > absent - transfer->count)
        throw std::length_error("register use overflow");
      dst = Define({}, &op);
      uses_.push_back({left, dst});
      if (right != absent) uses_.push_back({right, dst});
    }
  }

  // Phi inputs contribute independently. A scalar operation instead reads
  // all operands on either notification, including loss of precision.
  Fact Evaluate(const Definition& node) const {
    const auto& op = *node.transform;
    const auto left = values_[uses_[node.first_use].definition].fact;
    if (left.kind != Kind::kExact) return left;
    std::uint64_t right = 0;
    if (!op.immediate && op.op != Op::kInsert) {
      const auto other = values_[uses_[node.first_use + 1].definition].fact;
      if (other.kind != Kind::kExact) return other;
      right = other.bits;
    }
    return {ScalarTransfer::Evaluate(op, left.bits, right), Kind::kExact};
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
        [&](Id id, Fact input) { return values_[id].fact.Merge(input); },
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
  Id tracked_ = 0;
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
