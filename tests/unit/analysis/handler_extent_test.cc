// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// es2abc may record a catch handler's code_size as 0. The region certificate
// then infers the handler extent from the normal join. Inference must agree
// with a recorded extent and must accept an empty handler at the join.
#include "abcd/analysis/exception_flow.h"
#include "abcd/analysis/exception_regions.h"
#include "analysis/ssa_fixture.h"

#include <algorithm>
#include <iostream>

using namespace abcd;
using namespace abcd::analysis;
namespace {
constexpr auto U = static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED);
constexpr auto T = static_cast<std::uint8_t>(abc::Opcode::kLDTRUE);
constexpr auto R = static_cast<std::uint8_t>(abc::Opcode::kRETURN);
constexpr auto J = static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8);
constexpr auto G = static_cast<std::uint8_t>(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16);
constexpr auto S = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
constexpr auto B = static_cast<std::uint8_t>(abc::Opcode::kJNEZ_IMM8);
constexpr auto N = static_cast<std::uint8_t>(abc::Opcode::kNOP);

void Region(abc::MethodBody& body, unsigned start, unsigned size, unsigned handler, unsigned length) {
  body.tries.push_back({{start}, size, static_cast<std::uint32_t>(body.handlers.size()), 1});
  abc::CatchHandler entry; entry.offset = {handler}; entry.length = length;
  body.handlers.push_back(entry);
}
auto InferRegions(const abc::MethodBody& body, abc::ProfileId profile,
                  CatchRegionLayout layout = CatchRegionLayout::kLexical) {
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 1, {}));
  const auto built = BuildExceptionFlow(body, profile, frame.registers, {}, &frame);
  test::Check(std::holds_alternative<ExceptionFlow>(built));
  return BuildExceptionRegions(body, std::get<ExceptionFlow>(built), layout);
}
ExceptionRegions Regions(const abc::MethodBody& body) {
  const auto regions = InferRegions(body, abc::ProfileId::kDynamic1301);
  test::Check(std::holds_alternative<ExceptionRegions>(regions));
  return std::get<ExceptionRegions>(regions);
}
void Same(const ExceptionRegions& a, const ExceptionRegions& b) {
  const auto same_scope = [](const std::optional<CatchScope>& x, const std::optional<CatchScope>& y) {
    return x.has_value() == y.has_value() && (!x || (x->region == y->region && x->part == y->part));
  };
  test::Check(a.regions.size() == b.regions.size() && a.source_order == b.source_order &&
      a.scopes.size() == b.scopes.size());
  for (std::size_t i = 0; i < a.scopes.size(); ++i) test::Check(same_scope(a.scopes[i], b.scopes[i]));
  for (std::size_t i = 0; i < a.regions.size(); ++i)
    test::Check(a.regions[i].body == b.regions[i].body && a.regions[i].handler == b.regions[i].handler &&
        same_scope(a.regions[i].parent, b.regions[i].parent) && a.regions[i].inactive == b.regions[i].inactive);
}
void ProtectedBackedge(abc::ProfileId profile, unsigned padding, bool copy, bool throwing) {
  // The protected loop header is after the first instruction. A transfer
  // outside the encoded try can reenter it only without adding dispatch.
  std::vector<std::uint8_t> bytes{N, G, 0, 0, 0};
  bytes.insert(bytes.end(), padding, N);
  if (copy) bytes.insert(bytes.end(), {S, 0});
  if (throwing) bytes.insert(bytes.end(), {G, 0, 0, 0});
  const auto delta = 1U - static_cast<std::uint32_t>(bytes.size());
  bytes.push_back(static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM32));
  for (unsigned shift = 0; shift < 32; shift += 8)
    bytes.push_back(static_cast<std::uint8_t>(delta >> shift));
  const auto handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {U, R});
  auto body = test::Body(bytes);
  Region(body, 0, 5, handler, 2);
  const auto result = InferRegions(body, profile);
  if (throwing) {
    const auto* error = std::get_if<CatchRegionFailure>(&result);
    test::Check(error && error->kind == CatchRegionError::kNormalEntry);
  } else {
    const auto* regions = std::get_if<ExceptionRegions>(&result);
    test::Check(regions && regions->regions.front().body.end.value == body.instructions.size() - 2);
  }
}
void LoopEntryTail(abc::ProfileId profile, bool split, bool throwing) {
  // Normal completion skips the trailer. The loop latch enters it from
  // outside protection, then the trailer jumps to the original try entry.
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, J, 0};
  const auto trailer = static_cast<unsigned>(bytes.size());
  if (split) bytes.insert(bytes.end(), {S, 0, J, 2});
  if (throwing) bytes.insert(bytes.end(), {G, 0, 0, 0});
  bytes.insert(bytes.end(), {J, static_cast<std::uint8_t>(0U - bytes.size())});
  const auto handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {U, R, T, B, static_cast<std::uint8_t>(trailer - handler - 3), U, R});
  bytes[5] = static_cast<std::uint8_t>(handler + 2 - 4);
  auto body = test::Body(bytes);
  Region(body, 0, handler, handler, 2);
  const auto inferred = InferRegions(body, profile);
  if (throwing) {
    const auto* error = std::get_if<CatchRegionFailure>(&inferred);
    test::Check(error && error->kind == CatchRegionError::kNormalEntry);
    return;
  }
  const auto& layout = std::get<ExceptionRegions>(inferred);
  test::Check(layout.regions.front().body.end == InstructionId{2});
  test::Check(layout.scopes[0] && !layout.scopes[2]);
}
void InteriorLoopEntry(abc::ProfileId profile, bool throwing, bool wrong_target, bool shared) {
  // The first read skips an embedded loop transfer and reaches a second
  // protected read. The latch can enter the transfer at either copy.
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, J, 0, S, 0, S, 0};
  if (throwing) bytes.insert(bytes.end(), {G, 0, 0, 0});
  const auto destination = wrong_target ? 4U : 0U;
  bytes.insert(bytes.end(), {J, static_cast<std::uint8_t>(destination - bytes.size())});
  bytes[5] = static_cast<std::uint8_t>(bytes.size() - 4);
  bytes.insert(bytes.end(), {G, 0, 0, 0, J, 4});
  const auto handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {U, R, T, B, static_cast<std::uint8_t>(6 - handler - 3)});
  if (shared) bytes.insert(bytes.end(), {B, static_cast<std::uint8_t>(8 - bytes.size())});
  bytes.insert(bytes.end(), {U, R});
  auto body = test::Body(bytes);
  Region(body, 0, handler, handler, 2);
  const auto inferred = InferRegions(body, profile);
  if (throwing || wrong_target) {
    const auto* failure = std::get_if<CatchRegionFailure>(&inferred);
    test::Check(failure && failure->kind == CatchRegionError::kNormalEntry);
    return;
  }
  const auto& layout = std::get<ExceptionRegions>(inferred);
  test::Check(layout.regions.front().body.end == InstructionId{7});
  const CatchScope protected_body{TryId{0}, CatchPart::kProtected};
  test::Check(layout.scopes[0] == protected_body && layout.scopes[5] == protected_body);
  test::Check(!layout.scopes[2] && !layout.scopes[3] && !layout.scopes[4]);
  test::Check(layout.scopes[7] == CatchScope{TryId{0}, CatchPart::kHandler});
}
void NestedForwardExit(abc::ProfileId profile, bool split, bool gap) {
  // Both protected ranges end at the inner handler. Only the inner
  // failure reaches the final read, whose exceptions must escape.
  constexpr unsigned kInnerTry = 4, kProtectedEnd = 9;
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, G, 0, 0, 0, R};
  if (gap) bytes.push_back(N);
  const auto inner = static_cast<unsigned>(bytes.size());
  if (split) bytes.insert(bytes.end(), {S, 0, J, 2});
  bytes.insert(bytes.end(), {J, 4});
  const auto outer = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {T, R, G, 0, 0, 0, R});
  auto body = test::Body(bytes);
  Region(body, kInnerTry, kProtectedEnd - kInnerTry, inner, 0);
  Region(body, 0, kProtectedEnd, outer, 0);
  const auto inferred = InferRegions(body, profile);
  body.handlers[0].length = outer - inner;
  const auto recorded = InferRegions(body, profile);
  const auto& layout = std::get<ExceptionRegions>(inferred);
  Same(layout, std::get<ExceptionRegions>(recorded));
  test::Check(layout.regions[0].outer_dispatch == TryId{1} &&
              !layout.scopes[body.instructions.size() - 2]);
}
void NestedHandlerExit(abc::ProfileId profile, bool split, bool written_extent, bool ordered) {
  // The protected body ends at the inner handler. Only that handler can
  // reach its separate outgoing jump back to the start of the outer body.
  constexpr unsigned kLoopEntry = 1;
  constexpr unsigned kInnerTry = 5;
  constexpr unsigned kInnerHandler = 12;
  std::vector<std::uint8_t> bytes{U, G, 0, 0, 0, G, 0, 0, 0, T, J, 247};
  if (split) bytes.insert(bytes.end(), {S, 0, J, 2});
  if (ordered) bytes.insert(bytes.end(), {G, 0, 0, 0});
  const auto exit = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {J, static_cast<std::uint8_t>(kLoopEntry - exit)});
  const auto outer_handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {T, R});
  auto body = test::Body(bytes);
  Region(body, kInnerTry, 4, kInnerHandler, written_extent ? outer_handler - kInnerHandler : 0);
  Region(body, kLoopEntry, kInnerHandler - kLoopEntry, outer_handler, 0);
  const auto inferred = InferRegions(body, profile);
  if (ordered) {
    // The observable tail raises to the caller. No dispatch still needs
    // the earlier protection after the nested handler's try starts.
    const auto* regions = std::get_if<ExceptionRegions>(&inferred);
    test::Check(regions && !regions->requires_forwarding && !regions->regions[0].parent &&
        !regions->regions[0].outer_dispatch &&
        regions->regions[1].body.end == regions->regions[0].body.begin);
    return;
  }
  const auto* regions = std::get_if<ExceptionRegions>(&inferred);
  test::Check(regions && regions->regions.size() == 2);
  const auto& child = regions->regions[0];
  const auto& parent = regions->regions[1];
  test::Check(child.parent && child.parent->region == TryId{1} && child.parent->part == CatchPart::kProtected);
  test::Check(child.outer_dispatch == TryId{1} && parent.body.end == child.handler.end);
  test::Check(body.instructions[parent.body.end.value].offset.value == outer_handler);
  for (auto i = child.handler.begin.value; i < child.handler.end.value; ++i) {
    const auto scope = regions->scopes[i];
    test::Check(scope && scope->region == TryId{0} && scope->part == CatchPart::kHandler);
  }
}
void OutlinedHandlerLatch(abc::ProfileId profile, bool shared, bool recorded) {
  // The normal arm jumps over the handler, whose loop latch was outlined
  // after the normal arm's continuation. That continuation remains outside.
  constexpr unsigned handler = 6, loop = 8, sibling = 16, latch = 18, exit = 20;
  auto body = test::Body({G, 0, 0, 0, J, sibling - 4,
      S, 0, G, 0, 0, 0, B, latch - 12, J, exit - 14,
      J, static_cast<std::uint8_t>((shared ? latch : exit) - sibling),
      J, static_cast<std::uint8_t>(loop - latch), U, R});
  Region(body, 0, 4, handler, recorded ? sibling - handler : 0);
  const auto actual = InferRegions(body, profile);
  if (recorded) {
    const auto* failure = std::get_if<CatchRegionFailure>(&actual);
    test::Check(failure && failure->kind == CatchRegionError::kNormalEntry);
    return;
  }
  const auto& layout = std::get<ExceptionRegions>(actual);
  const CatchScope scope{{0}, CatchPart::kHandler};
  test::Check(layout.scopes[2] == scope && !layout.scopes[6]);
  test::Check((layout.scopes[3] == scope) == !shared);
  test::Check((layout.scopes[7] == scope) == !shared);
}
void OutlinedHandlerReentry(abc::ProfileId profile, bool split, bool reenters,
                           bool observable, bool shared) {
  // Both the catch and its local continuation are inside the outer try. One
  // catch arm goes through an outlined transfer beyond the protected range.
  // The other arm enters the continuation without using that transfer.
  constexpr unsigned kHandler = 6, kContinuation = 11, kTransfer = 17;
  constexpr unsigned kReturnJump = 21, kOuterHandler = 23, kFollow = 25;
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, J, kFollow - 4,
      S, 0, T, B, kTransfer - 9, G, 0, 0, 0, J, kFollow - 15,
      N, N, N, N, J, static_cast<std::uint8_t>((reenters ? kContinuation : kFollow) - kReturnJump),
      U, R, U, R};
  if (split) {
    bytes[kTransfer] = J;
    bytes[kTransfer + 1] = 2;
    bytes[kTransfer + 2] = S;
    bytes[kTransfer + 3] = 0;
  }
  if (observable) {
    bytes[kTransfer] = G;
    bytes[kTransfer + 1] = bytes[kTransfer + 2] = bytes[kTransfer + 3] = 0;
  }
  if (shared) {
    bytes[kOuterHandler] = J;
    bytes[kOuterHandler + 1] = static_cast<std::uint8_t>(kTransfer - kOuterHandler);
  }
  auto inferred = test::Body(bytes);
  Region(inferred, 0, 4, kHandler, 0);
  Region(inferred, 0, kTransfer, kOuterHandler, 0);
  const auto actual = InferRegions(inferred, profile);
  if (observable || shared) {
    const auto* failure = std::get_if<CatchRegionFailure>(&actual);
    test::Check(failure && failure->kind == CatchRegionError::kNormalEntry &&
        failure->pc == abc::CodeOffset{kReturnJump} && failure->region == TryId{0});
    return;
  }
  const auto* layout = std::get_if<ExceptionRegions>(&actual);
  test::Check(layout && !layout->requires_forwarding);
  const auto& handler = layout->regions[0];
  const auto& outer = layout->regions[1];
  const auto expected_end = reenters ? kOuterHandler : kTransfer;
  test::Check(inferred.instructions[handler.handler.end.value].offset == abc::CodeOffset{expected_end});
  test::Check(outer.body.end == handler.handler.end && handler.outer_dispatch == TryId{1});
  for (unsigned i = handler.handler.begin.value; i < handler.handler.end.value; ++i)
    test::Check(layout->scopes[i] == CatchScope{{0}, CatchPart::kHandler});
  auto recorded = inferred;
  recorded.handlers[0].length = expected_end - kHandler;
  Same(*layout, std::get<ExceptionRegions>(InferRegions(recorded, profile)));
}
void PrivateNestedCatchTail(abc::ProfileId profile, bool split, bool reversed) {
  // The raw enclosing protection cuts off the nested catch. Its private
  // transport can be kept, but the subsequent observable read stays outside.
  constexpr unsigned kParentHandler = 6, kChildHandler = 12;
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, J, 0, G, 0, 0, 0, J, 0, S, 0};
  if (split) bytes.insert(bytes.end(), {J, 2, S, 0});
  bytes.insert(bytes.end(), {J, 2});
  const auto follow = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {G, 0, 0, 0, T, R, U, R});
  bytes[5] = static_cast<std::uint8_t>(follow);
  bytes[11] = static_cast<std::uint8_t>(follow - 10);
  auto body = test::Body(bytes);
  const TryId child{reversed ? 1U : 0U}, parent{reversed ? 0U : 1U};
  if (reversed) Region(body, 0, 4, kParentHandler, 0);
  Region(body, kParentHandler, 4, kChildHandler, 0);
  if (!reversed) Region(body, 0, 4, kParentHandler, 0);
  Region(body, 0, kChildHandler, follow + 6, 0);
  const auto inferred = InferRegions(body, profile);
  const auto* layout = std::get_if<ExceptionRegions>(&inferred);
  test::Check(layout && layout->regions[child.value].parent == CatchScope{parent, CatchPart::kHandler});
  const auto end = layout->regions[parent.value].handler.end;
  test::Check(end == layout->regions[child.value].handler.end &&
      body.instructions[end.value].offset == abc::CodeOffset{follow} && !layout->scopes[end.value]);
}
void SharedExceptionalCatchEntry(abc::ProfileId profile, bool split) {
  // The child catch enters the follow by ordinary control. The parent
  // dispatches there directly, even though normal method entry always exits.
  constexpr unsigned kChildBody = 4, kChildHandler = 10;
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, G, 0, 0, 0, T, R};
  if (split) bytes.insert(bytes.end(), {S, 0, J, 2});
  bytes.insert(bytes.end(), {J, 2});
  const auto join = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {U, R});
  auto body = test::Body(bytes);
  Region(body, kChildBody, kChildHandler - kChildBody, kChildHandler, 0);
  Region(body, 0, kChildHandler, join, 0);
  const auto inferred = InferRegions(body, profile);
  const auto* layout = std::get_if<ExceptionRegions>(&inferred);
  test::Check(layout && layout->regions[0].parent == CatchScope{{1}, CatchPart::kProtected});
  const auto& child = layout->regions[0];
  const auto& parent = layout->regions[1];
  test::Check(child.handler.end == parent.body.end && child.handler.end == parent.handler.begin &&
      parent.handler.begin == parent.handler.end && !layout->scopes[parent.handler.begin.value]);
}
void ForwardingLoopLatch(abc::ProfileId profile, bool outer, bool adjacent) {
  constexpr auto rethrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  // The second global read is outside the inner protection. A jump after
  // it returns to the first read, not to the beginning of the inner try.
  std::vector<std::uint8_t> bytes{N, G, 0, 0, 0, G, 0, 0, 0, J, 248};
  if (!adjacent) bytes.push_back(N);
  const auto handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(rethrow),
      static_cast<std::uint8_t>(rethrow >> 8), U, R});
  auto body = test::Body(bytes);
  Region(body, 0, 5, handler, 2);
  if (outer) Region(body, 0, handler + 2, handler + 2, 2);
  const auto strict = InferRegions(body, profile);
  test::Check(std::get<CatchRegionFailure>(strict).kind == CatchRegionError::kNormalEntry);
  const auto candidate = InferRegions(body, profile, CatchRegionLayout::kProposeForwarding);
  if (!adjacent || !outer) {
    const auto& failure = std::get<CatchRegionFailure>(candidate);
    test::Check(failure.kind == (adjacent ? CatchRegionError::kDispatchMismatch : CatchRegionError::kNormalEntry));
    return;
  }
  const auto& layout = std::get<ExceptionRegions>(candidate);
  const auto& loop = layout.regions[0];
  test::Check(layout.requires_forwarding && loop.outer_dispatch == TryId{1} &&
      loop.forwarding_tail == InstructionId{2} && loop.body.end == loop.handler.begin);
}
void ForwardingTail(abc::ProfileId profile, bool split, bool outer, bool interior) {
  constexpr auto kThrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  constexpr unsigned kParentBody = 1, kChildBody = 5, kChildHandler = 15;
  // Either a selected read or a normal backedge needs the enclosing body.
  // Its raw range cannot be shortened to the beginning of that child.
  std::vector<std::uint8_t> bytes{U, G, 0, 0, 0, G, 0, 0, 0, G, 0, 0, 0, J, 244, G, 0, 0, 0};
  if (interior) {
    // Jump to the first read inside the parent after a nonthrowing tail.
    std::fill(bytes.begin() + kChildBody + 4, bytes.begin() + kChildHandler - 2, U);
  }
  if (split) bytes.insert(bytes.end(), {S, 0, J, 2});
  const auto backedge = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {J, static_cast<std::uint8_t>(kParentBody - backedge)});
  const auto parent_handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
  const auto outer_handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {T, R});
  auto body = test::Body(bytes);
  Region(body, kChildBody, 4, kChildHandler, parent_handler - kChildHandler);
  const auto begin = interior ? 0U : kParentBody;
  Region(body, begin, kChildHandler - begin, parent_handler, outer_handler - parent_handler);
  if (outer) Region(body, 0, outer_handler, outer_handler, 2);
  const auto strict = InferRegions(body, profile);
  test::Check(std::get<CatchRegionFailure>(strict).kind == CatchRegionError::kCrossingScopes);
  const auto proposed = InferRegions(body, profile, CatchRegionLayout::kProposeForwarding);
  if (!outer) {
    const auto failure = std::get<CatchRegionFailure>(proposed);
    test::Check(failure.kind == CatchRegionError::kDispatchMismatch &&
                failure.pc == abc::CodeOffset{kChildHandler});
    return;
  }
  const auto& layout = std::get<ExceptionRegions>(proposed);
  const auto& parent = layout.regions[1];
  test::Check(layout.requires_forwarding && parent.forwarding_tail &&
      body.instructions[parent.forwarding_tail->value].offset == abc::CodeOffset{kChildHandler} &&
      parent.outer_dispatch == TryId{2} && parent.body.end == layout.regions[0].handler.end);
}
void ShadowedProtection(abc::ProfileId profile, bool split, bool recorded, bool still_selected) {
  // The first arm's raw range overlaps a later arm. The later arm's
  // handler is physically before the first handler. Both handlers can
  // raise to their enclosing catch, so neither can be discarded.
  constexpr unsigned kFirst = 4, kLater = 8, kLaterCatch = 18;
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, G, 0, 0, 0, G, 0, 0, 0,
      G, 0, 0, 0, J, 0, G, 0, 0, 0};
  if (split) bytes.insert(bytes.end(), {S, 0, J, 2});
  const auto later_exit = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {J, 0});
  const auto first_catch = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {G, 0, 0, 0, J, 0});
  const auto outer_catch = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {U, R});
  const auto join = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {T, R});
  bytes[17] = static_cast<std::uint8_t>(join - 16);
  bytes[later_exit + 1] = static_cast<std::uint8_t>(join - later_exit);
  bytes[first_catch + 5] = static_cast<std::uint8_t>(join - first_catch - 4);
  auto body = test::Body(bytes);
  Region(body, kLater, still_selected ? 4 : 8, kLaterCatch, recorded ? first_catch - kLaterCatch : 0);
  Region(body, kFirst, still_selected ? 12 : 8, first_catch, recorded ? outer_catch - first_catch : 0);
  Region(body, 0, outer_catch, outer_catch, recorded ? join - outer_catch : 0);
  const auto regions = InferRegions(body, profile);
  if (still_selected) {
    const auto* failure = std::get_if<CatchRegionFailure>(&regions);
    test::Check(failure && failure->kind == CatchRegionError::kCrossingScopes);
    return;
  }
  const auto* layout = std::get_if<ExceptionRegions>(&regions);
  test::Check(layout && !layout->requires_forwarding);
  // Equivalent layout with disjoint encoded protection must have exactly
  // the same owners, entrances and original handler IDs.
  auto disjoint = body;
  disjoint.tries[1].length = kLater - kFirst;
  const auto expected = InferRegions(disjoint, profile);
  test::Check(std::holds_alternative<ExceptionRegions>(expected));
  Same(*layout, std::get<ExceptionRegions>(expected));
  for (const auto id : {0U, 1U}) {
    test::Check(layout->regions[id].parent == CatchScope{{2}, CatchPart::kProtected});
    test::Check(layout->regions[id].outer_dispatch == TryId{2});
    test::Check(layout->scopes[layout->regions[id].handler.begin.value] ==
        CatchScope{{id}, CatchPart::kHandler});
  }
}
std::uint64_t SharedExceptionalFollow(std::size_t copies, bool reverse_groups) {
  // The ordinary path skips the suffix. The inner catch can raise into the
  // outer catch or reach the suffix normally, bypassing that outer catch.
  // The shared effect at byte 14 belongs to neither handler.
  constexpr std::uint8_t bytes[]{G, 0, 0, 0, J, 16, G, 0, 0, 0, J, 4, S, 0, G, 0, 0, 0, J, 2};
  constexpr unsigned inner_body = 4, inner_handler = 6, outer_body = 10, outer_handler = 12, follow = 14;
  std::vector<std::uint8_t> input;
  for (std::size_t i = 0; i < copies; ++i) input.insert(input.end(), std::begin(bytes), std::end(bytes));
  input.insert(input.end(), {U, R});
  auto inferred = test::Body(input);
  auto recorded = test::Body(input);
  for (std::size_t i = 0; i < copies; ++i) {
    // Independent groups may change table order. Preserve each overlapping
    // pair's encoded dispatch priority when renumbering the regions.
    const auto group = reverse_groups ? copies - 1 - i : i;
    const auto pc = static_cast<unsigned>(group * sizeof(bytes));
    Region(inferred, pc, inner_body, pc + inner_handler, 0);
    Region(recorded, pc, inner_body, pc + inner_handler, outer_body - inner_handler);
    Region(inferred, pc, outer_body, pc + outer_handler, 0);
    Region(recorded, pc, outer_body, pc + outer_handler, follow - outer_handler);
  }
  const auto actual = Regions(inferred);
  Same(Regions(recorded), actual);
  for (std::size_t r = 0; r < actual.regions.size(); r += 2) {
    const auto inner = static_cast<std::uint32_t>(r);
    const auto outer = static_cast<std::uint32_t>(r + 1);
    const auto& region = actual.regions[inner];
    test::Check(region.parent && region.parent->region == TryId{outer});
    test::Check(!actual.scopes[actual.regions[outer].handler.end.value]);
  }
  return actual.scopes.size();
}
void ThreeExceptionalArrivals() {
  // Each handler can leave normally for the same effect, while another raise
  // is dispatched to the next enclosing handler. The entry path skips it.
  const std::initializer_list<std::uint8_t> bytes{
      G, 0, 0, 0, J, 22, G, 0, 0, 0, J, 10, G, 0, 0, 0, J, 4, S, 0, G, 0, 0, 0, J, 2, U, R};
  auto inferred = test::Body(bytes);
  auto recorded = test::Body(bytes);
  Region(inferred, 0, 4, 6, 0);
  Region(inferred, 0, 10, 12, 0);
  Region(inferred, 0, 16, 18, 0);
  Region(recorded, 0, 4, 6, 4);
  Region(recorded, 0, 10, 12, 4);
  Region(recorded, 0, 16, 18, 2);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    for (const bool split : {false, true}) {
      OutlinedHandlerReentry(profile, split, true, false, false);
      OutlinedHandlerReentry(profile, split, false, false, false);
    }
    OutlinedHandlerReentry(profile, false, true, true, false);
    OutlinedHandlerReentry(profile, false, true, false, true);
    const auto actual = InferRegions(inferred, profile);
    const auto expected = InferRegions(recorded, profile);
    test::Check(std::holds_alternative<ExceptionRegions>(actual) && std::holds_alternative<ExceptionRegions>(expected));
    Same(std::get<ExceptionRegions>(actual), std::get<ExceptionRegions>(expected));
  }
}
void SharedHandlerSuffix(abc::ProfileId profile, unsigned bypasses, bool split) {
  // The method's ordinary path returns without reaching either catch. A
  // normal path through the enclosing catch bypasses the inner try and
  // reaches the follow, which the inner catch also reaches.
  std::vector<std::uint8_t> bytes{G, 0, 0, 0, T, R, S, 0};
  std::vector<std::size_t> branches;
  for (unsigned i = 0; i < bypasses; ++i) {
    bytes.push_back(T);
    branches.push_back(bytes.size());
    bytes.insert(bytes.end(), {B, 0});
  }
  const auto inner = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {G, 0, 0, 0, T, R});
  const auto handler = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {G, 0, 0, 0});
  if (split) bytes.insert(bytes.end(), {J, 2});
  bytes.insert(bytes.end(), {J, 2});
  const auto follow = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {G, 0, 0, 0, R});
  for (const auto branch : branches) bytes[branch + 1] = static_cast<std::uint8_t>(follow - branch);

  auto inferred = test::Body(bytes);
  Region(inferred, 0, 4, 6, 0);
  Region(inferred, inner, handler - inner, handler, 0);
  auto recorded = inferred;
  recorded.handlers[1].length = follow - handler;

  const auto expected = InferRegions(recorded, profile);
  test::Check(std::holds_alternative<ExceptionRegions>(expected));
  const auto actual = InferRegions(inferred, profile);
  test::Check(std::holds_alternative<ExceptionRegions>(actual));
  const auto& layout = std::get<ExceptionRegions>(actual);
  Same(std::get<ExceptionRegions>(expected), layout);
  const auto end = layout.regions[1].handler.end.value;
  test::Check(inferred.instructions[end].offset == abc::CodeOffset{follow} &&
      layout.scopes[end] && layout.scopes[end]->region == TryId{0} &&
      layout.scopes[end]->part == CatchPart::kHandler);

  // An encoded extent still undergoes the original normal-entry check.
  recorded.handlers[1].length = static_cast<unsigned>(bytes.size()) - handler;
  const auto crossing = InferRegions(recorded, profile);
  const auto* refusal = std::get_if<CatchRegionFailure>(&crossing);
  test::Check(refusal && refusal->kind == CatchRegionError::kNormalEntry && refusal->region == TryId{1});
}
void FirstDispatchedHandler(abc::ProfileId profile, bool written_extent) {
  // The later table entries point into the selected handler and to the
  // common continuation. Both retain their normal incoming arcs.
  const std::initializer_list<std::uint8_t> bytes{
      G, 0, 0, 0, J, 5, U, J, 2, G, 0, 0, 0, R};
  auto single = test::Body(bytes);
  Region(single, 0, 4, 6, written_extent ? 3 : 0);
  auto multiple = single;
  multiple.tries[0].handler_count += 2;
  multiple.handlers.push_back({{}, {9}, 0});
  multiple.handlers.push_back({{}, {7}, 0});
  const auto actual = InferRegions(multiple, profile);
  const auto expected = InferRegions(single, profile);
  const auto* layout = std::get_if<ExceptionRegions>(&actual);
  test::Check(layout && std::holds_alternative<ExceptionRegions>(expected));
  Same(*layout, std::get<ExceptionRegions>(expected));
  test::Check(layout->regions[0].handler_id == HandlerId{0});
  test::Check(layout->scopes[3] && layout->scopes[3]->part == CatchPart::kHandler && !layout->scopes[4]);

  // Changing file order changes the selected catch. Now the catch starts
  // at the normal join and the former handler has no live entry.
  std::swap(multiple.handlers[0], multiple.handlers[1]);
  const auto reordered = InferRegions(multiple, profile);
  const auto* other = std::get_if<ExceptionRegions>(&reordered);
  test::Check(other && other->regions[0].handler == InstructionRange{{4}, {4}});
  test::Check(!other->scopes[3] && !other->scopes[4]);
}
std::uint64_t OutlinedHandlerCopies(abc::ProfileId profile, bool split, bool effectful, std::size_t groups = 1) {
  // Two sibling catches arrive at the same follow through four interleaved
  // edge blocks. Each normal and exceptional arrival has its own register
  // copy. A lexical hull for the first catch would enclose the second try.
  std::vector<std::uint8_t> bytes{
      T, B, 14, G, 0, 0, 0, J, 20, G, 0, 0, 0, J, 20,
      G, 0, 0, 0, J, 20, G, 0, 0, 0, J, 20,
      S, 0, N, N, J, 20, S, 0, N, N, J, 14,
      S, 0, N, N, J, 8, S, 0, N, N, J, 2, G, 0, 0, 0, R};
  constexpr unsigned kFirstArm = 3, kSecondArm = 15;
  constexpr unsigned kFirstCatch = 9, kSecondCatch = 21;
  constexpr unsigned kFirstNormalTransfer = 27, kFirstCatchTransfer = 33, kFollow = 45;
  constexpr unsigned kTrySize = 4, kCatchSize = 6;
  if (split) {
    // Replace the padding with another edge without changing either arrival.
    bytes[kFirstCatchTransfer + 2] = J;
    bytes[kFirstCatchTransfer + 3] = 2;
  }
  if (effectful) {
    // An observable read belongs to this catch even when its tail is outlined.
    const std::uint8_t getter[]{G, 0, 0, 0};
    std::copy(std::begin(getter), std::end(getter), bytes.begin() + kFirstCatchTransfer);
  }
  auto input = bytes;
  if (groups > 1) {
    test::Check(effectful);
    bytes.back() = N;
    input.clear();
    for (std::size_t i = 0; i < groups; ++i) input.insert(input.end(), bytes.begin(), bytes.end());
    input.insert(input.end(), {U, R});
  }
  auto inferred = test::Body(input);
  for (std::size_t i = 0; i < groups; ++i) {
    const auto start = static_cast<unsigned>(i * bytes.size());
    Region(inferred, start + kFirstArm, kTrySize, start + kFirstCatch, 0);
    Region(inferred, start + kSecondArm, kTrySize, start + kSecondCatch, 0);
  }
  const auto actual = InferRegions(inferred, profile);
  const auto* layout = std::get_if<ExceptionRegions>(&actual);
  test::Check(layout != nullptr);
  if (effectful) {
    const auto scope_at = [&](unsigned offset) {
      const auto site = std::lower_bound(inferred.instructions.begin(), inferred.instructions.end(),
          abc::CodeOffset{offset}, [](const auto& instruction, auto pc) { return instruction.offset < pc; });
      test::Check(site != inferred.instructions.end() && site->offset.value == offset);
      return layout->scopes[site - inferred.instructions.begin()];
    };
    for (std::uint32_t group = 0; group < groups; ++group) {
      const auto start = static_cast<unsigned>(group * bytes.size());
      const auto first = scope_at(start + kFirstCatchTransfer);
      const auto second = scope_at(start + kSecondCatch);
      test::Check(first && first->region == TryId{2 * group} && first->part == CatchPart::kHandler);
      test::Check(second && second->region == TryId{2 * group + 1} && second->part == CatchPart::kHandler);
      test::Check(!layout->regions[2 * group].parent && !layout->regions[2 * group + 1].parent);
      test::Check(!scope_at(start + kFirstNormalTransfer) && !scope_at(start + kFollow));
    }
    if (groups == 1) {
      // Forcing the enclosing physical extent to be a single written
      // handler would place a real normal entry and the sibling inside it.
      auto crossing = inferred;
      crossing.handlers[0].length = kFirstCatchTransfer + kTrySize - kFirstCatch;
      const auto rejected = InferRegions(crossing, profile);
      const auto* failure = std::get_if<CatchRegionFailure>(&rejected);
      test::Check(failure && (failure->kind == CatchRegionError::kNormalEntry ||
                              failure->kind == CatchRegionError::kCrossingScopes));
    }
    return layout->scopes.size();
  }
  auto recorded = inferred;
  recorded.handlers[0].length = kCatchSize;
  recorded.handlers[1].length = kCatchSize;
  const auto expected = InferRegions(recorded, profile);
  test::Check(std::holds_alternative<ExceptionRegions>(expected));
  Same(*layout, std::get<ExceptionRegions>(expected));
  return layout->scopes.size();
}
}  // namespace

