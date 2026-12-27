// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/decode.h"
#include "abcd/native/call_view.h"

namespace abcd::arm64 {
// These are the only state operations of the external request. The ordinary
// terminal shares the entire state and continues only on normal completion.
// A tail consumes the target directly and never returns to this function.
enum class RequestStep { kCapture, kPublishLink, kInvokeOnState, kTailOnState };
// The two terminal primitives have no catch or state restoration. An
// environment stop is a terminal observation, never a synthetic return.
struct OpenExit {
  ir::CallRoute normal, exception, fault, stopped;
  constexpr bool Matches(ir::CallTransfer transfer) const {
    return normal == ir::RouteCall(transfer, ir::CallOutcome::kNormal) &&
           exception == ir::RouteCall(transfer, ir::CallOutcome::kThrow) &&
           fault == ir::RouteCall(transfer, ir::CallOutcome::kFault) &&
           stopped == ir::RouteCall(transfer, ir::CallOutcome::kNoReturn);
  }
};
inline constexpr OpenExit invoke_exit{ir::CallRoute::kResume, ir::CallRoute::kUnwind,
                                      ir::CallRoute::kFault, ir::CallRoute::kStop};
inline constexpr OpenExit tail_exit{ir::CallRoute::kForward, ir::CallRoute::kUnwind,
                                    ir::CallRoute::kFault, ir::CallRoute::kStop};
constexpr bool ValidRequestOrder(std::span<const RequestStep> steps, bool tail) {
  bool captured = false, linked = false, terminal = false;
  for (const auto step : steps) {
    if (terminal) return false;
    switch (step) {
      case RequestStep::kCapture:
        if (captured || linked) return false;
        captured = true;
        break;
      case RequestStep::kPublishLink:
        if (!captured || linked || tail) return false;
        linked = true;
        break;
      case RequestStep::kInvokeOnState:
        if (!linked || tail || !invoke_exit.Matches(ir::CallTransfer::kOrdinary)) return false;
        terminal = true;
        break;
      case RequestStep::kTailOnState:
        if (!tail || captured || linked || !tail_exit.Matches(ir::CallTransfer::kTail)) return false;
        terminal = true;
        break;
      default: return false;
    }
  }
  return terminal;
}
inline constexpr RequestStep ordinary_request[] = {
    RequestStep::kCapture, RequestStep::kPublishLink, RequestStep::kInvokeOnState};
inline constexpr RequestStep tail_request[] = {RequestStep::kTailOnState};
static_assert(ValidRequestOrder(ordinary_request, false));
static_assert(ValidRequestOrder(tail_request, true));

// Re-encode the request independently of the decoded graph and resolved
// addresses. A match establishes the transfer for any common incoming
// register state, not equality of the states reaching this instruction.
inline bool VerifyOpenRequest(artifact::Bytes code, std::uint64_t base, std::size_t offset,
                              const native::OpenTransfer& event) {
  if ((offset & 3) || (base & 3) || offset > code.size() || code.size() - offset < 4 ||
      offset > UINT64_MAX - base || event.pc != base + offset) return false;
  if (event.resume && (event.pc > UINT64_MAX - 4 || *event.resume != event.pc + 4 ||
                       code.size() - offset < 8)) return false;
  std::uint32_t word;
  if (const auto* reg = std::get_if<unsigned>(&event.target)) {
    if (*reg >= kRegisters.zero) return false;
    word = (event.resume ? 0xd63f0000u : 0xd61f0000u) | (*reg << 5);
  } else {
    const auto target = std::get<artifact::VirtualAddress>(event.target).value;
    const bool back = target < event.pc;
    const auto distance = back ? event.pc - target : target - event.pc;
    if ((distance & 3) || distance > (back ? 0x8000000u : 0x7fffffcu)) return false;
    const auto scaled = static_cast<std::uint32_t>(distance >> 2);
    word = (event.resume ? 0x94000000u : 0x14000000u) |
           ((back ? 0u - scaled : scaled) & 0x03ffffffu);
  }
  // ARM64 instructions remain little endian even for big endian data.
  for (unsigned i = 0; i != 4; ++i)
    if (code[offset + i] != static_cast<std::uint8_t>(word >> (8 * i))) return false;
  return true;
}
}  // namespace abcd::arm64
