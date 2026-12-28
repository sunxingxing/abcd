// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/decode.h"
#include "abcd/native/call_view.h"

namespace abcd::arm64 {
// These are the only state operations of the external request. The ordinary
// terminal shares the entire state and continues only on normal completion.
// Both transfers snapshot the target before sharing the register file.
// A tail leaves the link untouched and never resumes in this function.
enum class RequestStep { kCapture, kPublishLink, kInvokeOnState, kTailOnState };
// The two terminal primitives have no catch or state restoration. An
// environment stop is a terminal observation, never a synthetic return.
inline constexpr ir::CallRoutes invoke_exit{ir::CallRoute::kResume, ir::CallRoute::kUnwind,
                                      ir::CallRoute::kFault, ir::CallRoute::kStop};
inline constexpr ir::CallRoutes tail_exit{ir::CallRoute::kForward, ir::CallRoute::kUnwind,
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
        if (!tail || !captured || linked || !tail_exit.Matches(ir::CallTransfer::kTail)) return false;
        terminal = true;
        break;
      default: return false;
    }
  }
  return terminal;
}
inline constexpr RequestStep ordinary_request[] = {
    RequestStep::kCapture, RequestStep::kPublishLink, RequestStep::kInvokeOnState};
inline constexpr RequestStep tail_request[] = {RequestStep::kCapture, RequestStep::kTailOnState};
static_assert(ValidRequestOrder(ordinary_request, false));
static_assert(ValidRequestOrder(tail_request, true));

// Only the destination-aware protocol certifies an exit to a different
// address. Stopping must not read a destination, and forwarding the state
// to another entry must never fall through to the local continuation.
enum class ResumeStep { kRequest, kStop, kCaptureDestination, kContinueAtLink, kRedirect, kExit };
inline constexpr ResumeStep resume_steps[] = {
    ResumeStep::kRequest, ResumeStep::kStop, ResumeStep::kCaptureDestination,
    ResumeStep::kContinueAtLink, ResumeStep::kRedirect, ResumeStep::kExit};
// A returned stop token and a call which never produces a reply both
// end the local trace, but only the former may inspect the resumed bit.
enum class ReplyCase { kAtLink, kElsewhere, kStopped, kThrow, kFault, kNoReturn };

// Interpret the actual lowering steps for each distinguishable reply.
// The only predicate on the destination is equality with the link. An
// absent route means the plan used an unavailable value, repeated an
// observation, or failed to supply a terminal action.
constexpr std::optional<ir::CallRoute> ResumeRoute(std::span<const ResumeStep> steps,
                                                   ReplyCase reply) {
  bool requested = false, inspected = false, captured = false, compared = false, redirected = false;
  while (!steps.empty()) {
    const auto action = steps.front();
    steps = steps.subspan(1);
    switch (action) {
      case ResumeStep::kRequest:
        if (requested) return {};
        requested = true;
        if (reply == ReplyCase::kThrow) return invoke_exit.exception;
        if (reply == ReplyCase::kFault) return invoke_exit.fault;
        if (reply == ReplyCase::kNoReturn) return invoke_exit.stopped;
        break;
      case ResumeStep::kStop:
        if (!requested || inspected) return {};
        inspected = true;
        if (reply == ReplyCase::kStopped) return ir::CallRoute::kStop;
        break;
      case ResumeStep::kCaptureDestination:
        if (!inspected || captured) return {};
        captured = true;
        break;
      case ResumeStep::kContinueAtLink:
        if (!captured || compared) return {};
        compared = true;
        if (reply == ReplyCase::kAtLink) return ir::CallRoute::kResume;
        break;
      case ResumeStep::kRedirect:
        if (!compared || redirected) return {};
        redirected = true;
        break;
      case ResumeStep::kExit:
        if (!redirected || !steps.empty()) return {};
        return ir::CallRoute::kForward;
      default: return {};
    }
  }
  return {};
}
constexpr bool ValidResumeOrder(std::span<const ResumeStep> steps) {
  using enum ReplyCase;
  const auto matches = [&](ReplyCase reply, ir::CallOutcome outcome) {
    return ResumeRoute(steps, reply) == ir::RouteCall(ir::CallTransfer::kOrdinary, outcome);
  };
  return matches(kAtLink, ir::CallOutcome::kNormal) &&
         ResumeRoute(steps, kElsewhere) == ir::CallRoute::kForward &&
         matches(kStopped, ir::CallOutcome::kNoReturn) &&
         matches(kThrow, ir::CallOutcome::kThrow) && matches(kFault, ir::CallOutcome::kFault) &&
         matches(kNoReturn, ir::CallOutcome::kNoReturn);
}
static_assert(ValidResumeOrder(resume_steps));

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
