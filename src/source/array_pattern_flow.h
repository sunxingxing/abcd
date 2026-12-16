// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ARRAY_PATTERN_FLOW_H_
#define ABCD_SOURCE_ARRAY_PATTERN_FLOW_H_

#include <algorithm>
#include <cassert>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>
#include "abcd/abc/control_transfer.h"
#include "abcd/abc/method_body.h"
#include "abcd/abc/register_access.h"

namespace abcd::source {
// Per-method index for ordinary array destructuring. The body and its
// instruction positions must remain unchanged for the lifetime of the index.
class ArrayPatternFlow {
  using LiveWord = std::uint32_t;
  struct HandlerRange { std::size_t begin, end, target; };

 public:
  ArrayPatternFlow(const abc::MethodBody& body, std::pmr::memory_resource* memory)
      : body_(body), branches_(memory), handlers_(memory), operands_(memory), fallthrough_(memory),
        states_(memory), live_(memory), touched_(memory), pending_(memory) {}

  std::optional<abc::CodeOffset> ExternalEntry(std::size_t first, std::size_t last) {
    IndexBranches();
    const auto begin = body_.instructions[first].offset;
    const auto end = body_.instructions[last].offset;
    auto edge = std::ranges::upper_bound(branches_, begin, {}, &Branch::target);
    for (; edge != branches_.end() && edge->target < end; ++edge) {
      if (edge->source < first || edge->source >= last) return edge->target;
    }
    return {};
  }

  // Ordinary matching conservatively includes every protected instruction
  // and kills its writes on every edge. Replay has separate throw semantics.
  // Only newly live bits schedule predecessors. A point can grow at most
  // once per tracked register, including cycles through catch handlers.
  // Borrowed until the next Live call. Register order determines bit order.
  std::span<const LiveWord> Live(std::span<const abc::RegisterId> registers) {
    assert(registers.size() <= std::numeric_limits<LiveWord>::digits);
    IndexBranches();
    const auto& body = body_;
    if (live_.empty()) IndexOperands(body);
    for (const auto i : touched_) {
      states_[i] = {};
      live_[i] = 0;
    }
    touched_.clear();
    const auto offer = [&](std::size_t i, LiveWord bits) {
      const auto added = bits & ~live_[i];
      if (!added) return;
      auto& state = states_[i];
      if (!live_[i] && !state.kill) touched_.push_back(i);
      if (!state.pending) pending_.push_back(i);
      live_[i] |= added;
      state.pending |= added;
    };
    for (std::size_t r = 0; r < registers.size(); ++r) {
      const auto mask = LiveWord{1} << r;
      for (const auto& access : std::ranges::equal_range(
               operands_, registers[r].value, {}, &Operand::slot)) {
        const auto i = access.site;
        if (access.write) {
          if (!states_[i].kill && !live_[i]) touched_.push_back(i);
          states_[i].kill |= mask;
        } else {
          offer(i, mask);
        }
      }
    }
    while (!pending_.empty()) {
      const auto i = pending_.back();
      pending_.pop_back();
      const auto bits = states_[i].pending;
      states_[i].pending = 0;
      const auto propagate = [&](std::size_t source) {
        offer(source, bits & ~states_[source].kill);
      };
      if (i && fallthrough_[i - 1]) propagate(i - 1);
      for (const auto& edge : std::ranges::equal_range(
               branches_, body.instructions[i].offset, {}, &Branch::target))
        propagate(edge.source);
      for (const auto& range : std::ranges::equal_range(handlers_, i, {}, &HandlerRange::target))
        for (auto j = range.begin; j < range.end; ++j) propagate(j);
    }
    return live_;
  }

 private:
  struct Branch {
    abc::CodeOffset target;
    std::size_t source;
  };
  struct Operand {
    std::size_t site;
    std::uint32_t slot;
    bool write;
  };
  struct State { LiveWord kill = 0, pending = 0; };

  void IndexBranches() {
    if (indexed_) return;
    for (std::size_t index = 0; index < body_.instructions.size(); ++index) {
      if (const auto target = body_.instructions[index].branch_target)
        branches_.push_back({*target, index});
    }
    std::ranges::sort(branches_, {}, &Branch::target);
    indexed_ = true;
  }

  void IndexOperands(const abc::MethodBody& body) {
    const auto position = [&](abc::CodeOffset pc) {
      const auto at = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
      return static_cast<std::size_t>(at - body.instructions.begin());
    };
    for (const auto& region : body.tries) {
      const auto begin = position(region.offset);
      const auto end = position({region.offset.value + region.length});
      for (std::size_t index = 0; index < region.handler_count; ++index) {
        const auto handler = region.first_handler + index;
        if (handler >= body.handlers.size()) break;
        const auto pc = body.handlers[handler].offset;
        const auto target = position(pc);
        if (target < body.instructions.size() && body.instructions[target].offset == pc)
          handlers_.push_back({begin, end, target});
      }
    }
    std::ranges::sort(handlers_, {}, &HandlerRange::target);
    const auto count = body.instructions.size();
    fallthrough_.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
      const auto& decoded = body.instructions[i].decoded;
      const auto transfer = abc::GetControlTransfer(decoded.opcode);
      fallthrough_[i] = transfer != abc::ControlTransfer::kReturn &&
          transfer != abc::ControlTransfer::kThrow && !(decoded.jump && !decoded.conditional);
      for (std::size_t o = 0; o < decoded.operand_count; ++o) {
        const auto& operand = decoded.operands[o];
        if (operand.kind != abc::OperandKind::kRegister || operand.raw_bits > UINT32_MAX) continue;
        operands_.push_back({i, static_cast<std::uint32_t>(operand.raw_bits),
                             operand.access == abc::OperandAccess::kWrite});
      }
    }
    std::ranges::sort(operands_, {}, &Operand::slot);
    states_.resize(count);
    live_.resize(count + 1);
  }

  const abc::MethodBody& body_;
  std::pmr::vector<Branch> branches_;
  std::pmr::vector<HandlerRange> handlers_;
  std::pmr::vector<Operand> operands_;
  std::pmr::vector<bool> fallthrough_;
  std::pmr::vector<State> states_;
  std::pmr::vector<LiveWord> live_;
  std::pmr::vector<std::size_t> touched_, pending_;
  bool indexed_ = false;
};

}  // namespace abcd::source
#endif  // ABCD_SOURCE_ARRAY_PATTERN_FLOW_H_
