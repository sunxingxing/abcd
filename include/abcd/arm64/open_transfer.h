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

using artifact::ResumeScope;

// Consume the operands actually sent to the emitter, not a second walk
// over the planned steps. The witness borrows one physical request and
// cannot be carried over to a later occurrence of the same target.
class OpenRequestEmission {
 public:
  OpenRequestEmission(const native::OpenTransfer& event, bool image_relative,
                      ResumeScope scope = ResumeScope::kLocal)
      : event_(event), scope_(scope), image_relative_(image_relative),
        remaining_(event.resume ? std::span<const RequestStep>(ordinary_request)
                                : std::span<const RequestStep>(tail_request)) {}
  OpenRequestEmission(const OpenRequestEmission&) = delete;

  unsigned CaptureRegister(unsigned reg) {
    const auto* expected = std::get_if<unsigned>(&event_.target);
    Consume(RequestStep::kCapture, expected && *expected == reg);
    return reg;
  }
  std::uint64_t CaptureAddress(std::uint64_t address, bool rebased) {
    const auto* expected = std::get_if<artifact::VirtualAddress>(&event_.target);
    Consume(RequestStep::kCapture, expected && expected->value == address && image_relative_ == rebased);
    return address;
  }
  std::uint64_t PublishLink(unsigned reg, std::uint64_t address, bool rebased) {
    Consume(RequestStep::kPublishLink, reg == kRegisters.link && event_.resume == address &&
                                        image_relative_ == rebased);
    return address;
  }
  bool HandsOff() const { return scope_ == ResumeScope::kRangeEnd; }
  std::uint64_t Transfer(ir::CallTransfer kind, std::uint64_t pc, bool rebased,
                         ResumeScope emitted = ResumeScope::kLocal) {
    Consume(kind == ir::CallTransfer::kOrdinary ? RequestStep::kInvokeOnState : RequestStep::kTailOnState,
            (kind == ir::CallTransfer::kOrdinary || kind == ir::CallTransfer::kTail) &&
                pc == event_.pc && image_relative_ == rebased && emitted == scope_ &&
                (!HandsOff() || event_.resume.has_value()));
    return pc;
  }
  bool Complete() const { return valid_ && remaining_.empty(); }

 private:
  void Consume(RequestStep step, bool operands_match) {
    if (!operands_match || remaining_.empty() || remaining_.front() != step) valid_ = false;
    else remaining_ = remaining_.subspan(1);
  }
  const native::OpenTransfer& event_;
  ResumeScope scope_;
  bool image_relative_, valid_ = true;
  std::span<const RequestStep> remaining_;
};

// Only the destination-aware protocol certifies an exit to a different
// address. Stopping must not read a destination, and forwarding the state
// to another entry must never fall through to the local continuation.
enum class ResumeStep { kRequest, kStop, kCaptureDestination, kContinueAtLink, kRedirect, kExit };
inline constexpr ResumeStep resume_steps[] = {
    ResumeStep::kRequest, ResumeStep::kStop, ResumeStep::kCaptureDestination,
    ResumeStep::kContinueAtLink, ResumeStep::kRedirect, ResumeStep::kExit};
// Interpret the actual lowering steps for each distinguishable reply.
// The only predicate on the destination is equality with the link. An
// absent route means the plan used an unavailable value, repeated an
// observation, or failed to supply a terminal action.
constexpr std::optional<ir::ReplyTrace> ObserveReply(std::span<const ResumeStep> steps,
                                                     ir::ReplyCase reply, bool local_successor = true) {
  using ir::ReplyCase;
  bool requested = false, inspected = false, captured = false, compared = false, redirected = false;
  const auto finish = [&](ir::CallRoute route) {
    return ir::ReplyTrace{route, inspected, captured, redirected};
  };
  while (!steps.empty()) {
    const auto action = steps.front();
    steps = steps.subspan(1);
    switch (action) {
      case ResumeStep::kRequest:
        if (requested) return {};
        requested = true;
        if (reply == ReplyCase::kThrow) return finish(invoke_exit.exception);
        if (reply == ReplyCase::kFault) return finish(invoke_exit.fault);
        if (reply == ReplyCase::kNoReturn) return finish(invoke_exit.stopped);
        break;
      case ResumeStep::kStop:
        if (!requested || inspected) return {};
        inspected = true;
        if (reply == ReplyCase::kStopped) return finish(ir::CallRoute::kHostStop);
        break;
      case ResumeStep::kCaptureDestination:
        if (!inspected || captured) return {};
        captured = true;
        break;
      case ResumeStep::kContinueAtLink:
        if (!captured || compared) return {};
        compared = true;
        if (local_successor && reply == ReplyCase::kAtContinuation) return finish(ir::CallRoute::kResume);
        break;
      case ResumeStep::kRedirect:
        if (!compared || redirected) return {};
        redirected = true;
        break;
      case ResumeStep::kExit:
        if (!redirected || !steps.empty()) return {};
        return finish(ir::CallRoute::kRedirect);
      default: return {};
    }
  }
  return {};
}
constexpr bool ValidResumeOrder(std::span<const ResumeStep> steps) {
  for (bool local : {true, false})
    if (!ir::VerifyCallReplies([&](ir::ReplyCase reply) {
          return ObserveReply(steps, reply, local);
        }, local)) return false;
  return true;
}
static_assert(ValidResumeOrder(resume_steps));

// Re-encode the request independently of the decoded graph and resolved
// addresses. A match establishes the transfer for any common incoming
// register state, not equality of the states reaching this instruction.
inline bool VerifyOpenRequest(artifact::Bytes code, std::uint64_t base, std::size_t offset,
                              const native::OpenTransfer& event, ResumeScope scope = ResumeScope::kLocal) {
  if ((offset & 3) || (base & 3) || offset > code.size() || code.size() - offset < 4 ||
      offset > UINT64_MAX - base || event.pc != base + offset) return false;
  if (scope == ResumeScope::kRangeEnd && (!event.resume || code.size() - offset != 4)) return false;
  if (event.resume && (event.pc > UINT64_MAX - 4 || *event.resume != event.pc + 4 ||
                       (scope == ResumeScope::kLocal && code.size() - offset < 8))) return false;
  std::uint32_t word;
  if (const auto* reg = std::get_if<unsigned>(&event.target)) {
    // BLR XZR reads the architectural zero, never SP or an image-relative
    // address. A register branch still requires separate tail evidence.
    if (*reg >= kRegisters.size || (*reg == kRegisters.zero && !event.resume)) return false;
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
