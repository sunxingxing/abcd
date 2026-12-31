// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "async_handlers.h"
#include "abcd/analysis/semantic_ir.h"

#include <algorithm>
#include <limits>

namespace abcd::source {
namespace {
constexpr std::size_t kCompletionRegionCount = 1;
constexpr std::size_t kCompletionHandlerCount = 1;

bool Inside(abc::CodeOffset offset, std::uint32_t length,
            abc::CodeOffset begin, abc::CodeOffset end) {
  return offset >= begin && offset < end &&
         std::uint64_t(offset.value) + length <= end.value;
}
}  // namespace

bool HasAsyncCompletionCatch(const abc::MethodBody& body,
                             abc::CodeOffset begin,
                             abc::CodeOffset handler,
                             abc::ProfileId profile,
                             const abc::FrameLayout& frame,
                             CompletionCatchCoverage coverage) {
  if (body.tries.empty() || body.handlers.empty() || body.instructions.empty()) return false;
  const auto& last = body.instructions.back();
  const auto code_end = std::uint64_t(last.offset.value) + last.decoded.size;
  if (code_end > std::numeric_limits<std::uint32_t>::max()) return false;
  const auto& outer = body.tries.back();
  const auto& caught = body.handlers.back();
  const auto user_handlers = body.handlers.size() - kCompletionHandlerCount;
  const auto end_pc = std::uint64_t(outer.offset.value) + outer.length;
  const auto catch_end = std::uint64_t(caught.offset.value) + caught.length;
  // The final RETURN may sit just beyond the recorded rejection handler.
  // Execution falls through REJECT into that same return. No other suffix
  // or instruction boundary inside the rejection is admitted.
  const auto ends_at_return = [&] {
    if (coverage != CompletionCatchCoverage::kNonthrowingSuffix || catch_end != last.offset.value ||
        body.instructions.size() < 2 || last.decoded.opcode != abc::Opcode::kRETURN) return false;
    const auto& reject = body.instructions[body.instructions.size() - 2];
    return reject.offset >= handler && reject.decoded.opcode == abc::Opcode::kASYNCFUNCTIONREJECT_V8 &&
           std::uint64_t(reject.offset.value) + reject.decoded.size == catch_end;
  };
  if (outer.offset != begin || end_pc > handler.value ||
      (coverage == CompletionCatchCoverage::kFull && end_pc != handler.value) ||
      outer.first_handler != user_handlers ||
      outer.handler_count != kCompletionHandlerCount || caught.type ||
      caught.offset != handler ||
      // es2abc may record the completion catch with code_size 0; the pinned
      // interpreter uses only its start, and it is the last code anyway.
      (caught.length != 0 && catch_end != code_end && !ends_at_return()))
    return false;
  const abc::CodeOffset end{static_cast<std::uint32_t>(end_pc)};
  if (end != handler) {
    const auto& sites = body.instructions;
    const auto first = std::ranges::lower_bound(sites, end, {}, &abc::BodyInstruction::offset);
    const auto stop = std::ranges::lower_bound(sites, handler, {}, &abc::BodyInstruction::offset);
    if (first == stop || first->offset != end || stop == sites.end() || stop->offset != handler) return false;
    for (auto at = first; at != stop; ++at) {
      const auto lifted = analysis::LiftSemanticInstruction(*at, profile, frame.registers, &frame);
      const auto* semantic = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!semantic || semantic->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return false;
    }
  }
  for (std::size_t i = 0; i + kCompletionRegionCount < body.tries.size(); ++i) {
    const auto& region = body.tries[i];
    if (!Inside(region.offset, region.length, begin, end) ||
        region.first_handler > user_handlers ||
        region.handler_count > user_handlers - region.first_handler)
      return false;
  }
  for (std::size_t i = 0; i < user_handlers; ++i) {
    const auto& user = body.handlers[i];
    if (!Inside(user.offset, user.length, begin, end)) return false;
  }
  return true;
}

std::optional<FunctionEmitError> RebaseAsyncHandlers(
    std::span<const abc::BodyInstruction> instructions, std::span<const abc::TryRegion> tries,
    std::span<const abc::CatchHandler> handlers, std::span<const abc::CodeOffset> origins,
    abc::MethodBody& source, AsyncCompletionEvidence* evidence,
    std::span<const abc::CodeOffset> removed_copies) {
  const auto failure = [&](AsyncCompletionCheck check, std::optional<abc::CodeOffset> pc = {},
      std::optional<abc::CodeOffset> working_pc = {}) {
    if(evidence) { *evidence = {}; evidence->check = check;
      evidence->location.pc = pc; evidence->location.working_pc = working_pc; }
    return FunctionEmitError::kKind;
  };
  if (tries.empty() || handlers.empty() ||
      source.instructions.empty() || origins.size() != source.instructions.size())
    return failure(AsyncCompletionCheck::kHandlerInput);
  const auto source_end = std::uint64_t(source.instructions.back().offset.value) +
                          source.instructions.back().decoded.size;
  if (source_end > std::numeric_limits<std::uint32_t>::max())
    return failure(AsyncCompletionCheck::kHandlerRange, origins.back(), source.instructions.back().offset);
  const auto boundary = [&](std::uint64_t pc) -> std::optional<abc::CodeOffset> {
    for (auto at = std::lower_bound(instructions.begin(), instructions.end(), pc,
             [](const auto& site, std::uint64_t value) { return site.offset.value < value; });
         at != instructions.end() && at->offset.value == pc &&
         std::binary_search(removed_copies.begin(), removed_copies.end(), at->offset) &&
         at + 1 != instructions.end(); ++at)
      pc = (at + 1)->offset.value;
    if (pc == handlers.back().offset.value)
      return abc::CodeOffset{static_cast<std::uint32_t>(source_end)};
    const auto retained = std::lower_bound(origins.begin(), origins.end(), pc,
        [](abc::CodeOffset offset, std::uint64_t value) { return offset.value < value; });
    if (retained == origins.end()) return {};
    const auto index = static_cast<std::size_t>(retained - origins.begin());
    if (retained->value != pc) {
      const auto old = std::lower_bound(instructions.begin(),
          instructions.end(), pc, [](const auto& site, std::uint64_t value) {
            return site.offset.value < value;
          });
      if (old == instructions.end() || old->offset.value != pc ||
          old->decoded.opcode != abc::Opcode::kASYNCFUNCTIONRESOLVE_V8 ||
          pc + old->decoded.size != retained->value ||
          source.instructions[index].decoded.opcode != abc::Opcode::kRETURN)
        return {};
    }
    return source.instructions[index].offset;
  };
  const auto try_count = tries.size() - kCompletionRegionCount;
  const auto handler_count = handlers.size() - kCompletionHandlerCount;
  source.tries.reserve(try_count);
  source.handlers.reserve(handler_count);
  for (std::size_t i = 0; i < try_count; ++i) {
    auto region = tries[i];
    const auto begin = boundary(region.offset.value);
    // The VM uses half-open coverage. Preserve a decoded empty range and
    // its handler index, while rejecting collapse of real protection.
    const auto end = region.length ? boundary(std::uint64_t(region.offset.value) + region.length) : begin;
    if (!begin || !end || (region.length && *end <= *begin))
      return failure(AsyncCompletionCheck::kTryBoundary, region.offset, begin);
    region.offset = *begin;
    region.length = end->value - begin->value;
    source.tries.push_back(region);
  }
  for (std::size_t i = 0; i < handler_count; ++i) {
    auto handler = handlers[i];
    const auto begin = boundary(handler.offset.value);
    const auto end = boundary(std::uint64_t(handler.offset.value) + handler.length);
    if (!begin || !end || *end < *begin) return failure(AsyncCompletionCheck::kHandlerBoundary, handler.offset, begin);
    handler.offset = *begin;
    handler.length = end->value - begin->value;
    source.handlers.push_back(handler);
  }
  return {};
}
}  // namespace abcd::source
