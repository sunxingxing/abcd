// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "caller_exit.h"

#include <algorithm>
#include <bit>

namespace abcd::source {
using namespace analysis;
namespace {
void Step(SemanticBudget& budget, std::uint64_t work) {
  if (work > budget.work) throw ForInFailure{ForInError::kWorkLimit};
  budget.work -= work;
}
template <class T>
void Reserve(std::vector<T>& items, std::size_t count, SemanticBudget& budget) {
  if (count > budget.bytes / sizeof(T)) throw ForInFailure{ForInError::kResourceLimit};
  items.reserve(count);
  if (items.capacity() > budget.bytes / sizeof(T))
    throw ForInFailure{ForInError::kResourceLimit};
  budget.bytes -= items.capacity() * sizeof(T);
}
}
const ValueHandler* CallerExits::LocalHandler(OpId op, SemanticBudget& budget) const {
  Step(budget, std::bit_width(graph_.exceptional_exits.size()) + 1);
  const auto exit = std::lower_bound(graph_.exceptional_exits.begin(), graph_.exceptional_exits.end(), op,
      [](const auto& item, OpId wanted) { return item.op < wanted; });
  return exit != graph_.exceptional_exits.end() && exit->op == op && exit->handler ? &*exit->handler : nullptr;
}

bool CallerExits::operator()(OpId op, SemanticBudget& budget) {
  const auto* handler = LocalHandler(op, budget);
  return !handler || ForHandler(*handler, budget);
}

bool CallerExits::AllLocalHandlersForward(SemanticBudget& budget) {
  for (const auto& exit : graph_.exceptional_exits) {
    Step(budget, 1);
    if (exit.handler && !ForHandler(*exit.handler, budget)) return false;
  }
  return true;
}

std::vector<CallerReceiverReturn> CallerExits::CallerReceiverReturns(SemanticBudget& budget) {
  std::vector<CallerReceiverReturn> result;
  if (returns_ != ForwardingReturns::kReceiverChecks) return result;
  for (const auto& exit : graph_.exceptional_exits) {
    Step(budget, 1);
    if (!exit.handler || !std::holds_alternative<ValueSuperCheck>(graph_.ops[exit.op.value].operation)) continue;
    (void)ForHandler(*exit.handler, budget);
    break;
  }
  if (!forwarding_) return result;
  Reserve(result, forwarding_->receiver_returns.size(), budget);
  for (const auto& port : forwarding_->receiver_returns) {
    Step(budget, 1);
    if (const auto* handler = LocalHandler(port.guard, budget); handler && ForHandler(*handler, budget))
      result.push_back({port, handler->dispatch});
  }
  return result;
}

std::vector<TryId> CallerExits::CallerCleanupRegions(const abc::MethodBody& body,
                                                    SemanticBudget& budget) {
  enum class HandlerRoute : std::uint8_t { kUnknown, kCaller, kRetained };
  std::vector<HandlerRoute> routes;
  Reserve(routes, body.tries.size(), budget);
  Step(budget, body.tries.size());
  routes.resize(body.tries.size(), HandlerRoute::kUnknown);
  std::size_t removable = 0;
  for (const auto& exit : graph_.exceptional_exits) {
    Step(budget, 1);
    if (!exit.handler) continue;
    const auto region = exit.handler->dispatch.region.value;
    if (region >= routes.size()) return {};
    auto& route = routes[region];
    if (route != HandlerRoute::kUnknown) continue;
    if (ForHandler(*exit.handler, budget)) {
      route = HandlerRoute::kCaller;
      ++removable;
    } else {
      route = HandlerRoute::kRetained;
    }
  }
  if (!removable) return {};

  // A retained encoded range can become visible even when no live throw
  // used it before. Query their union, including ranges with no current
  // dispatch. Resolved source actions outside the removed ranges are unchanged.
  struct ProtectedRange { abc::CodeOffset begin, end; };
  std::vector<ProtectedRange> retained;
  Reserve(retained, body.tries.size() - removable, budget);
  for (std::size_t i = 0; i < body.tries.size(); ++i) {
    Step(budget, 1);
    if (routes[i] == HandlerRoute::kCaller) continue;
    const auto& region = body.tries[i];
    if (region.length && region.handler_count)
      retained.push_back({region.offset, {region.offset.value + region.length}});
  }
  std::ranges::sort(retained, [&](const auto& a, const auto& b) {
    Step(budget, 1);
    return a.begin < b.begin;
  });
  std::size_t merged = 0;
  for (const auto range : retained) {
    Step(budget, 1);
    if (merged && range.begin <= retained[merged - 1].end)
      retained[merged - 1].end = std::max(retained[merged - 1].end, range.end);
    else
      retained[merged++] = range;
  }

  for (const auto& exit : graph_.exceptional_exits) {
    Step(budget, 1);
    if (!exit.handler || routes[exit.handler->dispatch.region.value] != HandlerRoute::kCaller)
      continue;
    const auto& action = graph_.ops[exit.op.value];
    const auto pc = body.instructions[graph_.phases[action.block.value].instruction.value].offset;
    const auto after = std::upper_bound(retained.begin(), retained.begin() + merged, pc,
        [&](auto value, const auto& range) { Step(budget, 1); return value < range.begin; });
    if (after != retained.begin() && pc < std::prev(after)->end) return {};
  }
  std::vector<TryId> result;
  Reserve(result, removable, budget);
  for (std::uint32_t r = 0; r < routes.size(); ++r) {
    Step(budget, 1);
    if (routes[r] == HandlerRoute::kCaller) result.push_back({r});
  }
  return result;
}

bool CallerExits::ForHandler(const ValueHandler& handler, SemanticBudget& budget) {
  const auto admit = [&](std::size_t count, std::size_t width) {
    if (count > budget.bytes / width) throw ForInFailure{ForInError::kResourceLimit};
    budget.bytes -= count * width;
  };
  if (!forwarding_) {
    auto built = AnalyzeExceptionForwarding(graph_, budget, {}, ForwardingFrames::kIgnore, returns_);
    if (const auto* failure = std::get_if<ForInFailure>(&built)) throw *failure;
    forwarding_ = std::get<ExceptionForwarding>(std::move(built));
    admit(forwarding_->allocated_bytes, 1); Step(budget, forwarding_->work);
    admit(graph_.blocks.size(), sizeof(std::optional<ValueId>)); catches_.resize(graph_.blocks.size());
    for (std::uint32_t v = 0; v < graph_.values.size(); ++v) {
      Step(budget, 1);
      if (const auto* entry = std::get_if<CatchDefinition>(&graph_.values[v].origin);
          entry && entry->block.value < catches_.size()) catches_[entry->block.value] = ValueId{v};
    }
  }
  const auto entry = handler.entry.value;
  if (entry >= catches_.size() || !catches_[entry]) return false;
  const auto& summary = forwarding_->blocks[entry];
  return summary && !summary->destination && summary->payload == *catches_[entry];
}
}  // namespace abcd::source