int main() {
  // try { global } catch { undefined } ; true ; return
  //  0 tryldglobalbyname  4 jmp +5 -> 9  6 ldundefined  7 jmp +2 -> 9  9 ldtrue  10 return
  const std::initializer_list<std::uint8_t> bytes{G, 0, 0, 0, J, 5, U, J, 2, T, R};
  auto recorded = test::Body(bytes); Region(recorded, 0, 4, 6, 3);
  auto inferred = test::Body(bytes); Region(inferred, 0, 4, 6, 0);
  Same(Regions(recorded), Regions(inferred));
  // The handler is [ldundefined, jmp): it stops at the normal join (ldtrue).
  const auto falling = Regions(inferred);
  test::Check(falling.regions[0].handler.begin.value == 2 && falling.regions[0].handler.end.value == 4);

  // try { global } catch {} : the handler start is itself the normal join.
  //  0 tryldglobalbyname  4 jmp +2 -> 6  6 ldtrue  7 return
  auto empty = test::Body({G, 0, 0, 0, J, 2, T, R}); Region(empty, 0, 4, 6, 0);
  const auto discarded = Regions(empty);
  test::Check(discarded.regions[0].handler.begin == discarded.regions[0].handler.end &&
      discarded.regions[0].handler.begin.value == 2);
  // try { global } catch { return } : the handler runs to the end of code.
  //  0 tryldglobalbyname  4 ldtrue  5 return  6 ldundefined  7 return
  auto tail = test::Body({G, 0, 0, 0, T, R, U, R}); Region(tail, 0, 4, 6, 0);
  const auto ended = Regions(tail);
  test::Check(ended.regions[0].handler.begin.value == 3 && ended.regions[0].handler.end.value == 5);
  // try { global } catch { try { global } catch { undefined } } ; true ; return
  //  0 G  4 jmp->15  6 G  10 jmp->15  12 ldundefined  13 jmp->15  15 ldtrue  16 return
  // The inner try starts in the outer handler, so its catch belongs to it.
  const std::initializer_list<std::uint8_t> nested{G, 0, 0, 0, J, 11, G, 0, 0, 0, J, 5, U, J, 2, T, R};
  auto outer_recorded = test::Body(nested); Region(outer_recorded, 0, 4, 6, 9); Region(outer_recorded, 6, 4, 12, 3);
  auto outer_inferred = test::Body(nested); Region(outer_inferred, 0, 4, 6, 0); Region(outer_inferred, 6, 4, 12, 0);
  Same(Regions(outer_recorded), Regions(outer_inferred));
  const auto enclosing = Regions(outer_inferred);
  test::Check(enclosing.regions[0].handler.begin.value == 2 && enclosing.regions[0].handler.end.value == 6);
  for (const auto profile : {abc::ProfileId::kDynamic1202, abc::ProfileId::kDynamic1206, abc::ProfileId::kDynamic1301}) {
    for (const bool split : {false, true})
      for (const bool gap : {false, true}) NestedForwardExit(profile, split, gap);
    for (const bool split : {false, true})
      for (const unsigned bypasses : {1U, 2U, 3U}) SharedHandlerSuffix(profile, bypasses, split);
    for (const bool split : {false, true}) {
      for (unsigned padding : {0u, 1u, 200u, 201u, 400u, 800u}) {
        ProtectedBackedge(profile, padding, split, false);
        ProtectedBackedge(profile, padding, split, true);
      }
      InteriorLoopEntry(profile, false, false, split);
      InteriorLoopEntry(profile, true, false, split);
      InteriorLoopEntry(profile, false, true, split);
      LoopEntryTail(profile, split, false);
      LoopEntryTail(profile, split, true);
    }
    OutlinedHandlerLatch(profile, false, false);
    OutlinedHandlerLatch(profile, false, true);
    OutlinedHandlerLatch(profile, true, false);
    for (const bool written_extent : {false, true}) FirstDispatchedHandler(profile, written_extent);
    for (const bool split : {false, true}) for (const bool outer : {false, true})
      for (const bool interior : {false, true}) ForwardingTail(profile, split, outer, interior);
    for (const bool split : {false, true}) for (const bool recorded : {false, true}) {
      ShadowedProtection(profile, split, recorded, false);
      ShadowedProtection(profile, split, recorded, true);
    }
    ForwardingLoopLatch(profile, true, true);
    ForwardingLoopLatch(profile, true, false);
    ForwardingLoopLatch(profile, false, true);
    for (const bool split : {false, true}) for (const bool reversed : {false, true})
      PrivateNestedCatchTail(profile, split, reversed);
    for (const bool split : {false, true}) SharedExceptionalCatchEntry(profile, split);
    for (const bool split : {false, true}) for (const bool effectful : {false, true})
      OutlinedHandlerCopies(profile, split, effectful);
    for (const bool split : {false, true}) for (const bool written_extent : {false, true}) {
      NestedHandlerExit(profile, split, written_extent, false);
      NestedHandlerExit(profile, split, written_extent, true);
    }
  }
  SharedExceptionalFollow(1, false);
  SharedExceptionalFollow(3, true);
  ThreeExceptionalArrivals();
  const auto work200 = SharedExceptionalFollow(200, false);
  const auto work201 = SharedExceptionalFollow(201, false);
  test::Check(SharedExceptionalFollow(400, false) < 3 * std::max(work200, work201));
  const auto outlined200 = OutlinedHandlerCopies(abc::ProfileId::kDynamic1301, false, true, 200);
  const auto outlined201 = OutlinedHandlerCopies(abc::ProfileId::kDynamic1301, true, true, 201);
  const auto outlined400 = OutlinedHandlerCopies(abc::ProfileId::kDynamic1301, false, true, 400);
  test::Check(outlined400 < 3 * std::max(outlined200, outlined201));
  std::cout << "outlined handler work: " << outlined200 << ", " << outlined201 << ", " << outlined400 << '\n';
  std::cout << "handler extents ok\n";
}
