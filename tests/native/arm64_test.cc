// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "abcd/abi/aapcs64.h"
#include "abcd/abi/sysv_arm64.h"
#include "abcd/arm64/access_context.h"
#include "abcd/arm64/decode.h"
#include "abcd/arm64/memory_controls.h"
#include "abcd/arm64/tag_block.h"
#include "abcd/arm64/tagged_address.h"
#include "abcd/artifact/call_binding.h"
#include "abcd/artifact/callback_projection.h"
#include "abcd/elf/image.h"
#include "abcd/ir/call_contract.h"
#include "abcd/native/call_view.h"
#include "abcd/arm64/open_transfer.h"
#include "abcd/arm64/open_state.h"
#include "abcd/native/control_layout.h"
#include "abcd/native/recover.h"
#include "abcd/native/register_access.h"
#include "abcd/native/vector.h"

namespace {
using namespace abcd;
using native::Op;
void Check(bool condition, int line) {
  if (!condition) {
    std::cerr << "failed at line " << line << '\n';
    std::exit(1);
  }
}
#define CHECK(test) Check((test), __LINE__)

void CheckStatementIsolation() {
  // No control or scalar rewrites. Emitting a statement after any other
  // one must give the same bytes as emitting it into a fresh function.
  constexpr unsigned words[]{
      0xf9400020u,  // LDR X0, [X1]
      0x71000400u,  // SUBS W0, W0, #1
      0xab010000u,  // ADDS X0, X0, X1
      0xf8008402u,  // STR X2, [X0], #8
      0xd2800021u,  // MOV X1, #1
      0x6a020023u,  // ANDS W3, W1, W2
      0xb9000864u   // STR W4, [X3, #8]
  };
  for (auto order : {artifact::ByteOrder::kLittle, artifact::ByteOrder::kBig}) {
    const auto render = [&](std::initializer_list<unsigned> instructions) {
      std::vector<native::Point> points;
      const auto append = [&](unsigned word) {
        const auto offset = points.size() * 4;
        points.emplace_back().operation = std::get<native::Operation>(arm64::Baseline(word, offset));
      };
      for (auto word : instructions) append(word);
      append(0xd65f03c0u);
      const auto layout = native::PlanControl(points);
      auto result = arm64::Render({points, layout, points.size(), order});
      CHECK(std::holds_alternative<artifact::Source>(result));
      return std::get<artifact::Source>(std::move(result)).text;
    };
    const auto suffix = render({});
    for (auto a : words) {
      auto first = render({a});
      CHECK(first.size() > suffix.size() && first.ends_with(suffix));
      first.resize(first.size() - suffix.size());
      for (auto b : words) CHECK(render({a, b}) == first + render({b}));
    }
  }
}

void ProcedureSlots() {
  // BTI c at the last word of a page. The ADRP uses the next page.
  const auto decode = *arm64::SelectDecoder("arm64+bti+pauth");
  const auto slot = [&](std::uint32_t transform, bool declared, bool landing) {
    std::vector<std::uint8_t> code;
    const auto emit = [&](std::uint32_t word) {
      for (unsigned shift = 0; shift < 32; shift += 8)
        code.push_back(static_cast<std::uint8_t>(word >> shift));
    };
    if (landing) emit(0xd503245f);  // BTI c
    emit(0x90000010);  // ADRP X16, current page
    emit(0xf9400e11);  // LDR X17, [X16, #24]
    emit(0x91006210);  // ADD X16, X16, #24
    if (transform) emit(transform);
    emit(0xd61f0220);  // BR X17
    auto truncated = artifact::Bytes(code).first(code.size() - 1);
    CHECK(!abi::ProcedureLinkageSlot(truncated, 0xffc, decode, declared));
    CHECK(!abi::ProcedureLinkageSlot(code, UINT64_MAX - 11, decode, declared));
    return abi::ProcedureLinkageSlot(code, 0xffc, decode, declared);
  };
  for (bool landing : {false, true}) {
    const auto address = landing ? 0x1018u : 24u;
    CHECK(slot(0, false, landing) == address);
    CHECK(slot(0xd503219f, true, landing) == address);
    CHECK(!slot(0, true, landing));
    CHECK(!slot(0xd503219f, false, landing));
    CHECK(!slot(0xd50321df, true, landing));  // Different key selection
    CHECK(!slot(0xd503211f, true, landing));  // Different operation
    CHECK(!slot(0xd503201f, true, landing));  // Unrelated hint
  }
}

void CallbackPaths() {
  using artifact::ForwardedInput;
  using artifact::FunctionArgument;
  // Two equal paths, a cycle back to the receiver and a different slot.
  // The first path wins even though the competing caller has a smaller ID.
  const FunctionArgument edges[] = {
      {9, 0, 1, ForwardedInput{4, false}, 2},
      {3, 4, 1, ForwardedInput{4, false}, 2},
      {5, 8, 3, ForwardedInput{6, false}, 4},
      {5, 12, 9, ForwardedInput{6, true}, 4},
      {1, 16, 5, ForwardedInput{2, false}, 6},
      {7, 20, 5, std::size_t{8}, 6},
      {7, 24, 1, std::size_t{8}, 3},
      {7, 28, 1, std::size_t{8}, 2}};
  const artifact::CallbackForwarding paths(edges);
  for (bool direct : {false, true}) {
    unsigned visited = 0;
    paths.Trace(1, 2, [&](const FunctionArgument& seed, const auto& chain) {
      if (direct && !visited) {
        CHECK(&seed == &edges[7] && chain.empty());
      } else {
        CHECK(&seed == &edges[5] && chain.size() == 2);
        CHECK(chain[0] == &edges[3] && chain[1] == &edges[0]);
      }
      ++visited;
    }, direct);
    CHECK(visited == (direct ? 2 : 1));
  }
  paths.Trace(1, 3, [](const auto&, const auto&) { CHECK(false); });
}

void CallViews() {
  {
    // One physical BLR X30, two independent emissions. Each render
    // consumes the same immutable proof once, before overwriting the link.
    std::vector<native::Point> points(2);
    points[0].operation = std::get<native::Operation>(arm64::Baseline(0xd63f03c0u, 0));
    points[0].operation->value = 0x1004;
    points[1].operation = std::get<native::Operation>(arm64::Baseline(0xd65f03c0u, 4));
    const artifact::DispatchTarget arms[]{{1, 0x2000}};
    native::GuardedCall guard{&points[0], {0, 0}, 30, 0x1004, {arms, ir::TargetEvidence::kCandidates}};
    auto layout = native::PlanControl(points);
    layout.dispatch = {&guard, 1};
    const auto render = [&](const auto& graph) {
      return arm64::Render({graph, layout, graph.size(), artifact::ByteOrder::kLittle});
    };
    const auto rejected = [](const auto& result, std::string_view reason = "mismatched_guarded_call") {
      const auto* error = std::get_if<artifact::Failure>(&result);
      CHECK(error && error->stage == artifact::Stage::kRender && error->reason == reason);
    };
    for (unsigned i = 0; i < 2; ++i) {
      const auto result = render(points);
      const auto* source = std::get_if<artifact::Source>(&result);
      CHECK(source && source->text.find("switch (s.x30)") < source->text.find("s.x30 = "));
      CHECK(source->text.find("s.x30 = ") != std::string::npos);
      CHECK(source->text.find("incomplete_before(0)") != std::string::npos);
    }
    const auto foreign = points;
    rejected(render(foreign));
    // A closed no-return proof cannot be imported into a projection
    // that must handle a fresh external reply or a matched guard.
    CHECK(native::VerifyOpenControl(points, layout));
    points[0].ordinary_call_no_return = true;
    rejected(render(points));
    CHECK(!native::VerifyOpenControl(points, layout));
    points[0].ordinary_call_no_return = false;
    CHECK(native::VerifyOpenControl(points, layout));
    CHECK(std::holds_alternative<artifact::Source>(render(points)));
    layout.scalars.constant_result = 0;
    rejected(render(points), "conflicting_dispatch_layout");
    layout.scalars.constant_result.reset();
    points[0].operation->symbolic_pc = true;
    rejected(render(points));
    points[0].operation->symbolic_pc = false;
    points[0].operation->relocated_call = true;
    rejected(render(points));
    points[0].operation->relocated_call = false;
    guard.site.position = 1;
    rejected(render(points));
    guard.site.position = 0;
    points[0].original_word = 3;
    rejected(render(points));
    points[0].original_word = 0;
    guard.reg = 2;
    rejected(render(points));
    guard.reg = 30;
    ++guard.link;
    rejected(render(points));
    --guard.link;
    guard.targets.evidence = ir::TargetEvidence::kExhaustive;
    rejected(render(points));
    guard.targets.evidence = ir::TargetEvidence::kCandidates;
    points[0].operation->op = Op::kTailCall;
    rejected(render(points));
    points[0].operation->op = Op::kCall;
    using Kind = native::LayoutRange::Kind;
    layout.ranges = {{Kind::kBlock, 1, 2}};
    rejected(render(points), "omitted_guarded_call");
    layout.ranges = {{Kind::kBlock, 0, 1}, {Kind::kBlock, 0, 2}};
    rejected(render(points));
  }
  {
    // Save LR, BLR X3, restore LR, RET. Querying the guarded projection
    // first must not require a previous source export of its targets.
    constexpr std::uint8_t caller[] = {0xfd, 0x7b, 0xbf, 0xa9, 0x60, 0, 0x3f, 0xd6,
                                       0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t leaf[] = {0, 4, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t unknown[] = {0x60, 0, 0x3f, 0xd6, 0xc0, 3, 0x5f, 0xd6};
    const artifact::Function functions[]{
        {artifact::VirtualAddress{0x1000}, artifact::Evidence::kDefinedFunction, "caller", caller, {}},
        {artifact::VirtualAddress{0x1100}, artifact::Evidence::kDefinedFunction, "leaf", leaf, {}},
        {artifact::VirtualAddress{0x1200}, artifact::Evidence::kDefinedFunction, "unknown", unknown, {}}};
    const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
    const std::size_t candidates[]{2, 1, 0, 2, 1, SIZE_MAX};
    std::string reference;
    for (bool warm : {true, false}) {
      const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      if (warm) {
        (void)index.Recover(1);
        (void)index.Recover(2);
      }
      for (unsigned repeat = 0; repeat < 2; ++repeat) {
        const auto body = index.RecoverDispatch(0, candidates, {});
        CHECK(body && body->targets.size() == 1);
        if (!body || body->targets.size() != 1) continue;
        CHECK(body->offset == 4 && body->target_register == 3 && !body->exhaustive);
        CHECK(body->targets.front().function == 1 && body->on_match.return_convention);
        artifact::RecoveryEvidence observed;
        CHECK(std::holds_alternative<artifact::Source>(index.Recover(1, nullptr, 0, {}, &observed)));
        CHECK(observed.summary.entry_guarantees == body->on_match && body->on_match.terminates);
        CHECK(std::holds_alternative<artifact::Failure>(index.Recover(0, nullptr, 0, {}, &observed)));
        CHECK(observed.summary.decoded && observed.summary.entry_guarantees == artifact::EntryGuarantees{});
        CHECK(body->checked_dependencies.empty() && !body->targets.front().checked_return);
        if (reference.empty()) reference = body->text;
        CHECK(!reference.empty() && body->text == reference);
      }
      CHECK(!index.RecoverDispatch(0, std::span(candidates).first(1), {}));
    }

    {
      constexpr std::uint8_t jump[]{0x60, 0, 0x1f, 0xd6};  // BR X3
      const artifact::Function jumps[]{
          {artifact::VirtualAddress{0x1000}, artifact::Evidence::kDefinedFunction, "jump", jump, {}},
          functions[1], functions[2]};
      const native::CallIndex index(jumps, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      using Boundary = artifact::RecoveryEvidence::JumpBoundary;
      CHECK(!index.RecoverDispatch(0, candidates, {}));
      CHECK(!index.RecoverDispatch(0, candidates, {}, {}, Boundary{0, 2}));
      CHECK(!index.RecoverDispatch(0, candidates, {}, {}, Boundary{4, 3}));
      CHECK(!index.RecoverDispatch(2, candidates, {}, {}, Boundary{0, 3}));  // BLR
      const auto guarded = index.RecoverDispatch(0, candidates, {}, {}, Boundary{0, 3});
      CHECK(guarded && guarded->tail && guarded->targets.size() == 1 &&
            guarded->targets.front().function == 1 && !guarded->exhaustive);
      CHECK(!index.RecoverDispatch(0, candidates, {}));
    }

    {
      // Save LR, call, restore LR, BR X3. Same target register at two
      // different evaluation points does not imply the same dispatch.
      constexpr std::uint8_t indirect[]{0xfd, 0x7b, 0xbf, 0xa9, 0x60, 0, 0x3f, 0xd6,
                                        0xfd, 0x7b, 0xc1, 0xa8, 0x60, 0, 0x1f, 0xd6};
      constexpr std::uint8_t direct[]{0xfd, 0x7b, 0xbf, 0xa9, 0x3f, 0, 0, 0x94,
                                      0xfd, 0x7b, 0xc1, 0xa8, 0x60, 0, 0x1f, 0xd6};
      constexpr std::uint8_t lost_link[]{0x60, 0, 0x3f, 0xd6, 0x60, 0, 0x1f, 0xd6};
      const artifact::Function mixed_calls[]{
          {artifact::VirtualAddress{0x1000}, artifact::Evidence::kDefinedFunction, "direct", direct, {}},
          functions[1],
          {artifact::VirtualAddress{0x1200}, artifact::Evidence::kDefinedFunction, "other", leaf, {}},
          {artifact::VirtualAddress{0x1300}, artifact::Evidence::kDefinedFunction, "both", indirect, {}},
          {artifact::VirtualAddress{0x1400}, artifact::Evidence::kDefinedFunction, "lost", lost_link, {}}};
      const native::CallIndex index(mixed_calls, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      const std::size_t first[]{1}, last[]{2};
      using Boundary = artifact::RecoveryEvidence::JumpBoundary;
      const Boundary tail{12, 3};
      const artifact::DispatchProposal prior{4, 3, first}, swapped{12, 3, first}, entry{0, 3, first};
      CHECK(!index.RecoverDispatch(3, last, {}, {}, tail));
      CHECK(!index.RecoverDispatch(3, last, {}, {&swapped, 1}, tail));
      CHECK(!index.RecoverDispatch(4, last, {}, {&entry, 1}, Boundary{4, 3}));
      const auto separate = index.RecoverDispatch(3, first, {}, {&prior, 1}, tail);
    CHECK(separate && separate->AdditionalTargets(0).size() == 1 &&
          separate->AdditionalTargets(0).data() != separate->targets.data());
    const auto single = index.RecoverDispatch(0, last, {}, {}, tail);
      CHECK(single && single->tail && single->offset == 12 && single->targets.size() == 1 &&
            single->targets[0].function == 2 && single->additional_sites.empty());
      // Feed a classified callback through the same request as export.
      // A prior BLR reads the same register but cannot claim the tail arm.
      artifact::CallSummary summary;
      summary.decoded = true;
      summary.calls.push_back({4, false, 3});
      summary.calls.push_back({12, true, 3});
      artifact::Failure failure{12, "unproven_register_target", artifact::Stage::kControl};
      failure.call_origin = artifact::IndirectCallOrigin{3, 3};
      const auto site = artifact::BindCallbackSite(summary, failure, {}, {});
      CHECK(site && site->index == 1 && site->request.tail);
      const auto both = index.RecoverDispatch(3, last, {}, {&prior, 1}, site->request.TailBoundary());
      CHECK(both && site->request.Accepts(*both));
      auto relocated = std::to_array(mixed_calls);
      relocated[3].start = artifact::VirtualAddress{0x1200 - sizeof(indirect)};
      const native::CallIndex other(relocated, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      const auto relocated_body = other.RecoverDispatch(3, last, {}, {&prior, 1}, tail);
      CHECK(relocated_body.has_value());
      CHECK(!other.ValidateDispatch(site->request, *both, 3, last, {}, {&prior, 1}));
      CHECK(index.ValidateDispatch(site->request, *both, 3, last, {}, {&prior, 1}));
      const auto publish_tail = [&] {
        return other.ValidateDispatch(site->request, *relocated_body, 3, last, {}, {&prior, 1});
      };
      CHECK(publish_tail());
      // The forwarded target cannot name a point inside the caller.
      relocated[3].start = artifact::VirtualAddress{0x1200 - sizeof(indirect) + 4};
      CHECK(!publish_tail());
      relocated[3].start = artifact::VirtualAddress{0x1200 - sizeof(indirect)};
      CHECK(publish_tail());
      failure.offset = 4;
      const auto ordinary = artifact::BindCallbackSite(summary, failure, {}, {});
      CHECK(ordinary && !ordinary->request.TailBoundary() && !ordinary->request.Accepts(*both));
      auto wrong_transfer = site->request;
      wrong_transfer.tail = false;
      CHECK(!wrong_transfer.Accepts(*both));
      CHECK(both && both->tail && both->offset == 12 && both->targets.size() == 1 &&
            both->targets[0].function == 2 && both->additional_sites.size() == 1 &&
            both->additional_sites[0].offset == 4 && both->AdditionalTargets(0).size() == 1 &&
            both->AdditionalTargets(0)[0].function == 1 && both->stops.size() == 2);
      CHECK(!index.RecoverDispatch(3, last, {}, {&prior, 1}));
    }

    // A separate direct continuation (BL 0x1300) needs its own contract.
    // Reject an unbound BLR before solving any candidate. Repeated projections
    // solve the caller again but neither closed leaf.
    constexpr std::uint8_t mixed[] = {0xfd, 0x7b, 0xbf, 0xa9, 0x60, 0, 0x3f, 0xd6,
                                      0xbe, 0, 0, 0x94, 0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t twice[] = {0xfd, 0x7b, 0xbf, 0xa9, 0x60, 0, 0x3f, 0xd6,
                                      0x60, 0, 0x3f, 0xd6, 0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t thrice[] = {0xfd, 0x7b, 0xbf, 0xa9, 0x60, 0, 0x3f, 0xd6,
                                       0x80, 0, 0x3f, 0xd6, 0x60, 0, 0x3f, 0xd6,
                                       0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 3, 0x5f, 0xd6};
    const artifact::Function graph[]{
        {artifact::VirtualAddress{0x1000}, artifact::Evidence::kDefinedFunction, "mixed", mixed, {}},
        functions[1],
        {artifact::VirtualAddress{0x1300}, artifact::Evidence::kDefinedFunction, "direct", leaf, {}},
        {artifact::VirtualAddress{0x1400}, artifact::Evidence::kDefinedFunction, "twice", twice, {}},
        {artifact::VirtualAddress{0x1500}, artifact::Evidence::kDefinedFunction, "thrice", thrice, {}}};
    static thread_local unsigned leaf_solves;
    leaf_solves = 0;
    const native::CallIndex cold(graph, native::AddressModel::kFixed, target,
        [](const native::Flow& flow, const native::Target& policy, native::detail::CallEffects& effects) {
          if (flow.calls.empty()) ++leaf_solves;
          return native::detail::Solve<abi::Aapcs64>(flow, policy, effects);
        });
    const std::size_t only_leaf[]{1};
    CHECK(!cold.RecoverDispatch(3, only_leaf, {}) && !leaf_solves);
    const std::size_t other_leaf[]{2};
    for (const artifact::DispatchProposal invalid : {
             artifact::DispatchProposal{4, 4, other_leaf}, {12, 3, other_leaf}, {4, 3, {}}})
      CHECK(!cold.RecoverDispatch(3, only_leaf, {}, {&invalid, 1}) && !leaf_solves);
    const artifact::DispatchProposal earlier{4, 3, other_leaf};
    const auto later = cold.RecoverDispatch(3, only_leaf, {}, {&earlier, 1});
    CHECK(later && later->offset == 8 && later->additional_sites.size() == 1);
    CHECK(later->additional_sites[0].offset == 4 && later->AdditionalTargets(0).size() == 1 &&
          later->AdditionalTargets(0)[0].function == 2 && later->targets.front().function == 1);
    const artifact::DispatchSite request{8, 3};
    const auto publish = [&](const auto& body) {
      return cold.ValidateDispatch(request, body, 3, only_leaf, {}, {&earlier, 1});
    };
    CHECK(publish(*later));
    // One surviving address can occur anywhere in an unsorted table.
    const std::size_t observed[]{2, 1, 2, 2};
    CHECK(cold.ValidateDispatch(request, *later, 3, observed, {}, {&earlier, 1}));
    CHECK(!cold.ValidateDispatch(request, *later, 3, std::span(observed).last(2), {}, {&earlier, 1}));
    // The same directory is insufficient without a closed proof. Checking
    // must not trigger a solve, including when just one group is missing.
    static thread_local unsigned pending_solves;
    pending_solves = 0;
    const native::CallIndex pending(graph, native::AddressModel::kFixed, target,
        [](const native::Flow& flow, const native::Target& policy, native::detail::CallEffects& effects) {
          ++pending_solves;
          return native::detail::Solve<abi::Aapcs64>(flow, policy, effects);
        });
    const auto validate_pending = [&] {
      return pending.ValidateDispatch(request, *later, 3, only_leaf, {}, {&earlier, 1});
    };
    CHECK(!validate_pending() && pending_solves == 0);
    (void)pending.Recover(1);
    CHECK(!validate_pending() && pending_solves == 1);
    (void)pending.Recover(2);
    CHECK(validate_pending() && pending_solves == 2);
    // Recheck both ends of a guard against the publication image. The
    // primary and auxiliary sites have different targets.
    auto changed = std::to_array(graph);
    const native::CallIndex alternate(changed, native::AddressModel::kFixed, target,
                                      native::detail::Solve<abi::Aapcs64>);
    const auto revised = alternate.RecoverDispatch(3, only_leaf, {}, {&earlier, 1});
    CHECK(revised.has_value());
    CHECK(!alternate.ValidateDispatch(request, *later, 3, only_leaf, {}, {&earlier, 1}));
    CHECK(!cold.ValidateDispatch(request, *later, 4, only_leaf, {}, {&earlier, 1}));
    auto truncated = *later;
    truncated.image = truncated.image.first(4);
    CHECK(!publish(truncated));
    const auto republish = [&] {
      return alternate.ValidateDispatch(request, *revised, 3, only_leaf, {}, {&earlier, 1});
    };
    CHECK(republish());
    for (auto id : {1, 2, 3}) {
      auto& fn = changed[id];
      fn.refusal = "unavailable";
      CHECK(!republish());
      fn = graph[id];
      fn.fragmented_instructions = 1;
      CHECK(!republish());
      fn = graph[id];
      fn.exceptions = std::make_shared<artifact::ExceptionTable>();
      CHECK(!republish());
      fn = graph[id];
      fn.preemptible = true;
      CHECK(!republish());
      fn = graph[id];
    }
    changed[3].start = artifact::VirtualAddress{UINT64_MAX - 3};
    CHECK(!republish());
    changed[3] = graph[3];
    changed[3].calls.push_back({4, {}});
    CHECK(!republish());
    changed[3] = graph[3];
    changed[0].refusal = "unrelated";
    CHECK(republish());
    auto stale = *later;
    // A consistent intersection cannot establish the inputs to the meet.
    stale.targets.front().on_match.no_memory_read = !stale.targets.front().on_match.no_memory_read;
    stale.on_match = stale.targets.front().on_match;
    CHECK(!publish(stale));
    stale = *later;
    auto& extra = stale.additional_sites.front();
    auto& guarantees = std::get<std::vector<artifact::DispatchTarget>>(extra.arms).front().on_match;
    guarantees.terminates = !guarantees.terminates;
    extra.on_match = guarantees;
    CHECK(!publish(stale));
    stale = *later;
    std::swap(stale.targets, std::get<std::vector<artifact::DispatchTarget>>(stale.additional_sites.front().arms));
    CHECK(!publish(stale));
    stale = *later;
    stale.targets.front().address += 4;
    CHECK(!publish(stale));
    stale = *later;
    stale.additional_sites.front().on_match.terminates = !stale.additional_sites.front().on_match.terminates;
    CHECK(!publish(stale));
    stale = *later;
    stale.targets.push_back(stale.targets.front());
    CHECK(!publish(stale));
    const artifact::DispatchProposal after{8, 3, only_leaf};
    const auto before = cold.RecoverDispatch(3, other_leaf, {}, {&after, 1});
    CHECK(before && before->offset == 4 && before->text == later->text && leaf_solves == 2);
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
      const auto body = cold.RecoverDispatch(0, only_leaf, {});
      CHECK(body && body->targets.size() == 1 && body->targets.front().function == 1);
      CHECK(leaf_solves == 2);
    }

    const auto shared = cold.RecoverDispatch(3, other_leaf, {}, {&earlier, 1});
    CHECK(shared && shared->AdditionalTargets(0).data() == shared->targets.data() &&
          shared->stops.size() == 2 && leaf_solves == 2);
    auto copy = *shared;
    CHECK(copy.AdditionalTargets(0).data() == copy.targets.data() &&
          copy.AdditionalTargets(0).data() != shared->targets.data());
    CHECK(cold.ValidateDispatch(request, copy, 3, other_leaf, {}, {&earlier, 1}));
    CHECK(!cold.ValidateDispatch(request, copy, 3, only_leaf, {}, {&earlier, 1}));
    copy.additional_sites[0].arms = std::size_t{1};
    CHECK(!cold.ValidateDispatch(request, copy, 3, other_leaf, {}, {&earlier, 1}));

    // Same base with a different extent is a different pool. Two other
    // sites share the full pool, while each still reads its own register.
    const std::size_t pool[]{1, 2};
    const auto subset = std::span(pool).first(1);
    artifact::DispatchProposal extras[]{{4, 3, pool}, {8, 4, pool}};
    const artifact::DispatchSite third{12, 3};
    auto triple = cold.RecoverDispatch(4, subset, {}, extras);
    CHECK(triple && triple->stops.size() == 3 && triple->targets.size() == 1 &&
          triple->AdditionalTargets(0).size() == 2 &&
          triple->AdditionalTargets(0).data() == triple->AdditionalTargets(1).data());
    CHECK(cold.ValidateDispatch(third, *triple, 4, subset, {}, extras));
    const auto moved = std::move(*triple);
    CHECK(cold.ValidateDispatch(third, moved, 4, subset, {}, extras));
    *triple = moved;
    CHECK(triple->AdditionalTargets(1).data() != moved.AdditionalTargets(1).data());
    extras[1].candidates = subset;
    CHECK(!cold.ValidateDispatch(third, *triple, 4, subset, {}, extras));
    extras[1].candidates = pool;
    triple->additional_sites[0].arms = std::size_t{0};
    CHECK(triple->AdditionalTargets(1).empty());
    CHECK(!cold.ValidateDispatch(third, *triple, 4, subset, {}, extras));

    // Both BLR and BL can consume the same export-local checked entry.
    // STR X30,[SP,#-16]!; STR W1,[X3]; LDR X30,[SP],#16; RET.
    constexpr std::uint8_t writer[] = {0xfe, 0x0f, 0x1f, 0xf8, 0x61, 0, 0, 0xb9,
                                       0xfe, 7, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    const artifact::Function guarded_graph[]{
        graph[0], graph[1],
        {artifact::VirtualAddress{0x1300}, artifact::Evidence::kDefinedFunction, "writer", writer, {}}};
    leaf_solves = 0;
    const native::CallIndex guarded(guarded_graph, native::AddressModel::kFixed, target,
        [](const native::Flow& flow, const native::Target& policy, native::detail::CallEffects& effects) {
          if (flow.calls.empty()) ++leaf_solves;
          return native::detail::Solve<abi::Aapcs64>(flow, policy, effects);
        });
    CHECK(guarded.RecoverChecked(2) && leaf_solves == 1);
    const auto composed = guarded.RecoverDispatch(0, other_leaf, other_leaf);
    CHECK(composed && composed->targets.size() == 1 && composed->targets.front().checked_return &&
          !composed->on_match.return_convention && !composed->on_match.preserves_caller_frame &&
          composed->checked_dependencies == std::vector<std::size_t>{2});
    CHECK(leaf_solves == 1);
    const artifact::DispatchSite mixed_site{4, 3};
    const std::size_t slots[]{2, 1, 2};
    CHECK(guarded.ValidateDispatch(mixed_site, *composed, 0, slots, other_leaf));
    CHECK(!guarded.ValidateDispatch(mixed_site, *composed, 0, slots, {}));
    auto revoked = *composed;
    revoked.checked_dependencies.clear();
    CHECK(!guarded.ValidateDispatch(mixed_site, revoked, 0, slots, other_leaf));
    revoked = *composed;
    revoked.targets.front().on_match.no_memory_write = true;
    revoked.on_match = revoked.targets.front().on_match;
    CHECK(!guarded.ValidateDispatch(mixed_site, revoked, 0, slots, other_leaf));
    CHECK(!guarded.RecoverDispatch(0, other_leaf, {}) && leaf_solves == 2);
    const auto replay = guarded.RecoverDispatch(0, other_leaf, other_leaf);
    CHECK(replay && composed && replay->text == composed->text && leaf_solves == 2);
    // An unordered table can nominate both a strict leaf and a checked
    // writer. A hit on either address cannot promise the leaf's effects.
    auto combined = guarded.RecoverDispatch(0, slots, other_leaf);
    CHECK(combined && combined->targets.size() == 2 &&
          guarded.ValidateDispatch(mixed_site, *combined, 0, slots, other_leaf));
    CHECK(combined->targets.front().on_match.return_convention &&
          combined->on_match == artifact::EntryGuarantees{});
    combined->on_match = combined->targets.front().on_match;
    CHECK(!guarded.ValidateDispatch(mixed_site, *combined, 0, slots, other_leaf));
  }
  {
    // BLR X3; RET. A rejected neighbour has no adapter but still owns
    // its address range. Test both sorted and reordered function tables.
    constexpr std::uint8_t code[] = {0x60, 0, 0x3f, 0xd6, 0xc0, 3, 0x5f, 0xd6};
    const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
    for (bool reversed : {false, true}) {
      for (auto start : {0xff8u, 0xffcu, 0x1000u, 0x1004u, 0x1008u}) {
        artifact::Function functions[]{
            {artifact::VirtualAddress{0x1000}, artifact::Evidence::kDefinedFunction, "caller", code, {}},
            {artifact::VirtualAddress{start}, artifact::Evidence::kDefinedFunction, "other", code,
             "function_range"}};
        if (reversed) std::swap(functions[0], functions[1]);
        const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                      native::detail::Solve<abi::Aapcs64>);
        artifact::RecoveryEvidence facts;
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
          (void)index.Recover(reversed ? 1 : 0, nullptr, 0, {}, &facts);
          const auto relation = facts.VisitCalls([](const auto&) {});
          CHECK(relation.terminal_faults && !facts.reading.empty());
          CHECK(relation.dispatch == (start == 0xff8 || start == 0x1008));
          (void)index.Recover(reversed ? 0 : 1, nullptr, 0, {}, &facts);
          CHECK(!facts.VisitCalls([](const auto&) {}).dispatch);
        }
      }
    }
  }
  native::Point point;
  point.original_word = 17;
  {
    const artifact::ReadingCall calls[]{{4, false, 3}, {16, false, 3}, {28, true, 30},
                                        {40, false, 30}};
    std::array<unsigned, 4> order{0, 1, 2, 3};
    do {
      native::CallSiteCursor sites(calls);
      for (auto i : order) {
        CHECK(!sites.Complete());
        CHECK(sites.Consume(calls[i].offset) == &calls[i]);
      }
      CHECK(sites.Complete());
      CHECK(!sites.Consume(40));
    } while (std::next_permutation(order.begin(), order.end()));
    native::CallSiteCursor partial(calls);
    CHECK(partial.Consume(28) && !partial.Consume(28));
    CHECK(partial.Consume(4) && !partial.Consume(4));
    CHECK(!partial.Consume(20) && !partial.Consume(44));
    CHECK(partial.Consume(40) && !partial.Complete());
    const artifact::ReadingCall duplicates[]{{4, false}, {4, true}};
    native::CallSiteCursor repeated(duplicates);
    CHECK(!repeated.Consume(4) && !repeated.Complete());
    const artifact::ReadingCall unsorted[]{{4, false}, {28, true}, {16, false}};
    native::CallSiteCursor malformed(unsorted);
    CHECK(!malformed.Consume(28));

    // Retire a long ordered prefix, then cross two bitmap boundaries.
    // Compare both delayed and immediate overflow allocation with an
    // independent set of consumed physical positions.
    std::vector<artifact::ReadingCall> large;
    for (unsigned i = 0; i < 212; ++i) large.push_back({i * 4, false});
    for (bool delayed : {false, true}) {
      native::CallSiteCursor cursor(large);
      std::vector<bool> used(large.size());
      std::size_t pending = 0;
      auto consume = [&](unsigned i) {
        CHECK(cursor.Consume(i * 4) == (used[i] ? nullptr : &large[i]));
        used[i] = true;
        while (pending < used.size() && used[pending]) ++pending;
        CHECK(cursor.Complete() == (pending == used.size()));
        if (!cursor.Complete()) CHECK(cursor.PendingOffset() == pending * 4);
      };
      for (unsigned i = 0; i < 80; ++i) consume(i);
      CHECK(!cursor.Consume(large.back().offset + 4));
      consume(144);
      if (delayed)
        for (unsigned i = 80; i < 146; ++i) consume(i);
      for (unsigned i : {209, 208, 146, 145, 144, 145, 209}) consume(i);
      for (unsigned i = 212; i > 80; --i) consume(i - 1);
      CHECK(cursor.Complete());
    }
  }
  point.operation = native::Operation{Op::kCall};
  point.operation->register_target = true;
  point.operation->left = 30;
  point.target_observed = true;
  const auto call = native::ProjectCall(point, 2);
  CHECK(call && call->site.position == 2 && call->HasLocalContinuation());
  using Operand = native::TransferOperand;
  static_assert(sizeof(native::TransferOperands) == sizeof(const native::Operation*));
  CHECK(&call->inputs.operation == &*point.operation);
  CHECK(call->MatchReads(1, [](auto ordinal, Operand input) {
    return ordinal == 0 && input.role == Operand::Role::kTarget && input.reg == 30 && !input.stack;
  }));
  CHECK(!call->inputs.At(1) && !call->MatchReads(0, [](auto, auto) { return true; }));
  CHECK(!call->MatchReads(1, [](auto, Operand input) { return input.reg == 9; }));
  CHECK(call->Unresolved().ReadsTarget() && !call->Unresolved().ExactTransfer());
  const artifact::DispatchSite request{68, 9};
  artifact::GuardedDispatch body{"guard", 68, 9, {{1, 512}}};
  CHECK(request.Accepts(body));
  body.offset = 72;
  CHECK(!request.Accepts(body));
  body.offset = 68;
  body.target_register = 10;
  CHECK(!request.Accepts(body));
  body.target_register = 9;
  body.exhaustive = true;
  CHECK(!request.Accepts(body));
  // A filtered summary may expose only one call. Its cardinality cannot
  // strengthen or weaken the assumptions of a conditional spill replay.
  artifact::CallSummary summary;
  summary.decoded = true;
  summary.calls.push_back({68, false, 9});
  artifact::Failure refusal{68, "unproven_register_target", artifact::Stage::kControl};
  artifact::FrameCallbackCandidate candidate{68, {9, 3}, false};
  const auto project = [&] { return artifact::BindCallbackSite(summary, refusal, {}, candidate); };
  using Scope = artifact::CallbackSite::Scope;
  const auto preserved = project();
  CHECK(preserved && preserved->scope == Scope::kPreservedFrame && preserved->argument == 3);
  summary.calls.push_back({72, false, 9});
  candidate.requires_disjoint_field_stores = true;
  const auto isolated = project();
  CHECK(isolated && isolated->scope == Scope::kIsolatedFrame);
  candidate.offset = 72;
  CHECK(!project());
  candidate.offset = 68;
  candidate.origin.target_register = 10;
  CHECK(!project());

  {
    auto& input = summary.calls.front();
    input.target_input = 3;
    input.input_requires_preservation = true;
    candidate.origin.target_register = 9;
    const auto isolated_input = project();
    CHECK(isolated_input && isolated_input->scope == Scope::kIsolatedFrame);
    input.target_input = 4;
    CHECK(!project());
    refusal.call_origin = artifact::IndirectCallOrigin{9, 3};
    CHECK(!artifact::BindCallbackSite(summary, refusal, {}, {}));
    input.target_input = 3;
    const auto normal_input = project();
    CHECK(normal_input && normal_input->scope == Scope::kNormal);
    input.input_requires_preservation = false;
    CHECK(project().value().scope == Scope::kBeforeResumption);
    summary.open_control = true;
    CHECK(project().value().scope == Scope::kNormal);
    summary.open_control = false;
    summary.incomplete_continuation = true;
    CHECK(project().value().scope == Scope::kNormal);
    summary.incomplete_continuation = false;
    input.target_input.reset();
    CHECK(project().value().scope == Scope::kNormal);
    input.target_input = 3;
    input.input_requires_preservation = true;
    candidate.origin.entry_register = 4;
    CHECK(!project());
    refusal.call_origin.reset();
    artifact::EntryStop stop{68, artifact::EntryStop::Kind::kCall,
                             artifact::RegisterDestination{9, false}};
    auto& target = std::get<artifact::RegisterDestination>(stop.destination);
    target.entry_register = 4;
    CHECK(!artifact::BindCallbackSite(summary, refusal, {&stop, 1}, {}));
    target.entry_register = 3;
    const auto prefix = artifact::BindCallbackSite(summary, refusal, {&stop, 1}, {});
    CHECK(prefix && prefix->scope == Scope::kPrefix);
    std::array observations{stop, stop};
    const auto bind = [&] { return artifact::BindCallbackSite(summary, refusal, observations, {}); };
    CHECK(!bind());
    observations[1].offset = 72;
    CHECK(bind().has_value());
    std::swap(observations[0], observations[1]);
    CHECK(bind().has_value());
    refusal.stage = artifact::Stage::kRender;
    CHECK(!bind());
    refusal.stage = artifact::Stage::kControl;
    target.load.emplace().index_width = 64;
    CHECK(!artifact::BindCallbackSite(summary, refusal, {&stop, 1}, {}));
    target.load.reset();

    artifact::CallSummary jump;
    jump.decoded = true;
    stop.kind = artifact::EntryStop::Kind::kJump;
    target.frame = artifact::ExitFrame::kRestored;
    CHECK(artifact::BindJumpCallback(jump, refusal, {&stop, 1}).has_value());
    const std::array repeated{stop, stop};
    CHECK(!artifact::BindJumpCallback(jump, refusal, repeated));
    target.load.emplace().index_width = 64;
    CHECK(!artifact::BindJumpCallback(jump, refusal, {&stop, 1}));
    target.load.reset();
    stop.kind = artifact::EntryStop::Kind::kCall;
    // Entry identities alone authorize neither an address nor a guard.
    CHECK(!artifact::BindCallbackSite(summary, refusal, {}, {}));
    summary.calls.pop_back();
    target.entry_register.reset();
    target.load.emplace().index_width = 64;
    CHECK(!artifact::IsOpenTableCall(summary, stop));
    input.target_input.reset();
    CHECK(artifact::DescribeBinding(input).conflicting);
    input.input_requires_preservation = false;
    CHECK(artifact::IsOpenTableCall(summary, stop));
  }

  artifact::CheckedContinuations continuations;
  summary.calls = {{68, false, {}, artifact::VirtualAddress{512}, 1}};
  CHECK(continuations.Observe(0, summary));
  summary.calls[0].requires_preservation = true;
  CHECK(!continuations.Observe(0, summary));
  summary.calls[0].requires_preservation = false;
  summary.calls[0].address.reset();
  CHECK(!continuations.Observe(0, summary));
  summary.calls[0].address = artifact::VirtualAddress{512};
  summary.calls[0].target_register = 9;
  CHECK(continuations.Observe(0, summary));
  summary.calls[0].image_relative = true;
  CHECK(continuations.Observe(0, summary));
  summary.calls[0].tail = true;
  CHECK(!continuations.Observe(0, summary));
  summary.calls[0].tail = false;
  summary.calls[0].requires_preservation = true;
  CHECK(!continuations.Observe(0, summary));
  summary.calls[0].image_relative = false;
  CHECK(!continuations.Observe(0, summary));
  summary.calls[0].requires_preservation = false;
  summary.calls[0].target_register.reset();
  CHECK(continuations.Observe(0, summary));
  summary.calls.front().target_input = 0;
  CHECK(!continuations.Observe(0, summary));
  summary.calls.front().target_register = 9;
  CHECK(!continuations.Observe(0, summary));
  summary.calls.front().address.reset();
  summary.calls.front().function.reset();
  CHECK(artifact::DescribeBinding(summary.calls.front()).resolution == "unknown");
  summary.calls.front().target_register.reset();
  CHECK(artifact::DescribeBinding(summary.calls.front()).conflicting);

  artifact::ReadingCall edge{68, false, 9, artifact::VirtualAddress{512}};
  const auto imported = artifact::ImportWrite{4, {2048}, 0, 8, 0};
  edge.imported = &imported;
  const auto binding = native::ProjectBinding(edge);
  CHECK(binding && binding->ReadsTarget() && binding->ExactTransfer());
  CHECK(binding->indirection == ir::CallIndirection::kImport);
  CHECK(binding->first_hop == ir::TargetOwner::kInternal &&
        binding->linkage == ir::TargetOwner::kExternal);
  CHECK(artifact::DescribeBinding(edge).implementation == "unknown");
  CHECK(!binding->ExactLocalEntry() && binding->implementation == ir::Implementation::kUnknown);
  auto inconsistent = *binding;
  inconsistent.implementation = ir::Implementation::kLocalEntry;
  CHECK(!inconsistent.ExactLocalEntry());  // External linkage remains a veto.
  const artifact::ProcedureDefinition definition{7, {2056}, {768}, "service"};
  auto via_stub = edge;
  via_stub.procedure_definition = &definition;
  CHECK(!native::ProjectBinding(via_stub));  // Cannot also be an import.
  via_stub.imported = nullptr;
  const auto stub = native::ProjectBinding(via_stub);
  CHECK(stub && stub->ReadsTarget() && stub->ExactTransfer() && !stub->ExactLocalEntry());
  CHECK(stub->indirection == ir::CallIndirection::kDefinition);
  inconsistent = *stub;
  inconsistent.implementation = ir::Implementation::kLocalEntry;
  CHECK(!inconsistent.ExactLocalEntry());
  CHECK(stub->first_hop == ir::TargetOwner::kInternal && stub->linkage == ir::TargetOwner::kUnknown &&
        stub->implementation == ir::Implementation::kUnknown);
  via_stub.requires_preservation = true;
  CHECK(!native::ProjectBinding(via_stub));
  via_stub.requires_preservation = false;
  via_stub.function = 0;
  CHECK(!native::ProjectBinding(via_stub));
  const artifact::ProcedureResolver resolver{{2064}, {784}};
  auto selected = edge;
  selected.procedure_resolver = &resolver;
  CHECK(!native::ProjectBinding(selected));
  selected.imported = nullptr;
  selected.procedure_definition = &definition;
  CHECK(!native::ProjectBinding(selected));
  selected.procedure_definition = nullptr;
  const auto indirect_result = native::ProjectBinding(selected);
  CHECK(indirect_result && indirect_result->indirection == ir::CallIndirection::kResolver);
  inconsistent = *indirect_result;
  inconsistent.implementation = ir::Implementation::kLocalEntry;
  CHECK(!inconsistent.ExactLocalEntry());
  {
    artifact::CallSummary report;
    report.calls = {edge, selected};
    report.calls.front().offset = 4;
    const artifact::Failure failure{68, "unresolved_call_target", artifact::Stage::kControl};
    const auto explain = [&] { return artifact::DescribeUnboundCall(failure, report); };
    CHECK(!explain());
    report.decoded = true;
    CHECK(explain() && explain()->call_index == 1 && explain()->binding == "resolver_result");
    report.calls.push_back(selected);
    CHECK(!explain());
    report.calls.pop_back();
    report.calls.back().tail = true;
    CHECK(!explain());
    report.calls.back() = edge;
    report.calls.back().procedure_resolver = &resolver;
    CHECK(!explain());
    report.calls.back().procedure_resolver = nullptr;
    report.calls.back().imported = nullptr;
    report.calls.back().requires_preservation = true;
    CHECK(!explain());
    report.calls.back().requires_preservation = false;
    CHECK(explain() && explain()->binding == "transfer_only");
    report.calls.back().function = 0;
    CHECK(!explain());
    report.calls.pop_back();
    CHECK(!explain());
  }
  CHECK(indirect_result && indirect_result->ExactTransfer() && !indirect_result->ExactLocalEntry() &&
        indirect_result->first_hop == ir::TargetOwner::kInternal &&
        indirect_result->implementation == ir::Implementation::kUnknown);
  selected.function = 0;
  CHECK(!native::ProjectBinding(selected));
  auto resolved = edge;
  resolved.imported = nullptr;
  CHECK(!native::ProjectBinding(resolved)->ExactLocalEntry());
  resolved.function = 0;
  const auto indirect = native::ProjectBinding(resolved);
  CHECK(indirect && indirect->ReadsTarget() && indirect->ExactLocalEntry());
  CHECK(indirect->implementation == ir::Implementation::kLocalEntry);
  resolved.target_register.reset();
  const auto direct = native::ProjectBinding(resolved);
  CHECK(direct && !direct->ReadsTarget() && direct->ExactLocalEntry());
  resolved.function.reset();
  CHECK(!native::ProjectBinding(resolved)->ExactLocalEntry());
  edge.requires_preservation = true;
  CHECK(!native::ProjectBinding(edge));
  edge.imported = nullptr;
  const auto conditional = native::ProjectBinding(edge);
  CHECK(conditional && conditional->ReadsTarget() && !conditional->ExactTransfer());
  CHECK(conditional->address == ir::AddressProof::kConditionalDataFlow);
  edge.function = 0;
  CHECK(!native::ProjectBinding(edge));
  edge.requires_preservation = false;
  edge.imported = &imported;
  CHECK(!native::ProjectBinding(edge) && artifact::DescribeBinding(edge).conflicting);
  edge.imported = nullptr;
  edge.preemptible = true;
  CHECK(!native::ProjectBinding(edge));
  edge.function.reset();
  CHECK(artifact::DescribeBinding(edge).implementation == "preemptible");
  const auto interposable = native::ProjectBinding(edge);
  CHECK(interposable && interposable->ExactTransfer() && !interposable->ExactLocalEntry() &&
        interposable->implementation == ir::Implementation::kPreemptible);
  edge.preemptible = false;
  const artifact::DirectCallFixup fixup{68, {3, 16}, false};
  edge.relocation = &fixup;
  edge.section_target = fixup.target;
  CHECK(!native::ProjectBinding(edge));
  edge.address.reset();
  CHECK(!native::ProjectBinding(edge));
  edge.target_register.reset();
  CHECK(artifact::DescribeBinding(edge).evidence == "relocation");
  CHECK(!native::ProjectBinding(edge)->ExactLocalEntry());
  edge.function = 1;
  CHECK(native::ProjectBinding(edge)->ExactLocalEntry());
  edge.function.reset();
  edge.section_target->section = 4;
  CHECK(!native::ProjectBinding(edge));
  edge.section_target = fixup.target;
  edge.tail = true;
  CHECK(!native::ProjectBinding(edge));
  CHECK(call->MatchesTransfer(68, ir::TargetSource::kIndirect, false));
  CHECK(!call->MatchesTransfer(68, ir::TargetSource::kDirect, false));
  CHECK(call->effects.Normal().memory.Writes() && call->effects.BeforeAbrupt().memory.Reads());
  ir::EffectFootprint ordinary;
  ordinary.Include(call->effects);
  CHECK(ordinary.Saturated());
  {
    auto revised = point;
    revised.ordinary_call_no_return = true;
    CHECK(revised.NormalControl() == ir::NormalPath::kTerminal);
    CHECK(!native::ProjectCall(revised, 2)->HasLocalContinuation());
    revised.ordinary_call_no_return = false;
    CHECK(revised.NormalControl() == ir::NormalPath::kFallthrough);
    CHECK(native::ProjectCall(revised, 2)->HasLocalContinuation());
    revised.ordinary_call_no_return = true;
    // The old proof belonged to an ordinary invocation. A replacement
    // tail may forward a result even though it has no local successor.
    revised.operation->op = Op::kTailCall;
    const auto forwarded = native::ProjectCall(revised, 2);
    CHECK(forwarded && forwarded->completion.Opaque());
    CHECK(forwarded->PossibleRoute(ir::CallOutcome::kNormal) == ir::CallRoute::kForward);
    CHECK(!forwarded->HasLocalContinuation() && revised.NormalControl() == ir::NormalPath::kTerminal);
    // A call-only proof cannot erase either occurrence after a rewrite.
    revised.operation = native::Operation{Op::kZero};
    revised.target = 3;
    CHECK(!native::ProjectCall(revised, 2) && revised.InvocationCompletion().Opaque());
    unsigned edges = 0;
    revised.VisitNormalSuccessors(2, [&](unsigned ordinal, ir::FlowEdgeKind kind, std::size_t target) {
      CHECK(ordinal == edges++ && target == 3);
      CHECK(kind == (ordinal ? ir::FlowEdgeKind::kFallthrough : ir::FlowEdgeKind::kTaken));
    });
    CHECK(edges == 2);
    revised.operation = native::Operation{Op::kNop};
    CHECK(revised.NormalControl() == ir::NormalPath::kFallthrough);
  }
  point.operation->op = Op::kTailCall;
  point.operation->register_target = false;
  const auto tail = native::ProjectCall(point, 2);
  CHECK(tail && !tail->HasLocalContinuation() && tail->MatchesTransfer(68, ir::TargetSource::kDirect, true));
  CHECK(tail->NormalControl() == ir::NormalPath::kTerminal);
  CHECK(tail->PossibleRoute(ir::CallOutcome::kNormal) == ir::CallRoute::kForward);
  CHECK(tail->PossibleRoute(ir::CallOutcome::kNoReturn) == ir::CallRoute::kStop);
  CHECK(tail->PossibleRoute(ir::CallOutcome::kFault) == ir::CallRoute::kFault);
  CHECK(tail->PossibleRoute(ir::CallOutcome::kThrow) == ir::CallRoute::kUnwind);
  {
    auto closed = *tail;
    closed.completion.Establish(ir::CallGuarantee::kNoThrow);
    CHECK(!closed.PossibleRoute(ir::CallOutcome::kThrow));
    CHECK(closed.PossibleRoute(ir::CallOutcome::kFault) == ir::CallRoute::kFault);
    closed.completion.Revoke(ir::CallGuarantee::kNoThrow);
    closed.completion.Establish(ir::CallGuarantee::kNoFault);
    CHECK(!closed.PossibleRoute(ir::CallOutcome::kFault));
    CHECK(closed.PossibleRoute(ir::CallOutcome::kThrow) == ir::CallRoute::kUnwind);
    CHECK(closed.PossibleRoute(ir::CallOutcome::kNormal) == ir::CallRoute::kForward);
    CHECK(!closed.HasLocalContinuation());
  }
  CHECK(!tail->inputs.TargetRegister() && !tail->inputs.At(0));
  CHECK(tail->MatchReads(0, [](auto, auto) { return false; }));
  CHECK(!tail->MatchReads(1, [](auto, auto) { return true; }));
  CHECK(tail->effects.abrupt == ir::Completion::kUnknown);
  ir::EffectFootprint forwarded;
  forwarded.Include(tail->effects);
  CHECK(forwarded.Saturated());
  CHECK(!ir::CallContract::FromCompletion(tail->effects.abrupt)
             .Proves(ir::CallGuarantee::kNoNormalReturn));
  point.operation->register_target = true;
  point.operation->right = 30;
  point.operation->pointer_action = native::PointerAction::kAuthenticateCodeA;
  const auto repeated = native::ProjectCall(point, 2);
  CHECK(repeated && !repeated->HasLocalContinuation());
  ir::EffectFootprint authentication, invocation;
  authentication.Include(native::ProjectEffects(*point.operation));
  invocation.Include(repeated->effects);
  CHECK(!authentication.Saturated() && invocation.Saturated());
  CHECK(repeated->MatchReads(2, [](auto ordinal, Operand input) {
    return input.reg == 30 && !input.stack &&
           input.role == (ordinal ? Operand::Role::kModifier : Operand::Role::kTarget);
  }));
  // The target and modifier are separate reads of the same register.
  CHECK(!repeated->MatchWithUnitStrideSuffix(2, 2, [](auto i, Operand) { return !i; }));
  auto stale_source = *repeated;
  stale_source.source = ir::TargetSource::kDirect;
  CHECK(!stale_source.MatchReads(2, [](auto, Operand) { return true; }));
  CHECK(!repeated->MatchReads(1, [](auto, auto) { return true; }));
  CHECK(!repeated->MatchReads(2, [](auto ordinal, Operand input) {
    return input.role == (ordinal ? Operand::Role::kTarget : Operand::Role::kModifier);
  }));
  point.operation->op = Op::kLoad;
  CHECK(!native::ProjectCall(point, 2));
  const ir::TargetOwner owners[]{ir::TargetOwner::kInternal, ir::TargetOwner::kExternal};
  ir::CallTargets<ir::TargetOwner> set;
  CHECK(!set.Unique() && set.NeedsFallback());
  set = {std::span(owners).first(1), ir::TargetEvidence::kCandidates};
  CHECK(!set.Unique() && set.NeedsFallback());
  set.evidence = ir::TargetEvidence::kExhaustive;
  CHECK(set.Unique() == owners && !set.NeedsFallback());
  set.entries = owners;
  CHECK(!set.Unique());
  using G = ir::CallGuarantee;
  const auto faults = ir::CallContract::FromCompletion(ir::Completion::kMayFault);
  CHECK(faults.Proves(G::kNoThrow) && !faults.Proves(G::kNoFault));
  CHECK(!faults.Proves(G::kNoNormalReturn) && !faults.Proves(G::kTerminates));
  const auto trap = ir::CallContract::FromCompletion(ir::Completion::kAlwaysFault);
  CHECK(trap.Proves(G::kNoNormalReturn) && trap.Proves(G::kNoThrow));
  CHECK(!trap.NoAbruptExit() && !trap.Proves(G::kNoMemoryWrite));
  using Evidence = ir::TargetEvidence;
  const auto identity = [](ir::CallContract facts) { return facts; };
  ir::CallContract contracts[]{trap, ir::CallContract::FromCompletion(ir::Completion::kAlwaysThrow), {}};
  ir::CallTargets<ir::CallContract> targets{{}, Evidence::kExhaustive};
  CHECK(targets.Evaluate(identity).Unconditional().Opaque());
  targets.entries = std::span(contracts).first(2);
  const auto both = targets.Evaluate(identity).Unconditional();
  CHECK(both.Proves(G::kNoNormalReturn) && !both.Proves(G::kNoFault) &&
        !both.Proves(G::kNoThrow));
  targets.entries = contracts;
  CHECK(targets.Evaluate(identity).Unconditional().Opaque());
  ir::CallContract reader;
  reader.Establish(G::kNoMemoryWrite);
  reader.Establish(G::kNoThrow);
  CHECK(!reader.NoAbruptExit() && !reader.Proves(G::kNoMemoryRead));
  contracts[0] = reader;
  targets.entries = std::span(contracts).first(1);
  CHECK(targets.Evaluate(identity).Unconditional().Proves(G::kNoMemoryWrite));
  targets.evidence = Evidence::kUnresolved;
  unsigned visits = 0;
  const auto unresolved = targets.Evaluate([&](auto facts) { ++visits; return facts; });
  CHECK(!visits && unresolved.OnMatch().Opaque() && unresolved.Unconditional().Opaque());
  targets.evidence = Evidence::kCandidates;
  const auto group = targets.Evaluate(identity);
  CHECK(group.Unconditional().Opaque() && group.OnMatch().Proves(G::kNoMemoryWrite));

  // Re-evaluate the same entries after both membership and proof changes.
  targets.evidence = Evidence::kExhaustive;
  contracts[1] = reader;
  targets.entries = std::span(contracts).first(2);
  CHECK(targets.Evaluate(identity).Unconditional().Proves(G::kNoMemoryWrite));
  contracts[1].Revoke(G::kNoMemoryWrite);
  const auto mixed = targets.Evaluate(identity);
  CHECK(!mixed.Unconditional().Proves(G::kNoMemoryWrite) && mixed.Unconditional().Proves(G::kNoThrow));
  const auto guarded = targets.Evaluate([](auto facts) -> std::optional<ir::CallContract> {
    if (!facts.Proves(G::kNoMemoryWrite)) return std::nullopt;
    return facts;
  });
  CHECK(guarded.Evidence() == Evidence::kCandidates && guarded.OnMatch().Proves(G::kNoMemoryWrite));
  CHECK(guarded.Unconditional().Opaque());
  targets.entries = contracts;
  contracts[0] = {};
  const auto opaque = targets.Evaluate([&](auto facts) { ++visits; return facts; });
  CHECK(visits == 3 && opaque.OnMatch().Opaque() && opaque.Unconditional().Opaque());
  const auto rejected = targets.Evaluate([](auto) { return std::nullopt; });
  CHECK(rejected.Evidence() == Evidence::kCandidates && rejected.OnMatch().Opaque());

  // A checked arm contributes no guarantees. A later stale arm must
  // invalidate the guard, never disappear into an already empty meet.
  targets.evidence = Evidence::kCandidates;
  visits = 0;
  CHECK(!targets.VerifyGuards([&](auto facts) -> std::optional<ir::CallContract> {
    if (++visits == 2) return std::nullopt;
    return facts;
  }));
  CHECK(visits == 2);
  const auto checked = targets.VerifyGuards(identity);
  CHECK(checked && checked->OnMatch().Opaque());
  targets.entries = std::span(contracts).subspan(1, 1);
  const auto one = targets.VerifyGuards(identity);
  CHECK(one && one->OnMatch().Proves(G::kNoThrow) && one->Unconditional().Opaque());
  targets.evidence = Evidence::kUnresolved;
  CHECK(!targets.VerifyGuards(identity));
  targets.evidence = Evidence::kExhaustive;
  targets.entries = {};
  CHECK(!targets.VerifyGuards(identity));
}

// Export representative words only after their effect assertions ran. The
// matrix joins these with independent execution probes by Arm encoding ID.
void RecordScalarAccess(unsigned word) {
  static const auto* directory = std::getenv("ABCD_ARM64_EVIDENCE");
  if (!directory) return;
  static std::ofstream words(std::filesystem::path(directory) / "scalar_access.txt");
  words << word << std::endl;
  CHECK(words.good());
}

void CheckScalarAccess(const native::Operation& op, bool load, unsigned bytes,
                       bool stack, native::MemoryOrder order, bool pair = false,
                       bool exclusive = false) {
  const bool literal = op.memory.mode == native::AddressMode::kLiteral;
  CHECK(op.op == (load ? (literal ? Op::kRelativeLoad : Op::kLoad) : Op::kStore));
  CHECK(op.memory.stack == stack && op.memory.bits == bytes * 8);
  CHECK(op.memory.pair == pair && op.memory.exclusive == exclusive);
  const auto storage = stack ? ir::Storage::kStack : ir::Storage::kAny;
  const auto effects = native::ProjectEffects(op);
  CHECK(effects.abrupt == ir::Completion::kMayFault);
  const bool conditional = exclusive && !load;
  const unsigned steps = pair && !conditional ? 2 : 1;
  const unsigned width = pair && conditional ? 2 * bytes : bytes;
  for (const auto& phase : {effects.Normal(), effects.BeforeAbrupt()}) {
    const auto& access = phase.memory;
    CHECK(access.reads == (load ? storage : ir::Storage::kNone));
    CHECK(access.writes == (load ? ir::Storage::kNone : storage));
    CHECK(access.order == order && access.exclusive == exclusive);
    CHECK(access.conditional == conditional && !access.unprivileged_request);
    CHECK(!access.atomic_transfer && !access.atomic_update);
    CHECK(access.sequence.count == steps && access.sequence.step_bytes == width);
  }
  for (unsigned i = 0; i < steps; ++i) {
    const auto step = effects.FaultAt(i);
    CHECK(step && step->offset == i * width && step->bytes == width);
  }
  CHECK(!effects.FaultAt(steps));
}

void TestScalarAddressing() {
  using enum native::AddressMode;
  using enum native::MemoryOrder;
  for (unsigned kind = 0; kind < 3; ++kind) {
    for (int offset : {-262144, -1, 0, 262143}) {
      const unsigned word = 0x18000000 | (kind << 30) | ((unsigned(offset) & 0x7ffff) << 5);
      const auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(op.memory.mode == kLiteral && op.displacement == 4 * offset);
      CHECK(op.bits == (kind ? 64u : 32u) && op.memory.sign == (kind == 2));
      CheckScalarAccess(op, true, kind == 1 ? 8 : 4, false, kPlain);
      if (offset == 0) RecordScalarAccess(word);
    }
  }
  for (unsigned base : {3u, 31u}) {
    for (unsigned size = 0; size < 4; ++size) {
      for (unsigned kind = 0; kind < 4; ++kind) {
        const auto fields = (size << 30) | (kind << 22) | (base << 5);
        const bool reserved = size >= 2 && kind == 3;
        if (size == 3 && kind == 2) continue;  // Prefetch has its own effects.
        const auto check = [&](unsigned code, native::AddressMode mode, int offset) {
          const auto decoded = arm64::Baseline(fields | code, 0);
          if (reserved) {
            CHECK(std::holds_alternative<native::Failure>(decoded));
            return;
          }
          const auto& op = std::get<native::Operation>(decoded);
          CheckScalarAccess(op, kind != 0, 1u << size, base == 31, kPlain);
          CHECK(op.displacement == offset && op.memory.mode == mode);
          CHECK(op.left == base && op.dst == 0 && op.memory.sign == (kind >= 2));
          CHECK(op.bits == (size == 3 || kind == 2 ? 64u : 32u));
          if (mode == kRegisterOffset) {
            CHECK(op.right == 2 && op.right_extension.width == (code & 8192 ? 64u : 32u));
            CHECK(op.right_extension.sign == bool(code & 32768));
            CHECK(op.distance == (code & 4096 ? size : 0));
          }
          if (base == 3 && !offset) {
            const auto option = (code >> 13) & 7;
            if (mode != kRegisterOffset ||
                (!(code & 4096) && (option == 3 || (!size && option == 2))))
              RecordScalarAccess(fields | code);
          }
          if (op.memory.Writeback() && base != 31)
            CHECK(std::get<native::Failure>(arm64::Baseline(fields | code | base, 0)).reason ==
                  "overlapping_writeback");
        };
        for (unsigned imm : {0u, 1u, 4095u})
          check(0x39000000 | (imm << 10), kOffset, imm << size);
        for (int offset : {-256, -1, 0, 255}) {
          const auto code = 0x38000000 | ((unsigned(offset) & 511) << 12);
          check(code, kOffset, offset);
          check(code | 1024, kPostIndex, offset);
          check(code | 3072, kPreIndex, offset);
        }
        for (unsigned option = 0; option < 8; ++option) {
          const auto code = 0x38220800 | (option << 13);
          if (!(option & 2)) {
            CHECK(std::holds_alternative<native::Failure>(arm64::Baseline(fields | code, 0)));
            continue;
          }
          check(code, kRegisterOffset, 0);
          check(code | 4096, kRegisterOffset, 0);
        }
      }
    }
    constexpr native::AddressMode modes[]{kOffset, kPostIndex, kOffset, kPreIndex};
    for (unsigned size = 0; size < 3; ++size)
      for (unsigned mode = 0; mode < 4; ++mode)
        for (bool load : {false, true})
          for (int imm : {-64, -1, 0, 63}) {
            const auto word = 0x28000400 | (size << 30) | (mode << 23) |
                              (unsigned(load) << 22) | ((unsigned(imm) & 127) << 15) |
                              (base << 5);
            const auto decoded = arm64::Baseline(word, 0);
            if (size == 1 && (!mode || !load)) {
              CHECK(std::holds_alternative<native::Failure>(decoded));
              continue;
            }
            const auto& op = std::get<native::Operation>(decoded);
            const int bytes = size == 2 ? 8 : 4;
            CheckScalarAccess(op, load, bytes, base == 31, kPlain, true);
            CHECK(op.memory.non_temporal == !mode && op.memory.mode == modes[mode]);
            CHECK(op.memory.sign == (size == 1) && op.bits == (size ? 64u : 32u));
            CHECK(op.memory.second == 1 && op.displacement == imm * bytes);
            if (base == 3 && !imm) RecordScalarAccess(word);
            if (load) CHECK(std::get<native::Failure>(arm64::Baseline(word | 1, 0)).reason ==
                            "duplicate_load_destination");
            if ((mode & 1) && base != 31)
              for (auto alias : {base, base << 10})
                CHECK(std::get<native::Failure>(arm64::Baseline(word | alias, 0)).reason ==
                      "overlapping_writeback");
          }
    for (unsigned wide : {0u, 1u})
      for (bool load : {false, true})
        for (bool ordered : {false, true}) {
          const auto word = 0x88200400 | (wide << 30) | (unsigned(load) << 22) |
                            (unsigned(ordered) << 15) | (base << 5);
          for (unsigned status = 0; status < 32; ++status) {
            const auto decoded = arm64::Baseline(word | (status << 16), 0);
            if (load ? status != 31 : status < 2 || (base != 31 && status == base)) {
              CHECK(std::holds_alternative<native::Failure>(decoded));
              continue;
            }
            const auto& op = std::get<native::Operation>(decoded);
            CHECK(op.memory.second == 1 && (load || op.memory.status == status));
            CheckScalarAccess(op, load, 4u << wide, base == 31,
                              ordered ? (load ? kAcquire : kRelease) : kPlain, true, true);
            if (base == 3 && status == (load ? 31u : 2u))
              RecordScalarAccess(word | (status << 16));
          }
        }
  }
}

void TestMemoryControls() {
  using namespace arm64;
  constexpr BlockRegisters values{0xffff0000abcdef01ULL, 7, 3, 8, 5, 1, 2, 6};
  constexpr auto stored = EncodeBlock<true>(values, 0);
  static_assert(stored[0] == 255 && stored[4] == 0 && stored[15] == 7);
  static_assert(DecodeBlock<true>(stored)[0] == 0xffff000000000000ULL);
  static_assert(DecodeBlock<false>(EncodeBlock<false>(values)) == values);

  struct Memory {
    unsigned checks = 0;
    void CheckStackAlignment(std::uint64_t) {
      ++checks;
      throw 1;
    }
    unsigned ReadTag(std::uint64_t) { std::abort(); }
  } memory;
  TagBlockControls controls{ExceptionLevel::kEL0, 64, 32};
  const auto load = [&] {
    return TransferTagBlock<TagBlockAction::kLoad>(memory, controls, 17, true);
  };
  CHECK(!load() && memory.checks == 0);
  controls.level = ExceptionLevel::kEL1;
  for (unsigned bytes : {0u, 8u, 48u, 512u}) {
    controls.tag_bytes = bytes;
    CHECK(!load() && memory.checks == 0);
  }
  controls.tag_bytes = 256;
  try {
    load();
    CHECK(false);
  } catch (int reason) {
    CHECK(reason == 1 && memory.checks == 1);
  }
}

void TestAccessPrivilege() {
  using arm64::DataPrivilege;
  using arm64::ExceptionLevel;
  arm64::AccessContext context{ExceptionLevel::kEL1, 0, false, true, false};
  CHECK(context.ResolveDataPrivilege(false) == DataPrivilege::kPrivileged);
  CHECK(context.ResolveDataPrivilege(true) == DataPrivilege::kUnprivileged);
  context.pstate_uao = true;
  CHECK(context.ResolveDataPrivilege(true) == DataPrivilege::kPrivileged);
  context.level = ExceptionLevel::kEL0;
  CHECK(context.ResolveDataPrivilege(false) == DataPrivilege::kUnprivileged);
  CHECK(context.ResolveDataPrivilege(true) == DataPrivilege::kUnprivileged);
  context = {ExceptionLevel::kEL2, 0, true, false, false};
  CHECK(context.ResolveDataPrivilege(true) == DataPrivilege::kUnprivileged);
  context.el0_in_host = false;
  CHECK(context.ResolveDataPrivilege(true) == DataPrivilege::kPrivileged);
}

void TestGuardedStores() {
  const auto decode = *arm64::SelectDecoder("arm64+gcs");
  for (unsigned mode = 0; mode < 8; ++mode) {
    const auto word = 0xd91f0fffu | mode << 12;
    const auto decoded = decode(word, 0);
    if (mode > 1) {
      CHECK(std::holds_alternative<native::Failure>(decoded));
      continue;
    }
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_gcs");
    const auto op = std::get<native::Operation>(decoded);
    CHECK(op.op == Op::kGuardedStore && op.NoDataResult() && op.memory.stack);
    const auto effects = native::ProjectEffects(op);
    CHECK(effects.abrupt == ir::Completion::kMayFault);
    for (auto memory : {effects.Normal().memory, effects.BeforeAbrupt().memory}) {
      CHECK(memory.guarded_stack && memory.unprivileged_request == bool(mode));
      CHECK(memory.WritesData() && !memory.Reads() && !memory.atomic_transfer);
      CHECK(memory.sequence.Bytes() == 8 && !memory.conditional);
    }
  }
}

void TestAuthenticatedBranches() {
  const auto decode = *arm64::SelectDecoder("arm64+pauth");
  for (unsigned call = 0; call < 2; ++call) {
    for (unsigned key = 0; key < 2; ++key) {
      const auto base = 0xd61f0800u | call << 21 | key << 10;
      for (unsigned reg = 0; reg < 32; ++reg) {
        const auto word = base | (31 - reg) << 5 | reg;
        if (reg != 31)
          CHECK(std::get<native::Failure>(decode(word, 0)).reason == "reserved_pointer_modifier");
        for (auto form : {word | (1u << 24), word | 31u}) {
          CHECK(std::get<native::Failure>(arm64::Baseline(form, 0)).reason == "requires_pauth");
          const auto op = std::get<native::Operation>(decode(form, 0));
          CHECK(op.AuthenticatesTarget() && !op.PlainJump());
          CHECK(op.op == (call ? Op::kCall : Op::kBranch));
          CHECK(op.left == 31-reg && op.right == (form & 31));
          CHECK(op.right_stack == (reg == 31 && (form & (1u << 24))));
          CHECK(op.pointer_action == (key ? native::PointerAction::kAuthenticateCodeB
                                          : native::PointerAction::kAuthenticateCodeA));
          const auto effects = native::ProjectEffects(op);
          CHECK(effects.abrupt == ir::Completion::kMayFault && effects.Observable());
          CHECK(effects.Normal().calls == bool(call));
          native::Point point;
          point.operation = op;
          const auto invocation = native::ProjectCall(point, 0);
          CHECK(invocation.has_value() == bool(call));
          if (invocation) {
            CHECK(invocation->MatchReads(2, [&](auto ordinal, native::TransferOperand input) {
              using Role = native::TransferOperand::Role;
              if (!ordinal) return input.role == Role::kTarget && input.reg == 31 - reg && !input.stack;
              return input.role == Role::kModifier && input.reg == (form & 31) &&
                     input.stack == bool((form & (1u << 24)) && reg == 31);
            }));
            CHECK(!invocation->inputs.At(2));
            CHECK(invocation->effects.abrupt == ir::Completion::kUnknown);
            CHECK(ir::CallContract::FromCompletion(invocation->effects.abrupt).Opaque());
            CHECK(invocation->HasLocalContinuation());
            CHECK(invocation->effects.BeforeAbrupt().memory.Writes());
          }
        }
      }
    }
  }
  const auto plain = std::get<native::Operation>(decode(0xd61f0200, 0));
  CHECK(plain.PlainJump() && !plain.AuthenticatesTarget());
}

void TestAtomicBlocks() {
  const auto plain = *arm64::SelectDecoder("arm64+ls64");
  const auto status = *arm64::SelectDecoder("arm64+ls64-v");
  const auto all = *arm64::SelectDecoder("arm64+ls64-accdata");
  for (unsigned reg = 0; reg < 32; ++reg) {
    for (auto base : {0xf83fd000u, 0xf83f9000u, 0xf827b000u, 0xf827a000u}) {
      const auto word = base | reg;
      const auto decoded = all(word, 0);
      if (reg >= 24 || (reg & 1)) {
        CHECK(std::get<native::Failure>(decoded).reason == "reserved_block_register");
        continue;
      }
      const bool load = base == 0xf83fd000u;
      const bool accdata = base == 0xf827a000u;
      const bool response = accdata || base == 0xf827b000u;
      const auto gate = accdata ? "requires_ls64_accdata"
                        : response ? "requires_ls64_v" : "requires_ls64";
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == gate);
      CHECK(std::holds_alternative<native::Failure>(plain(word, 0)) == response);
      CHECK(std::holds_alternative<native::Failure>(status(word, 0)) == accdata);
      const auto op = std::get<native::Operation>(decoded);
      CHECK(op.AtomicBlock() && op.register_count == 8 && op.dst == reg);
      CHECK(op.NoDataResult() == !load && op.BlockStoreStatus() == response);
      CHECK((op.op == Op::kAtomicBlockStoreAccessData) == accdata);
      unsigned writes = 0;
      op.BlockResults(31, [&](unsigned id) { writes |= 1u << id; });
      CHECK(writes == (load ? 255u << reg : response ? 128u : 0u));
      const auto effects = native::ProjectEffects(op);
      CHECK(effects.abrupt == ir::Completion::kMayFault);
      for (auto memory : {effects.Normal().memory, effects.BeforeAbrupt().memory}) {
        CHECK(memory.Reads() == load && memory.Writes() == !load);
        CHECK(memory.atomic_transfer && !memory.atomic_update && !memory.exclusive);
        CHECK(memory.conditional == response && memory.sequence.Bytes() == 64);
      }
      CHECK(effects.FaultAt(0)->bytes == 64 && !effects.FaultAt(1));
    }
  }
  for (unsigned rs = 0; rs < 31; ++rs) {
    for (auto word : {0xf820d000u, 0xf8209000u})
      CHECK(std::holds_alternative<native::Failure>(all(word | rs << 16, 0)));
  }
}

void TestCheckedPointers() {
  const auto decode = *arm64::SelectDecoder("arm64+cpa");
  CHECK(!arm64::SelectDecoder("arm64+cpa+cpa"));
  for (unsigned sub = 0; sub < 2; ++sub) {
    for (unsigned shift = 0; shift < 8; ++shift) {
      const auto word = 0x9a022020u | sub << 30 | shift << 10;
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_cpa");
      CHECK(std::holds_alternative<native::Failure>(decode(word ^ 0x80000000u, 0)));
      const auto op = std::get<native::Operation>(decode(word, 0));
      CHECK(op.op == Op::kCheckedPointerOffset && op.distance == shift);
      CHECK(op.left == 1 && op.right == 2 && op.subtract_offset == bool(sub));
      CHECK(!op.flags && !op.AccessesMemory() && !op.AdjustsStack());
      CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kImpossible);
      const auto sp = std::get<native::Operation>(decode(word | 1023, 0));
      CHECK(sp.left_stack && sp.destination_stack && native::ProjectEffects(sp).Observable());
    }
    const auto word = 0x9b620c20u | sub << 15;
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_cpa");
    CHECK(std::holds_alternative<native::Failure>(decode(word ^ 0x80000000u, 0)));
    const auto op = std::get<native::Operation>(decode(word, 0));
    CHECK(op.op == Op::kCheckedPointerProduct && op.subtract_offset == bool(sub));
    CHECK(op.left == 1 && op.right == 2 && op.extra == 3 && !op.flags);
    CHECK(!native::ProjectEffects(op).Observable() && !op.AccessesMemory());
    const auto discard = std::get<native::Operation>(decode(word | 31, 0));
    CHECK(discard.op == Op::kNop);
  }
}

void TestAllocationTags() {
  const auto base = *arm64::SelectDecoder("arm64+mte");
  const auto extended = *arm64::SelectDecoder("arm64+mte2");
  for (unsigned kind = 0; kind < 4; ++kind) {
    for (unsigned mode = 0; mode < 4; ++mode) {
      const auto word = 0xd9200020u | kind << 22 | mode << 10;
      const bool block = !mode && kind != 1;
      const bool load = !mode && (kind & 1);
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
            (block ? "requires_mte2" : "requires_mte"));
      if (block) {
        CHECK(std::holds_alternative<native::Failure>(base(word, 0)));
        for (unsigned bit = 12; bit <= 20; ++bit)
          CHECK(std::holds_alternative<native::Failure>(extended(word | 1u << bit, 0)));
      }
      const auto op = std::get<native::Operation>((block ? extended : base)(word, 0));
      CHECK(op.TagLoad() == load && op.TagStore() == !load);
      CHECK(op.NoDataResult() == !load && op.DynamicTagBlock() == block);
      CHECK(op.memory.Writeback() == (mode == 1 || mode == 3));
      const auto effect = native::ProjectEffects(op);
      CHECK(effect.abrupt == ir::Completion::kMayFault);
      const bool zero = block ? !kind : mode && (kind & 1);
      for (auto memory : {effect.Normal().memory, effect.BeforeAbrupt().memory}) {
        CHECK(memory.WritesData() == zero && memory.Reads() == load);
        CHECK(memory.tags == (zero ? ir::AllocationTags::kWithData
                                   : ir::AllocationTags::kOnly));
        CHECK(memory.sequence.Bytes() == (block ? 0u : kind >= 2 ? 32u : 16u));
      }
      CHECK(bool(effect.FaultAt(0)) == !block && !effect.FaultAt(1));
    }
  }
  for (unsigned mode = 1; mode <= 3; ++mode) {
    const auto word = 0x68200820u | mode << 23;
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_mte");
    const auto op = std::get<native::Operation>(base(word, 0));
    CHECK(op.op == Op::kStoreTaggedPair && op.memory.second == 2);
    CHECK(op.displacement == -1024 && op.TransferBytes() == 16);
    CHECK(op.DirectMemory().tags == ir::AllocationTags::kWithData);
    CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kMayFault);
  }
  CHECK(std::holds_alternative<native::Failure>(base(0x68000820, 0)));
  CHECK(std::holds_alternative<native::Failure>(base(0x1ac21020, 0)));
  CHECK(std::get<native::Failure>(arm64::Baseline(0x9ac21020, 0)).reason == "requires_mte");
  const auto random = std::get<native::Operation>(base(0x9adf13ff, 0));
  CHECK(random.op == Op::kRandomTag && random.left_stack && random.destination_stack);
  CHECK(native::ProjectEffects(random).Normal().other && !random.AccessesMemory());
}

void TestLinkAuthentication() {
  const auto base = *arm64::SelectDecoder("arm64+pauth");
  const auto extended = *arm64::SelectDecoder("arm64+pauth-lr");
  for (auto word : {0xd50320ffu, 0xd50324ffu}) {
    const bool mode = word == 0xd50324ffu;
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
          (mode ? "requires_pauth_lr" : "requires_pauth"));
    if (mode) CHECK(std::holds_alternative<native::Failure>(base(word, 0)));
    auto op = std::get<native::Operation>(extended(word, 0));
    CHECK(op.PreservesRegisterFile() == mode);
    CHECK(mode ? op.op == Op::kSetPointerModifierMode
               : (op.pointer_action == native::PointerAction::kStripCode &&
                  op.dst == 30 && op.left == 30 && !op.TransformsLink()));
    CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kImpossible);
    CHECK(native::ProjectEffects(op).Normal().other && !op.AccessesMemory());
  }
  for (unsigned code = 0; code < 4; ++code) {
    for (auto word : {0xd503211fu | code << 6, 0xd503231fu | code << 6}) {
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_pauth");
      const bool link = word & 512;
      for (bool lr : {false, true}) {
        auto op = std::get<native::Operation>((lr ? extended : base)(word, 0));
        CHECK(op.dst == (link ? 30 : 17) && op.left == op.dst);
        CHECK(!op.right_stack && op.right == (link ? 31 : 16));
        CHECK(op.TransformsLink() == link && op.conditional_second_modifier == (!link && lr));
        CHECK(op.extra == (!link && lr ? 15 : 31));
        CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kMayFault);
        CHECK(native::ProjectEffects(op).Normal().other && !op.AccessesMemory());
      }
    }
  }
  for (unsigned b = 0; b < 2; ++b) {
    const auto eret = 0xd69f0bffu | (b << 10);
    CHECK(std::get<native::Failure>(arm64::Baseline(eret, 0)).reason == "requires_pauth");
    const auto transfer = std::get<native::Operation>(base(eret, 0));
    CHECK(transfer.op == Op::kExceptionReturn && transfer.right_stack);
    CHECK(transfer.pointer_action == (b ? native::PointerAction::kAuthenticateCodeB
                                        : native::PointerAction::kAuthenticateCodeA));
    CHECK(native::LocalPath(transfer.op) == ir::NormalPath::kTerminal);
    const auto effects = native::ProjectEffects(transfer);
    CHECK(effects.abrupt == ir::Completion::kMayFault && effects.Normal().other);
    for (unsigned bit = 0; bit < 10; ++bit)
      CHECK(std::holds_alternative<native::Failure>(base(eret ^ (1u << bit), 0)));
    for (auto word : {0xd503233fu | (b << 6), 0xd50323bfu | (b << 6),
                      0xd65f0bffu | (b << 10)}) {
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_pauth");
      const auto op = std::get<native::Operation>(base(word, 0));
      CHECK(op.link_modifier == native::LinkModifier::kStack);
      CHECK(op.left == 30 && op.right_stack && !op.PlainReturn());
      CHECK(op.op == (word >= 0xd6000000 ? Op::kReturn : Op::kPointerTransform));
      std::array<native::Point, 1> point{};
      point[0].operation = op;
      auto match = [&](unsigned encoding) {
        std::array<std::uint8_t, 4> code{};
        for (unsigned j = 0; j < 4; ++j) code[j] = encoding >> (8 * j);
        arm64::OpenStateChecks checks(code, point, 256);
        const auto event = checks.StackLink(0);
        if (!event) return false;
        CHECK(event->pc == 256 && event->word == word && event->returns == (op.op == Op::kReturn));
        CHECK(!checks.StackLink(0));
        return true;
      };
      CHECK(match(word));
      for (unsigned bit = 0; bit < 32; ++bit) CHECK(!match(word ^ (1u << bit)));
      point[0].operation->right_stack = false;
      CHECK(!match(word));
      point[0].operation = std::get<native::Operation>(extended(word, 0));
      CHECK(!match(word));
      CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kMayFault);
      CHECK(std::get<native::Operation>(extended(word, 0)).link_modifier ==
            native::LinkModifier::kDynamic);
    }
    for (auto word : {0xdac183feu | (b << 10), 0xdac1a3feu | (b << 10)}) {
      CHECK(std::get<native::Failure>(base(word, 0)).reason == "requires_pauth_lr");
      const auto op = std::get<native::Operation>(extended(word, 12));
      CHECK(op.UsesLinkPC() && op.dst == 30 && op.displacement == 12);
      CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kMayFault);
    }
    for (unsigned back : {0u, 1u, 32768u, 65535u}) {
      for (auto prefix : {0x5500001fu, 0xf380001fu}) {
        const auto word = prefix | (b << 21) | (back << 5);
        CHECK(std::get<native::Failure>(base(word, 0)).reason == "requires_pauth_lr");
        const auto op = std::get<native::Operation>(extended(word, 262144));
        CHECK(op.UsesLinkPC() && op.displacement == 262144 - 4 * back);
        CHECK(op.op == (prefix == 0x5500001fu ? Op::kReturn : Op::kPointerTransform));
        CHECK(!op.PlainReturn() && native::ProjectEffects(op).abrupt == ir::Completion::kMayFault);
      }
    }
  }
  for (unsigned b : {0u, 1024u}) {
    for (unsigned reg = 0; reg < 32; ++reg) {
      for (bool combined : {false, true}) {
        if (combined && reg == 31) continue;  // The stack form was checked above.
        const auto word = (combined ? 0xd65f0be0u | reg : 0xdac1901eu | reg << 5) | b;
        CHECK(std::get<native::Failure>(base(word, 0)).reason == "requires_pauth_lr");
        const auto op = std::get<native::Operation>(extended(word, 4));
        CHECK(op.ReadsLinkSite() && !op.UsesLinkPC() && op.extra == reg);
        CHECK(op.left == 30 && op.right_stack && !op.PlainReturn());
        CHECK(op.op == (combined ? Op::kReturn : Op::kPointerTransform));
        CHECK(op.pointer_action == (b ? native::PointerAction::kAuthenticateCodeB
                                     : native::PointerAction::kAuthenticateCodeA));
        CHECK(native::ProjectEffects(op).abrupt == ir::Completion::kMayFault);
      }
    }
    CHECK(std::holds_alternative<native::Failure>(extended(0xdac1901fu | b, 0)));
  }
  CHECK(std::get<native::Operation>(base(0xd65f03c0, 0)).PlainReturn());
}

void TestAuthenticatedLoads() {
  const auto decode = *arm64::SelectDecoder("arm64+pauth");
  using native::AddressAuthentication;
  for (unsigned key = 0; key < 2; ++key) {
    for (unsigned update = 0; update < 2; ++update) {
      const auto code = 0xf8200400u | (key << 23) | (update << 11);
      for (unsigned imm = 0; imm < 1024; ++imm) {
        const auto word = code | ((imm >> 9) << 22) | ((imm & 511) << 12) | 32;
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_pauth");
        const auto op = std::get<native::Operation>(decode(word, 0));
        CHECK(op.op == Op::kLoad && op.left == 1 && !op.dst && op.bits == 64);
        CHECK(op.displacement == (int(imm) - (imm >= 512 ? 1024 : 0)) * 8);
        CHECK(op.memory.authentication == (key ? AddressAuthentication::kDataB
                                               : AddressAuthentication::kDataA));
        CHECK(op.memory.Writeback() == bool(update) && !op.ReadsAddressBase());
        const auto effects = native::ProjectEffects(op);
        CHECK(effects.abrupt == ir::Completion::kMayFault && effects.Observable());
        CHECK(effects.FaultAt(0) && effects.FaultAt(0)->bytes == 8 && !effects.FaultAt(1));
        for (const auto phase : {effects.Normal(), effects.BeforeAbrupt()}) {
          CHECK(phase.memory.authenticated_address && phase.memory.reads == ir::Storage::kAny);
          CHECK(!phase.memory.Writes() && !phase.memory.atomic_update);
        }
      }
      const auto sp = std::get<native::Operation>(decode(code | 1023, 0));
      CHECK(sp.memory.stack && !sp.memory.DirectStack() && sp.dst == 31);
      CHECK(sp.DirectMemory().reads == ir::Storage::kAny);
      const auto alias = decode(code, 0);
      if (update)
        CHECK(std::get<native::Failure>(alias).reason == "overlapping_writeback");
      else
        CHECK(std::holds_alternative<native::Operation>(alias));
    }
  }
}

void TestPointerRegisters() {
  const auto base = *arm64::SelectDecoder("arm64+pauth");
  const auto extended = *arm64::SelectDecoder("arm64+pauth-lr");
  CHECK(!arm64::SelectDecoder("arm64+pauth+pauth-lr"));
  auto witness = [](unsigned word, native::Operation op) {
    CHECK(arm64::OpenStateChecks::MatchesPointer(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!arm64::OpenStateChecks::MatchesPointer(word ^ (1u << bit), op));
    op.right_stack = !op.right_stack;
    CHECK(!arm64::OpenStateChecks::MatchesPointer(word, op));
    op.right_stack = !op.right_stack;
    op.conditional_second_modifier = !op.conditional_second_modifier;
    CHECK(!arm64::OpenStateChecks::MatchesPointer(word, op));
    op.conditional_second_modifier = !op.conditional_second_modifier;
    op.left ^= 1;
    CHECK(!arm64::OpenStateChecks::MatchesPointer(word, op));
  };
  for (unsigned word : {0xd503211fu, 0xd503215fu, 0xd503219fu, 0xd50321dfu, 0xd50320ffu}) {
    witness(word, std::get<native::Operation>(base(word, 0)));
    witness(word, std::get<native::Operation>(extended(word, 0)));
  }
  const auto check = [&](unsigned word, bool keyed, bool link = false) {
    const auto gate = link ? "requires_pauth_lr" : "requires_pauth";
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == gate);
    CHECK(std::holds_alternative<native::Operation>(base(word, 0)) == !link);
    auto op = std::get<native::Operation>(extended(word, 0));
    CHECK(op.op == Op::kPointerTransform && op.bits == 64 && !op.flags);
    CHECK(!op.AccessesMemory() && op.UsesPointerKey() == keyed);
    witness(word, op);
    const auto effects = native::ProjectEffects(op);
    CHECK(effects.Observable() && effects.Normal().other);
    CHECK(effects.abrupt == (keyed ? ir::Completion::kMayFault
                                    : ir::Completion::kImpossible));
    return op;
  };
  for (unsigned code = 0; code < 8; ++code) {
    const auto word = 0xdac10000u | (code << 10);
    const auto alias = check(word, true);
    CHECK(!alias.left && !alias.right && !alias.dst && !alias.right_stack);
    const auto sp = check(word | 0x3e0, true);
    const auto zero = check(word | 0x23ff, true);
    CHECK(sp.right == 31 && sp.right_stack && zero.right == 31 && !zero.right_stack);
    CHECK(zero.dst == 31 && zero.left == 31 && !zero.left_stack);
    CHECK(std::get<native::Failure>(extended(word | 0x2000, 0)).reason ==
          "reserved_pointer_modifier");
    CHECK(std::holds_alternative<native::Failure>(extended(word ^ (1u << 31), 0)));
  }
  for (unsigned word : {0xdac143e0u, 0xdac147e0u}) {
    CHECK(check(word, false).right == 31);
    CHECK(std::holds_alternative<native::Failure>(extended(word ^ 32, 0)));
  }
  const auto generic = check(0x9adf33e0, true);
  CHECK(generic.left == 31 && !generic.left_stack && generic.right_stack);
  for (unsigned word : {0xdac18bfeu, 0xdac18ffeu, 0xdac1bbfeu, 0xdac1bffeu}) {
    const auto op = check(word, true, true);
    CHECK(op.left == 17 && op.dst == 17 && op.right == 16 && op.extra == 15);
    CHECK(std::holds_alternative<native::Failure>(extended(word ^ 1, 0)));
  }
}

void TestCheckedAtomics() {
  using enum native::AtomicAction;
  using enum ir::Ordering;
  const auto decode = *arm64::SelectDecoder("arm64+the+d128");
  const auto single = *arm64::SelectDecoder("arm64+the");
  const auto other = *arm64::SelectDecoder("arm64+lse128+lsui+d128");
  CHECK(!arm64::SelectDecoder("arm64+the+the"));
  constexpr ir::Ordering orders[]{kPlain, kRelease, kAcquire, kAcquireRelease};
  constexpr native::AtomicAction actions[]{kCompareExchange, kClear, kExchange, kSet};
  constexpr unsigned words[]{0x19200800, 0x19200c00, 0x38209000, 0x19209000,
                             0x3820a000, 0x1920a000, 0x3820b000, 0x1920b000};
  for (unsigned i = 0; i < 8; ++i) {
    const bool pair = i & 1, compare = i < 2;
    for (unsigned mode = 0; mode < 8; ++mode) {
      const auto code = words[i] | ((mode & 3) << 22) | ((mode >> 2) << 30);
      const auto word = code | (4 << 5) | (compare ? 2 : 2 << 16);
      CHECK(std::get<native::Failure>(other(word, 0)).reason == "requires_the");
      if (pair)
        CHECK(std::get<native::Failure>(single(word, 0)).reason == "requires_d128");
      else
        CHECK(std::holds_alternative<native::Operation>(single(word, 0)));
      const auto op = std::get<native::Operation>(decode(word, 0));
      CHECK(op.op == Op::kAtomic && op.flags && op.bits == 64 && op.left == 4);
      CHECK(op.dst == 0 && op.right == (pair && !compare ? 0 : 2));
      CHECK(op.memory.action == actions[i / 2] && op.memory.pair == pair);
      CHECK(!pair || (op.extra == (compare ? 3 : 2) && op.memory.second == (compare ? 1 : 2)));
      const auto effects = native::ProjectEffects(op);
      CHECK(effects.abrupt == ir::Completion::kMayFault && effects.Normal().other);
      for (auto phase : {effects.Normal(), effects.BeforeAbrupt()}) {
        auto access = phase.memory;
        CHECK(access.atomic_update && access.conditional && !access.unprivileged_request);
        CHECK(access.sequence.Bytes() == (pair ? 16 : 8) && access.order == orders[mode & 3]);
        CHECK(access.write_check == (mode & 4 ? ir::WriteCheck::kSoftRestricted
                                              : ir::WriteCheck::kRestricted));
      }
      if (pair) {
        for (auto invalid : {compare ? 1u : 31u, compare ? 1u << 16 : 31u << 16})
          CHECK(std::holds_alternative<native::Failure>(decode(code | invalid, 0)));
        if (!compare) CHECK(std::holds_alternative<native::Failure>(decode(code, 0)));
      } else {
        const auto discard = std::get<native::Operation>(decode(
            code | (31u << 5) | (compare ? 31u << 16 : 31u), 0));
        CHECK(discard.dst == 31 && discard.memory.stack && discard.flags);
        CHECK(discard.memory.order == orders[mode & 1]);
      }
    }
  }
}

void TestBulkTransfers() {
  using Transfer = ir::BulkTransfer;
  using Action = Transfer::Action;
  const auto decode = *arm64::SelectDecoder("arm64+mops+mte");
  const auto plain = *arm64::SelectDecoder("arm64+mops");
  CHECK(!arm64::SelectDecoder("arm64+mops+mops"));
  unsigned accepted = 0;
  for (unsigned family = 0; family < 8; ++family) {
    const bool fill = family % 4 == 3;
    const bool alternate = family >= 4;
    for (unsigned option = 0; option < 16; ++option) {
      const unsigned stage = fill ? option / 4 : family % 4;
      const auto code = 0x19000400u | (family % 4 << 22) |
                        (unsigned(alternate) << 26) | (option << 12);
      const auto word = code | (2u << 16) | (1u << 5);
      if (stage == 3) {
        CHECK(std::get<native::Failure>(decode(word, 0)).reason == "reserved_bulk_stage");
        continue;
      }
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_mops");
      if (fill && alternate)
        CHECK(std::get<native::Failure>(plain(word, 0)).reason == "requires_mte");
      else
        CHECK(std::holds_alternative<native::Operation>(plain(word, 0)));
      for (unsigned operands : {0x20000u, 0x10020u, 0x20u, 0x2003fu, 0x203e0u})
        CHECK(std::holds_alternative<native::Failure>(decode(code | operands, 0)));
      CHECK(std::holds_alternative<native::Operation>(decode(code | 0x1f0020u, 0)) == fill);
      const auto op = std::get<native::Operation>(decode(word, 0));
      CHECK(op.Bulk() && op.dst == 0 && op.left == 1 && op.right == 2);
      CHECK(op.flags == (stage == 0) && !op.ReadsAddressBase());
      const auto view = native::ProjectEffects(op);
      CHECK(view.Observable() && view.abrupt == ir::Completion::kMayFault && !view.FaultAt(0));
      for (const auto& effect : {view.Normal(), view.BeforeAbrupt()}) {
        const auto& access = effect.memory;
        const auto& bulk = access.bulk;
        CHECK(access.Reads() == !fill && access.Writes() && effect.other);
        CHECK(access.conditional && !access.sequence.Bytes() && !access.atomic_update);
        CHECK(bulk.action == (fill ? (alternate ? Action::kTaggedFill : Action::kFill)
                                  : (alternate ? Action::kMove : Action::kForwardCopy)));
        CHECK(unsigned(bulk.stage) == stage);
        CHECK(bulk.read_non_temporal == (!fill && (option & 8)));
        CHECK(bulk.write_non_temporal == bool(option & (fill ? 2 : 4)));
        CHECK(bulk.read_unprivileged == (!fill && (option & 2)));
        CHECK(bulk.write_unprivileged == bool(option & 1));
      }
      ++accepted;
    }
  }
  CHECK(accepted == 120);
}

void TestLscp() {
  using native::MemoryOrder;
  const auto decoder = arm64::SelectDecoder("arm64+lscp");
  CHECK(decoder && !arm64::SelectDecoder("arm64+lscp+lscp"));
  const auto prior = *arm64::SelectDecoder("arm64+rcpc3");
  for (unsigned base : {0xd9005800u, 0xd9405800u, 0xd9407800u}) {
    const bool load = base != 0xd9005800u;
    CHECK(std::get<native::Failure>(prior(base, 0)).reason == "requires_lscp");
    for (unsigned a = 0; a < 32; ++a)
      for (unsigned b = 0; b < 32; ++b)
        for (unsigned n : {a, b, 31u}) {
          const auto word = base | (b << 16) | (n << 5) | a;
          const auto result = (*decoder)(word, 0);
          if (load && a == b) {
            CHECK(std::get<native::Failure>(result).reason ==
                  "duplicate_load_destination");
            continue;
          }
          const auto op = std::get<native::Operation>(result);
          CHECK(op.op == (load ? Op::kLoad : Op::kStore));
          CHECK(op.dst == a && op.left == n && op.memory.second == b &&
                op.memory.pair && op.memory.combined_pair && op.bits == 64 &&
                !op.memory.Writeback() && op.memory.stack == (n == 31));
          const auto effects = native::ProjectEffects(op);
          const auto order = !load ? MemoryOrder::kRelease
                           : a == 31 || b == 31 ? MemoryOrder::kPlain
                           : base == 0xd9405800u ? MemoryOrder::kAcquire
                                                 : MemoryOrder::kAcquireRcpc;
          CHECK(effects.Normal().memory.order == order);
          CHECK(effects.FaultAt(0) && effects.FaultAt(0)->bytes == 16 &&
                !effects.FaultAt(1));
        }
    CHECK(std::holds_alternative<native::Failure>((*decoder)(base ^ (1u << 30), 0)));
  }
  CHECK(std::holds_alternative<native::Failure>((*decoder)(0xd9007800u, 0)));
}

void TestRcpc3() {
  using native::MemoryOrder;
  const auto profile = arm64::SelectDecoder("arm64+rcpc3");
  CHECK(profile && !arm64::SelectDecoder("arm64+rcpc3+rcpc2"));
  const auto older = *arm64::SelectDecoder("arm64+rcpc2");
  for (unsigned word : {0xf8bfc060u, 0xd9400060u})
    CHECK(std::holds_alternative<native::Operation>((*profile)(word, 0)));
  auto check = [&](unsigned word, unsigned bytes, bool load, int offset,
                   native::AddressMode mode, bool vector) {
    CHECK(std::get<native::Failure>(older(word, 0)).reason == "requires_rcpc3");
    const auto decoded = (*profile)(word, 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    CHECK(op && op->GeneralData() != vector && op->bits == bytes * 8);
    CHECK(op->memory.stack == (((word >> 5) & 31) == 31));
    CHECK(op->memory.mode == mode && op->displacement == offset);
    CHECK(!op->memory.unprivileged_request && !op->memory.sign);
    const auto effects = native::ProjectEffects(*op);
    for (const auto& memory : {effects.Normal().memory, effects.BeforeAbrupt().memory}) {
      CHECK(memory.Reads() == load && memory.Writes() != load);
      CHECK(memory.order == (load ? MemoryOrder::kAcquireRcpc : MemoryOrder::kRelease));
    }
    CHECK(effects.FaultAt(0) && effects.FaultAt(0)->bytes == bytes &&
          !effects.FaultAt(1));
  };
  for (unsigned load : {0u, 1u}) {
    for (unsigned lane : {0u, 1u}) {
      const auto word = 0x0d018460u | (load << 22) | (lane << 30);
      const auto op = std::get<native::Operation>((*profile)(word, 0));
      CHECK(op.memory.layout == native::StructureLayout::kLane &&
            op.register_count == 1 && op.memory.bits == 64);
      CHECK((load ? op.destination_lane : op.source_lane) == lane);
      CHECK(std::get<native::Failure>(older(word, 0)).reason == "requires_rcpc3");
      CHECK(std::holds_alternative<native::Failure>((*profile)(word | 0x1000, 0)));
      const auto effects = native::ProjectEffects(op);
      CHECK(effects.Normal().memory.order ==
            (load ? MemoryOrder::kAcquireRcpc : MemoryOrder::kRelease));
      CHECK(effects.FaultAt(0) && effects.FaultAt(0)->bytes == 8 && !effects.FaultAt(1));
    }
    for (unsigned size : {2u, 3u})
      for (unsigned wb : {0u, 1u}) {
        const auto word = 0x19010860u | (size << 30) | (load << 22) | ((1-wb) << 12);
        const auto op = std::get<native::Operation>((*profile)(word, 0));
        CHECK(std::get<native::Failure>(older(word, 0)).reason == "requires_rcpc3");
        CHECK(op.memory.pair && op.memory.second == 1 && op.memory.Writeback() == bool(wb));
        const int bytes = 2 << size;
        CHECK(op.displacement == (wb ? (load ? bytes : -bytes) : 0));
        const auto effects = native::ProjectEffects(op);
        CHECK(effects.Normal().memory.order ==
              (load ? MemoryOrder::kAcquireRcpc : MemoryOrder::kRelease));
        CHECK(effects.FaultAt(0) && effects.FaultAt(0)->bytes == unsigned(bytes) &&
              !effects.FaultAt(1));
        CHECK(std::holds_alternative<native::Failure>((*profile)(word & ~(1u << 16), 0))
              == bool(load));
        for (unsigned base : {0u, 1u})
          CHECK(std::holds_alternative<native::Failure>(
                    (*profile)((word & ~0x60u) | (base << 5), 0)) == bool(wb));
      }
    for (unsigned size : {2u, 3u})
      for (unsigned inputs = 0; inputs < 1024; ++inputs) {
        const unsigned word = 0x19800800u | (size << 30) | (load << 22) | inputs;
        if ((inputs >> 5) == (inputs & 31) && (inputs & 31) != 31) {
          CHECK(std::get<native::Failure>((*profile)(word, 0)).reason ==
                "overlapping_writeback");
          continue;
        }
        const int bytes = 1 << size;
        check(word, bytes, load, load ? bytes : -bytes,
              load ? native::AddressMode::kPostIndex : native::AddressMode::kPreIndex,
              false);
      }
    for (unsigned size = 0; size < 4; ++size)
      for (unsigned quad : {0u, 1u})
        for (unsigned imm = 0; imm < 512; ++imm)
          for (unsigned base : {3u, 31u}) {
            const auto word = 0x1d00081fu | (size << 30) | (quad << 23) |
                              (load << 22) | (imm << 12) | (base << 5);
            if (quad && size) {
              CHECK(std::get<native::Failure>((*profile)(word, 0)).reason ==
                    "reserved_vector_width");
              continue;
            }
            check(word, quad ? 16 : 1u << size, load,
                  imm < 256 ? int(imm) : int(imm) - 512,
                  native::AddressMode::kOffset, true);
          }
  }
}

void TestOpcodeEffects() {
  using namespace native;
  for (unsigned i = 0; i <= static_cast<unsigned>(Op::kFloatNegatedMultiplySubtract); ++i) {
    const auto code = static_cast<Op>(i);
    CHECK(LocalPath(code) == native::detail::ClassifyPath(code));
    if (!native::detail::IntegerOpcode(code)) continue;
    Operation op{code, 64};
    CHECK(!op.AccessesMemory() && !op.SystemAccess() && !op.UnknownStorageEffect() &&
          !op.ReadsScalableLength() && !op.Barrier() && !op.EnvironmentTransfer() &&
          !op.ExecutionHint() && !op.Waits() && !op.Prefetch() && !op.SystemHint());
    CHECK(LocalPath(code) == ir::NormalPath::kFallthrough && code != Op::kCall);
    CHECK(ProjectEffects(op).abrupt == ir::Completion::kImpossible);
    for (unsigned variant = 0; variant < 4; ++variant) {
      op.flags = (variant & 1) != 0;
      op.destination_stack = (variant & 2) != 0;
      const auto effects = ProjectEffects(op);
      const bool visible = op.AdjustsStack() || op.flags || code == Op::kReadFlags ||
                           code == Op::kRandomTag || code == Op::kTaggedOffset;
      CHECK(effects.Observable() == visible && effects.Normal().other == visible &&
            !effects.BeforeAbrupt().Observable());
    }
    op.data_view = RegisterView::kVectorLow;
    CHECK(ProjectEffects(op).abrupt == ir::Completion::kUnknown);
    op.link_modifier = LinkModifier::kStack;
    CHECK(ProjectEffects(op).abrupt == ir::Completion::kMayFault);
    op.link_modifier = LinkModifier::kNone;
    op.register_target = true;
    op.pointer_action = PointerAction::kAuthenticateCodeA;
    CHECK(ProjectEffects(op).abrupt == ir::Completion::kMayFault);
  }
}

void TestVectorMemoryEffects() {
  using native::AddressMode;
  auto verify = [](unsigned word, unsigned bytes, unsigned count, bool load,
                   AddressMode mode, int delta) {
    const auto decoded = arm64::Baseline(word, 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    CHECK(op && !op->GeneralData() && op->memory.bits == bytes * 8);
    CHECK(op->memory.mode == mode && op->displacement == delta);
    CHECK(op->AccessDisplacement() == (mode == AddressMode::kPostIndex ? 0 : delta));
    CHECK(op->memory.Writeback() ==
          (mode == AddressMode::kPreIndex || mode == AddressMode::kPostIndex));
    const auto view = native::ProjectEffects(*op);
    CHECK(view.abrupt == ir::Completion::kMayFault);
    for (const auto& memory : {view.Normal().memory, view.BeforeAbrupt().memory}) {
      CHECK(memory.Reads() == load && memory.Writes() != load);
      CHECK(memory.sequence.count == count && memory.sequence.step_bytes == bytes);
    }
    for (unsigned step = 0; step < count; ++step) {
      const auto fault = view.FaultAt(step);
      CHECK(fault && fault->offset == step * bytes && fault->bytes == bytes);
    }
    CHECK(!view.FaultAt(count));
  };
  auto reject = [](unsigned word) {
    CHECK(std::holds_alternative<native::Failure>(arm64::Baseline(word, 0)));
  };
  for (unsigned size = 0; size < 5; ++size) {
    const int bytes = 1 << size;
    for (unsigned load : {0u, 1u}) {
      const auto single = 0x3c000060u | (load << 22) |
                          (size == 4 ? 0x00800000u : size << 30);
      for (unsigned imm : {0u, 4095u})
        verify(single | 0x01000000u | (imm << 10), bytes, 1, load,
               AddressMode::kOffset, int(imm) * bytes);
      for (int delta : {-256, -1, 0, 255}) {
        const auto word = single | ((unsigned(delta) & 511) << 12);
        verify(word, bytes, 1, load, AddressMode::kOffset, delta);
        verify(word | 0x400, bytes, 1, load, AddressMode::kPostIndex, delta);
        verify(word | 0xc00, bytes, 1, load, AddressMode::kPreIndex, delta);
        reject(word | 0x800);
      }
      for (unsigned option = 0; option < 8; ++option)
        for (unsigned scale : {0u, 1u}) {
          const auto indexed = single | 0x00240800u | (option << 13) | (scale << 12);
          if (option & 2)
            verify(indexed, bytes, 1, load, AddressMode::kRegisterOffset, 0);
          else
            reject(indexed);
        }
      if (size < 2) continue;
      const auto pair = 0x2c000860u | ((size - 2) << 30) | (load << 22);
      for (int imm : {-64, -1, 0, 63}) {
        const auto word = pair | ((unsigned(imm) & 127) << 15);
        verify(word, bytes, 2, load, AddressMode::kOffset, imm * bytes);
        verify(word | 0x00800000, bytes, 2, load, AddressMode::kPostIndex, imm * bytes);
        verify(word | 0x01000000, bytes, 2, load, AddressMode::kOffset, imm * bytes);
        verify(word | 0x01800000, bytes, 2, load, AddressMode::kPreIndex, imm * bytes);
      }
    }
    if (size >= 2)
      for (int imm : {-262144, 0, 262143})
        verify(0x1c000000u | ((size - 2) << 30) | ((unsigned(imm) & 0x7ffff) << 5),
               bytes, 1, true, AddressMode::kLiteral, imm * 4);
  }
  for (unsigned size = 1; size < 4; ++size)
    for (unsigned load : {0u, 1u}) {
      const auto reserved = 0x3c800060u | (load << 22) | (size << 30);
      for (unsigned mode : {0u, 0x400u, 0xc00u, 0x01000000u, 0x00246800u})
        reject(reserved | mode);
    }
  reject(0xdc000000);  // Reserved literal width.
  for (unsigned mode = 0; mode < 4; ++mode) {
    reject(0xec000860u | (mode << 23));  // Reserved pair width.
    reject(0x2c400060u | (mode << 23));  // Duplicate load destination.
  }
}

template <bool UnsignedAccumulator>
void CheckMixedByteAdd() {
  constexpr int lo = UnsignedAccumulator ? 0 : -128;
  constexpr int hi = lo + 255;
  for (int a = lo; a <= hi; ++a) {
    for (int b = -128 - lo; b <= 127 - lo; ++b) {
      int sum = a + b;
      bool saturated = false;
      auto value = native::MixedSaturatingAdd<8, UnsignedAccumulator>(
          a & 255, b & 255, [&] { saturated = true; });
      CHECK(saturated == (sum < lo || sum > hi));
      const int clamped = sum < lo ? lo : sum > hi ? hi : sum;
      CHECK((value & 255) == static_cast<unsigned>(clamped & 255));
    }
  }
}

void TestScalarLane() {
  CheckMixedByteAdd<false>();
  CheckMixedByteAdd<true>();
  for (unsigned byte = 0; byte < 256; ++byte) {
    unsigned bits = 0;
    for (unsigned mask = 64; mask && bool(byte & mask) == bool(byte & 128);
         mask >>= 1)
      ++bits;
    CHECK(native::CountLeadingSign<8>(byte) == bits);
  }
  const std::array<std::uint64_t, 2> source{0x8080808080808001ull,
                                            0x8080808080808080ull};
  bool saturated = false;
  auto output = native::MapLanes<8, 8>(
      [&](auto value) {
        return native::SaturatingMagnitude<8, false>(value,
                                                     [&] { saturated = true; });
      },
      source);
  CHECK(!saturated && output[0] == 1 && output[1] == 0);
}

template <unsigned Bits>
void TestRoundedProduct() {
  constexpr auto sign = std::uint64_t{1} << (Bits - 1);
  constexpr auto minus_one = sign * 2 - 1;
  bool saturated = false;
  auto notify = [&] { saturated = true; };
  // Positive and negative half ties round towards positive infinity.
  auto add = native::DoubleMultiplyHigh<Bits, true>(1, sign / 2, notify, 7);
  auto sub =
      native::DoubleMultiplyHigh<Bits, true, true>(1, sign / 2, notify, 7);
  CHECK(add == 8 && sub == 7 && !saturated);
  // The raw high product is one above the signed maximum. Cancellation
  // by the accumulator happens before saturation, unlike SQDMLAL.
  add = native::DoubleMultiplyHigh<Bits, true>(sign, sign, notify, minus_one);
  sub = native::DoubleMultiplyHigh<Bits, true, true>(sign, sign, notify, 0);
  CHECK(add == sign - 1 && sub == sign && !saturated);
  sub = native::DoubleMultiplyHigh<Bits, true, true>(sign, sign, notify,
                                                     minus_one);
  CHECK(sub == sign && saturated);
}

void TestScalarSaturation() {
  TestRoundedProduct<16>();
  TestRoundedProduct<32>();
  const auto js = arm64::SelectDecoder("arm64+jscvt");
  CHECK(js && !arm64::SelectDecoder("arm64+jscvt+jscvt"));
  const auto modulo = std::get<native::Operation>((*js)(0x1e7e03e3, 4));
  CHECK(modulo.op == Op::kFloatToInt32Modulo && modulo.flags &&
        modulo.bits == 32 && modulo.source_bits == 64 && modulo.dst == 3 &&
        modulo.left == 31 && modulo.GeneralData() &&
        modulo.left_view == native::RegisterView::kVectorLow);
  for (auto word : {0x9e7e0000u, 0x1e3e0000u, 0x1efe0000u, 0x1e7f0000u})
    CHECK(std::get<native::Failure>((*js)(word, 4)).reason ==
          "unknown_encoding");
  const auto transforms = arm64::SelectDecoder("arm64+aes+sha1+sha256+sha512+sm3+sm4");
  CHECK(transforms && !arm64::SelectDecoder("arm64+sm3+sm3"));
  // Distinct register numbers expose swaps and implicit destination reads.
  for (auto word : {0x4e284861u, 0x4e286861u, 0x5e280861u, 0x5e050061u,
                    0x5e054061u, 0xce60c861u, 0xce451c61u, 0xce45a061u}) {
    const auto transform = std::get<native::Operation>((*transforms)(word, 8));
    CHECK(arm64::MatchesStateStep(word, transform));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), transform));
    auto changed = transform;
    ++changed.left;
    CHECK(!arm64::MatchesStateStep(word, changed));
    changed = transform;
    changed.vector_intrinsic = 255;
    CHECK(!arm64::MatchesStateStep(word, changed));
    changed = transform;
    changed.element_bits /= 2;
    CHECK(!arm64::MatchesStateStep(word, changed));
  }
  for (unsigned lane = 0; lane < 4; ++lane) {
    const auto indexed = std::get<native::Operation>(
        (*transforms)(0xce5f83ffu | (lane << 12), 8));
    CHECK(indexed.op == Op::kVectorIntrinsic && indexed.dst == 31 &&
          indexed.left == 31 && indexed.right == 31 && indexed.extra == 31 &&
          indexed.source_lane == lane && indexed.bits == 128);
  }
  for (auto word : {0xce608000u | 0x1000u, 0xcec08800u, 0xce40c000u})
    CHECK(std::holds_alternative<native::Failure>((*transforms)(word, 8)));
  const auto sha3 = arm64::SelectDecoder("arm64+sha3");
  CHECK(sha3 && !arm64::SelectDecoder("arm64+sha3+sha3"));
  for (unsigned distance = 0; distance < 64; ++distance) {
    const auto word = 0xce9f03e0u | (distance << 10);
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 8)).reason ==
          "requires_sha3");
    const auto lane = std::get<native::Operation>((*sha3)(word, 8));
    CHECK(lane.op == Op::kRotateXorResult && lane.bits == 128 &&
          lane.element_bits == 64 && lane.distance == distance &&
          lane.left == 31 && lane.right == 31 && !lane.GeneralData());
  }
  for (auto word : {0xce008000u, 0xce208000u, 0xce608800u, 0xcea00000u})
    CHECK(std::holds_alternative<native::Failure>((*sha3)(word, 8)));
  const auto polynomial = arm64::SelectDecoder("arm64+pmull");
  CHECK(polynomial && !arm64::SelectDecoder("arm64+pmull+pmull"));
  for (auto q : {0u, 1u << 30}) {
    const auto product =
        std::get<native::Operation>(arm64::Baseline(0x2e229c20u | q, 8));
    CHECK(product.op == Op::kPolynomialMultiply && product.element_bits == 8 &&
          product.bits == (q ? 128u : 64u));
    const auto bytes =
        std::get<native::Operation>(arm64::Baseline(0x0e22e020u | q, 8));
    CHECK(bytes.op == Op::kPolynomialMultiply && bytes.element_bits == 16 &&
          bytes.input_element_bits == 8 && bytes.upper_half == bool(q));
    const auto word = 0x0ee2e020u | q;
    CHECK(std::get<native::Failure>(arm64::Baseline(word, 8)).reason ==
          "requires_pmull");
    const auto wide = std::get<native::Operation>((*polynomial)(word, 8));
    for (auto encoding : {0x2e229c20u | q, 0x0e22e020u | q, word}) {
      auto op = std::get<native::Operation>((*polynomial)(encoding, 8));
      CHECK(arm64::MatchesStateStep(encoding, op));
      for (unsigned bit = 0; bit < 32; ++bit)
        CHECK(!arm64::MatchesStateStep(encoding ^ (1u << bit), op));
      op.upper_half = !op.upper_half;
      CHECK(!arm64::MatchesStateStep(encoding, op));
    }
    CHECK(wide.op == Op::kPolynomialMultiply && wide.bits == 128 &&
          wide.input_element_bits == 64 && wide.element_bits == 128 &&
          wide.upper_half == bool(q) &&
          wide.lane_pattern == native::LanePattern::kWiden);
  }
  for (auto word :
       {0x0e62e020u, 0x4ea2e020u, 0x2e22e020u, 0x5e22e020u, 0x2e629c20u})
    CHECK(std::get<native::Failure>((*polynomial)(word, 8)).reason ==
          "unknown_encoding");
  const auto widening = arm64::SelectDecoder("arm64+fp16fml");
  CHECK(widening && !arm64::SelectDecoder("arm64+fp16fml+fp16fml"));
  const auto long_sub = std::get<native::Operation>((*widening)(0x2fbfc820, 4));
  CHECK(long_sub.op == Op::kFloatMultiplySubtract && long_sub.upper_half &&
        long_sub.bits == 64 && long_sub.element_bits == 32 &&
        long_sub.input_element_bits == 16 && long_sub.extra == long_sub.dst &&
        long_sub.indexed_right && long_sub.right == 15 &&
        long_sub.source_lane == 7);
  const auto long_add = std::get<native::Operation>((*widening)(0x4e32ec20, 4));
  CHECK(long_add.op == Op::kFloatMultiplyAdd && !long_add.upper_half &&
        long_add.bits == 128 && !long_add.indexed_right &&
        long_add.right == 18);
  const auto complex_decoder = arm64::SelectDecoder("arm64+fcma+fp16");
  CHECK(complex_decoder && !arm64::SelectDecoder("arm64+fcma+fcma"));
  const auto indexed =
      std::get<native::Operation>((*complex_decoder)(0x6f7f7820, 4));
  CHECK(indexed.op == Op::kComplexMultiplyAdd && indexed.indexed_right &&
        indexed.right == 31 && indexed.source_lane == 3 &&
        indexed.quarter_turns == 3 && indexed.element_bits == 16 &&
        indexed.extra == indexed.dst);
  const auto rotated =
      std::get<native::Operation>((*complex_decoder)(0x6e82f420, 4));
  CHECK(rotated.op == Op::kComplexAdd && !rotated.indexed_right &&
        rotated.quarter_turns == 3 && rotated.element_bits == 32);
  const auto rdm = arm64::SelectDecoder("arm64+rdm");
  CHECK(rdm && !arm64::SelectDecoder("arm64+rdm+rdm"));
  auto baseline = arm64::Baseline(0x6f82f020, 4);
  CHECK(std::get<native::Failure>(baseline).reason == "requires_rdm");
  const auto op = std::get<native::Operation>((*rdm)(0x6f82f020, 4));
  CHECK(op.op == Op::kRoundedDoubleMultiplySubHigh && op.indexed_right &&
        op.source_lane == 0 && op.element_bits == 32 && op.bits == 128);
  CHECK(op.left == 1 && op.right == 2 && op.extra == op.dst && op.dst == 0);
  const std::array<std::uint64_t, 2> source{0x7fff80007fff0003ull,
                                            0x8000800080008000ull};
  unsigned events = 0;
  auto notify = [&] { ++events; };
  const auto byte =
      native::NarrowLanes<8, native::Narrowing::kSigned, 0, false, 8>(source,
                                                                      notify);
  CHECK(byte == 3 && !events);
  // Minimum times minimum saturates before adding -1. The unsaturated
  // mathematical sum fits, but gives a different low bit and misses QC.
  constexpr auto minimum = std::uint64_t{0} - (std::uint64_t{1} << 31);
  const auto sum = native::DoubleMultiplyLong<32, false>(
      minimum, minimum, notify, ~std::uint64_t{0});
  CHECK(sum == 0x7ffffffffffffffeull && events == 1);
  const auto difference =
      native::DoubleMultiplyLong<32, true>(1, 1, notify, 0x8000000000000000ull);
  CHECK(difference == 0x8000000000000000ull && events == 2);
  const auto high =
      native::DoubleMultiplyHigh<32, true>(0x80000000, 0x80000000, notify);
  CHECK(high == 0x7fffffff && events == 3);
}

void TestSharedReturnPath() {
  // All points are reachable: 0 -> 2 -> 1 -> 3 -> 2. A cycle of
  // transparent jumps is not a return. Do not execute it in the guest.
  std::vector<native::Point> graph(4);
  for (auto& point : graph) point.operation.emplace().op = Op::kBranch;
  graph[0].target = 2;
  graph[2].target = 1;
  graph[1].target = 3;
  graph[3].target = 2;
  auto layout = native::PlanControl(graph).points;
  CHECK(layout[0].transfer == native::Transfer::kOriginal);
  CHECK(layout[2].label);
  for (const auto& step : layout)
    CHECK(step.transfer != native::Transfer::kReturn);
  graph[3].operation->op = Op::kReturn;
  layout = native::PlanControl(graph).points;
  CHECK(layout[0].transfer == native::Transfer::kReturn);
  CHECK(!layout[2].label);
}

void TestTakenEdgeEvidence() {
  const auto lift = *arm64::SelectDecoder("arm64");
  std::array<native::Point, 3> graph{};
  std::array<std::uint8_t, 8> bytes{};
  auto& exit = graph[2].operation.emplace(Op::kRegionExit);
  exit.immediate = true;
  exit.value = 0;
  graph[0].target = 2;
  const auto put = [&](unsigned site, unsigned word) {
    graph[site].operation = std::get<native::Operation>(lift(word, site * 4));
    for (unsigned j = 0; j < 4; ++j) bytes[site * 4 + j] = word >> (8 * j);
  };
  put(1, 0xd65f03c0);
  const auto valid = [&](bool emit = true) {
    arm64::OpenStateChecks checks(bytes, graph, 256, {}, {}, false, 0, 1);
    checks.Record(0);
    checks.Record(1);
    if (emit && checks.TakenExit(2) != 256) return false;
    const auto paths = std::move(checks).Finish();
    return paths.CoversStoppedPrefix() && paths.matched == 2 && paths.taken_exits == 1 &&
           paths.returns == 1 && !paths.CoversReturningLeaf();
  };
  for (unsigned word : {0xb4000060u, 0x54ffffe1u, 0x37000061u}) {
    put(0, word);
    exit.displacement = graph[0].operation->displacement;
    CHECK(valid() && !valid(false));
    bytes[0] ^= 32;
    CHECK(!valid());
    bytes[0] ^= 32;
    exit.value = 4;
    CHECK(!valid());
    exit.value = 0;
    exit.displacement += 4;
    CHECK(!valid());
  }
  put(0, 0xb4000020);  // An in-range edge cannot hand off to the host.
  exit.displacement = 4;
  CHECK(!valid());
}

void TestFoldedRegisterCopies() {
  const auto lift = *arm64::SelectDecoder("arm64");
  {
    std::array<native::Point, 4> graph{};
    std::array<std::uint8_t, 24> bytes{};
    const auto put = [&](unsigned site, unsigned offset, unsigned word) {
      graph[site].original_word = offset;
      graph[site].operation = std::get<native::Operation>(lift(word, offset * 4));
      for (unsigned j = 0; j < 4; ++j) bytes[offset * 4 + j] = word >> (8 * j);
    };
    put(0, 0, 0x14000004);
    put(2, 4, 0xca010023);
    put(3, 5, 0xd65f03c0);
    graph[0].target = 2;
    const auto valid = [&] {
      arm64::OpenStateChecks checks(bytes, graph, 256, {}, {}, false, 3);
      for (auto site : {0u, 2u, 3u}) checks.Record(site);
      return std::move(checks).Finish().CoversReturningLeaf();
    };
    CHECK(valid());
    graph[0].target = 1;
    CHECK(!valid());
    graph[0].target = 2;
    put(0, 0, 0x14000002);  // The dense target is not the physical displacement.
    CHECK(!valid());
    put(0, 0, 0x14000004);
    bytes[16] ^= 1;
    CHECK(!valid());
    bytes[16] ^= 1;
    graph[2].original_word = 6;
    CHECK(!valid());
  }
  for (unsigned bits : {32u, 64u}) for (unsigned src = 0; src < 31; ++src) {
    const auto width = bits == 64 ? 1u << 31 : 0u;
    const auto left = src << 5, right = src << 16;
    const auto other = (src + 1) % 31;
    for (auto dst : {src, other}) {
      const auto check = [&](unsigned base) {
        const auto word = width | base | dst;
        native::Point point{};
        point.operation = std::get<native::Operation>(lift(word, 0));
        auto& op = *point.operation;
        if (bits == 64 && dst == src) {
          CHECK(op.op == Op::kNop && op.identity_write && op.dst == dst);
          CHECK(arm64::MatchesControlStep(word, 0, point));
          CHECK(!arm64::MatchesControlStep(word ^ (1u << 31), 0, point));
          op.dst = other;
          CHECK(!arm64::MatchesControlStep(word, 0, point));
        } else {
          CHECK(op.op == Op::kOr && op.left == 31 && op.right == src && op.dst == dst);
          CHECK(arm64::MatchesStateStep(word, op));
          op.right = other;
          CHECK(!arm64::MatchesStateStep(word, op));
          op.right = src;
          op.flags = true;
          CHECK(!arm64::MatchesStateStep(word, op));
        }
      };
      for (unsigned shift = 0; shift < 4; ++shift) {
        const auto mode = shift << 22;
        for (auto base : {0x0a200000u, 0x4a000000u, 0x4a200000u}) {
          const auto word = width | base | mode | left | right | dst;
          auto op = std::get<native::Operation>(lift(word, 0));
          CHECK(op.op == Op::kConstant && arm64::MatchesStateStep(word, op));
          CHECK(!arm64::MatchesStateStep(word | (1u << 10), op));
          CHECK(!arm64::MatchesStateStep(word ^ (1u << 16), op));
          CHECK(!arm64::MatchesStateStep(word | (3u << 29), op));
          op.value ^= 1;
          CHECK(!arm64::MatchesStateStep(word, op));
        }
        const auto shifted_zero = mode | ((bits - 1) << 10) | (31u << 16) | left;
        for (auto base : {0x0a000000u, 0x2a000000u}) check(base | mode | left | right);
        for (auto base : {0x0a200000u, 0x2a000000u, 0x4a000000u}) check(base | shifted_zero);
        for (auto base : {0x2a000000u, 0x4a000000u}) check(base | mode | (31u << 5) | right);
        if (shift != 3) {
          check(0x0b000000u | mode | (31u << 5) | right);
          for (auto base : {0x0b000000u, 0x4b000000u}) check(base | shifted_zero);
        }
        check(0x1adf2000u | (shift << 10) | left);
      }
      for (auto base : {0x0b3f0000u, 0x4b3f0000u})
        for (unsigned option = 0; option < 8; ++option)
          check(base | (option << 13) | (4u << 10) | left);
      for (auto kind : {0u, 1u, 5u}) {
        if (kind && bits == 32) continue;
        for (auto base : {0x1b000000u, 0x1b008000u}) {
          const auto product = base | (kind << 21) | (src << 10);
          check(product | (31u << 16) | (other << 5));
          check(product | (other << 16) | (31u << 5));
        }
      }
    }
  }
  // Shifted equal registers, inversion, flag writes, SP, reserved shifts,
  // nonzero factors, high products and pointer operations cannot witness a copy.
  for (auto word : {0xaa010420u, 0xaa210020u, 0xea010020u, 0xca010020u, 0x8b010020u,
                    0xcb0103e0u, 0xab1f0020u, 0x8bdf0020u, 0x8b3f1420u, 0x8b2103e0u,
                    0x9b020420u, 0x9b5f0420u, 0x9b7f0420u, 0x9ac22020u,
                    0x2a1f8020u, 0x1b3f0420u, 0x0b1f8020u}) {
    native::Operation copy{Op::kOr, (word >> 31) ? 64u : 32u, 0, 31, 1};
    CHECK(!arm64::MatchesStateStep(word, copy));
  }
}

void TestOpenOperandEvidence() {
  using arm64::MatchesStateStep;
  const auto fp16 = *arm64::SelectDecoder("arm64+fp16");
  for (unsigned width : {0u, 1u << 30}) {
    for (unsigned opcode : {0x2ef9f800u, 0x2ea1f800u, 0x2ee1f800u}) {
      if (!width && opcode == 0x2ee1f800u) continue;
      const auto word = opcode | width | (29u << 5) | 13u;
      auto op = std::get<native::Operation>(fp16(word, 0));
      CHECK(arm64::FloatingStep(op) && MatchesStateStep(word, op));
      for (unsigned bit = 0; bit < 32; ++bit) CHECK(!MatchesStateStep(word ^ (1u << bit), op));
      op.indexed_right = true;
      CHECK(!MatchesStateStep(word, op));
    }
    for (unsigned size = 0; size < 3; ++size) {
      for (unsigned opcode : {0x0e202800u, 0x2e202800u, 0x0e206800u, 0x2e206800u}) {
        const auto word = opcode | width | (size << 22) | (17u << 5) | 17u;
        auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
        CHECK(MatchesStateStep(word, op) && !arm64::FloatingStep(op));
        for (unsigned bit = 0; bit < 32; ++bit) CHECK(!MatchesStateStep(word ^ (1u << bit), op));
        if (op.op == Op::kAccumulateSum) {
          op.extra ^= 1;
          CHECK(!MatchesStateStep(word, op));
          op.extra = op.dst;
        }
        op.input_element_bits = op.element_bits;
        CHECK(!MatchesStateStep(word, op));
      }
    }
  }
  for (unsigned opcode : {0x0e208800u, 0x2e208800u, 0x0e209800u, 0x2e209800u, 0x0e20a800u})
    for (unsigned shape : {0u, 0x40000000u, 0x50000000u})
      for (unsigned size = 0; size < 4; ++size) {
        if ((!shape && size == 3) || (shape == 0x50000000u && size != 3)) continue;
        const auto word = opcode | shape | (size << 22) | (7u << 5) | 2u;
        auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
        CHECK(op.immediate && MatchesStateStep(word, op));
        CHECK(!MatchesStateStep(word ^ (1u << 29), op));
        CHECK(!MatchesStateStep(0x0e203ce2u | shape | (size << 22), op));
        op.immediate = false;
        CHECK(!MatchesStateStep(word, op));
      }
  // Independently constructed scalar FCVT encodings cover every ordered
  // pair of distinct precisions, including half without FP16 arithmetic.
  for (unsigned word : {0x1e22c0e3u, 0x1e23c0e3u, 0x1e6240e3u,
                        0x1e63c0e3u, 0x1ee240e3u, 0x1ee2c0e3u}) {
    auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
    CHECK(op.op == Op::kFloatConvert && arm64::FloatingStep(op) && MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit) CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.bits = op.source_bits;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned word : {0xd53bd041u, 0xd51bd05fu, 0xd53be05fu, 0xd51b4423u,
                        0xd50b7521u, 0xd5298302u, 0xd508751fu, 0xd528831fu}) {
    std::array<native::Point, 1> point{};
    point[0].operation = std::get<native::Operation>(arm64::Baseline(word, 0));
    auto match = [&](unsigned encoding) {
      std::array<std::uint8_t, 4> bytes{};
      for (unsigned j = 0; j < 4; ++j) bytes[j] = encoding >> (8 * j);
      arm64::OpenStateChecks checks(bytes, point, 256);
      const auto event = checks.SystemRegisterAccess(0);
      if (!event) return false;
      CHECK(event->pc == 256 && event->word == word && !checks.SystemRegisterAccess(0));
      return true;
    };
    CHECK(match(word));
    for (unsigned bit = 0; bit < 32; ++bit) CHECK(!match(word ^ (1u << bit)));
    point[0].operation->bits = 32;
    CHECK(!match(word));
    // Even a consistent word and operation cannot authorize a write
    // to a read-only counter, a flags transfer, or an unknown selector.
    point[0].operation.emplace(Op::kSystemWrite, 64, 31, 3);
    for (unsigned invalid : {0xd51be043u, 0xd51b4203u, 0xd51fffe3u}) {
      point[0].operation->value = (invalid >> 5) & 0xffff;
      CHECK(!match(invalid));
    }
  }
  const auto half_compare = *arm64::SelectDecoder("arm64+fp16");
  // Exercise every index, including M as a lane bit for half precision
  // and as the high register bit for single and double precision.
  for (unsigned element : {16u, 32u, 64u}) {
    for (unsigned form : {0x0f009000u, 0x2f009000u}) {
      for (unsigned shape : {0u, 0x40000000u, 0x50000000u}) {
        if (!shape && element == 64) continue;
        for (unsigned lane = 0; lane < 128 / element; ++lane) {
          const unsigned factor = element == 16 ? 13 : 29;
          const unsigned size = element == 16 ? 0 : element == 32 ? 2 : 3;
          const unsigned index = lane * (element / 16);
          const auto word = form | shape | (size << 22) | (factor << 16) | (index & 3) << 20 |
                            (index >> 2) << 11 | (7u << 5) | factor;
          auto op = std::get<native::Operation>(half_compare(word, 0));
          CHECK(op.right == factor && op.source_lane == lane && op.element_bits == element);
          CHECK(arm64::FloatingStep(op) && MatchesStateStep(word, op));
          for (unsigned bit = 0; bit < 32; ++bit)
            CHECK(!MatchesStateStep(word ^ (1u << bit), op));
          op.source_lane ^= 1;
          CHECK(!MatchesStateStep(word, op));
          op.source_lane ^= 1;
          op.indexed_right = false;
          CHECK(!MatchesStateStep(word, op));
        }
      }
    }
  }
  // Pairwise outputs concatenate two inputs. Reductions have just one
  // source and a scalar result, even for a full 128-bit input.
  for (unsigned selector : {0u, 0x800000u, 0x3000u, 0x803000u, 0x1000u}) {
    const auto check_group = [&](unsigned base, native::LanePattern pattern) {
      const auto word = base | selector;
      auto op = std::get<native::Operation>(half_compare(word, 0));
      CHECK(op.lane_pattern == pattern && arm64::FloatingStep(op) && MatchesStateStep(word, op));
      for (unsigned bit = 0; bit < 32; ++bit)
        CHECK(!MatchesStateStep(word ^ (1u << bit), op));
      op.indexed_right = true;
      CHECK(!MatchesStateStep(word, op));
      op.indexed_right = false;
      op.lane_pattern = native::LanePattern::kIndependent;
      CHECK(!MatchesStateStep(word, op));
    };
    for (unsigned base : {0x2e420420u, 0x6e420420u, 0x2e22c420u, 0x6e22c420u, 0x6e62c420u})
      check_group(base, native::LanePattern::kPairs);
    for (unsigned base : {0x5e30c820u, 0x7e30c820u, 0x7e70c820u})
      check_group(base, native::LanePattern::kTreeReduction);
    if (selector != 0x1000u)
      for (unsigned base : {0x0e30c820u, 0x4e30c820u, 0x6e30c820u})
        check_group(base, native::LanePattern::kTreeReduction);
  }
  for (unsigned word : {0x9eae0020u, 0x9eaf0020u, 0x1ee60020u, 0x1ee70020u,
                        0x9ee60020u, 0x9ee70020u, 0x1ee04020u}) {
    auto op = std::get<native::Operation>(half_compare(word, 0));
    CHECK(op.op == Op::kBitMove && MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit) {
      // W and X both transfer exactly 16 bits for a half-precision FMOV.
      if (bit == 31 && (word & 0x7ffefc00u) == 0x1ee60000u) continue;
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    }
    std::swap(op.left_view, op.data_view);
    if (op.left_view != op.data_view) CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned word : {0x7ea2d420u, 0x7ee2d420u, 0x2ec21420u, 0x6ee2d420u,
                        0x5e22dc20u, 0x4e421c20u, 0x0e22fc20u, 0x5ee2fc20u,
                        0x4e22f420u, 0x4ee2f420u, 0x0e420420u, 0x4ea2c420u,
                        0x6e421c20u, 0x6e423c20u, 0x0e421420u, 0x4ec21420u}) {
    auto op = std::get<native::Operation>(half_compare(word, 0));
    CHECK(arm64::FloatingStep(op) && MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.lane_pattern = native::LanePattern::kPairs;
    CHECK(!MatchesStateStep(word, op));
    op.lane_pattern = native::LanePattern::kIndependent;
    op.bits = op.bits == 128 ? 64 : 128;
    CHECK(!MatchesStateStep(word, op));
  }
  // Scalar addend, implicit destination accumulator, and indexed factors
  // have different encoded operand roles. Mutating any bit must lose proof.
  for (unsigned word : {0x1f020c20u, 0x1f428c20u, 0x1f220c20u, 0x1f628c20u, 0x1fc20c20u,
                        0x0e22cc20u, 0x4ee2cc20u, 0x4e420c20u, 0x4fa21820u, 0x4fc25820u,
                        0x5fa21820u, 0x5fc25820u, 0x4f321820u}) {
    auto op = std::get<native::Operation>(half_compare(word, 0));
    CHECK(arm64::FloatingStep(op) && MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.extra ^= 1;
    CHECK(!MatchesStateStep(word, op));
    op.extra ^= 1;
    op.input_element_bits = 16;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned word : {0x0e422420u, 0x7ec22420u, 0x6ef8c820u, 0x5ef8e820u}) {
    CHECK(std::holds_alternative<native::Failure>(arm64::Baseline(word, 0)));
    auto op = std::get<native::Operation>(half_compare(word, 0));
    CHECK(arm64::FloatingMaskStep(op) && MatchesStateStep(word, op));
    op.element_bits = 32;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned word : {0x0ea16400u, 0x6e626c20u, 0x6e20a400u, 0x0e62ac20u,
                        0x4ee2bc20u, 0x4ee23420u, 0x6e223c20u, 0x6e205800u,
                        0x2e605800u, 0x4e604820u, 0x6ea04820u, 0x5e0c0401u,
                        0x2ea1e402u, 0x4ee0d821u, 0x4e20e400u, 0x6e62ec20u,
                        0x5ea0c820u, 0x7ee0d820u, 0x5e62e420u, 0x0ea0e820u}) {
    auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
    CHECK(arm64::OpenStateChecks::NeedsVectorAccess(op));
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit=0;bit<32;++bit) CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.lane_pattern = op.lane_pattern == native::LanePattern::kPairs
                        ? native::LanePattern::kIndependent : native::LanePattern::kPairs;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned wide : {0u, 1u}) for (unsigned invert : {0u, 1u})
    for (unsigned shift = 0; shift < 4; ++shift) for (unsigned dst : {1u, 31u}) {
      const auto distance = wide ? 63u : 31u;
      const auto word = 0x6a020020u | (wide << 31) | (shift << 22) | (invert << 21) |
                        (distance << 10) | dst;
      auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(MatchesStateStep(word, op));
      for (unsigned bit : {0u, 5u, 10u, 16u, 21u, 22u, 29u, 30u, 31u})
        CHECK(!MatchesStateStep(word ^ (1u << bit), op));
      op.flags = false;
      CHECK(!MatchesStateStep(word, op));
    }
  const auto decode = [](std::uint32_t word) {
    return std::get<native::Operation>(arm64::Baseline(word, 0));
  };
  for (unsigned opc = 0; opc < 8; ++opc) {
    for (unsigned lhs : {2u, 31u}) for (unsigned rhs : {2u, 9u, 31u}) {
      for (unsigned dst : {2u, 9u, 31u}) {
        const auto word = 0x1a000000u | (opc << 29) | (rhs << 16) | (lhs << 5) | dst;
        auto op = decode(word);
        const bool observable = dst != 31 || op.flags;
        CHECK(MatchesStateStep(word, op) == observable);
        for (unsigned bit = 0; bit < 32; ++bit)
          CHECK(!MatchesStateStep(word ^ (1u << bit), op));
        op.immediate = true;
        CHECK(!MatchesStateStep(word, op));
      }
    }
  }
  for (unsigned width : {0u, 1u}) for (unsigned sub : {0u, 1u})
    for (unsigned immediate : {0u, 1u}) for (unsigned guard = 0; guard < 16; ++guard)
      for (unsigned fallback = 0; fallback < 16; ++fallback) {
        const auto word = 0x3a400040u | (width << 31) | (sub << 30) | (9u << 16) |
                          (guard << 12) | (immediate << 11) | fallback;
        auto op = decode(word);
        CHECK(MatchesStateStep(word, op));
        for (unsigned bit : {4u, 5u, 10u, 11u, 16u, 21u, 22u, 29u, 30u, 31u})
          CHECK(!MatchesStateStep(word ^ (1u << bit), op));
        CHECK(MatchesStateStep(word ^ 1u, op) == (guard >= 14));
        CHECK(!MatchesStateStep(word ^ (1u << 13), op));
        op.dst = 0;
        CHECK(!MatchesStateStep(word, op));
      }
  for (auto encoding : {0x9b407c00u, 0x9bc07c00u}) {
    for (unsigned left : {0u, 5u, 31u}) for (unsigned right : {0u, 5u, 31u}) {
      const auto word = encoding | (right << 16) | (left << 5) | 5;
      auto op = decode(word);
      CHECK(MatchesStateStep(word, op));
      for (unsigned bit = 0; bit < 32; ++bit)
        CHECK(!MatchesStateStep(word ^ (1u << bit), op));
      op.left_extension.width = 32;
      CHECK(!MatchesStateStep(word, op));
    }
  }
  const auto lift_extract = *arm64::SelectDecoder("arm64");
  for (unsigned width : {32u, 64u}) {
    for (unsigned shift = 0; shift < width; ++shift) {
      for (unsigned high : {2u, 9u, 31u}) for (unsigned low : {2u, 9u, 31u}) {
        const auto word = (width == 64 ? 0x93c00002u : 0x13800002u) |
                          (high << 5) | (low << 16) | (shift << 10);
        const auto raw = decode(word);
        auto lifted = std::get<native::Operation>(lift_extract(word, 0));
        const auto matches_lift = [&](unsigned encoding) {
          if (!shift && width == 64 && low == 2) {
            native::Point point{};
            point.operation = lifted;
            return lifted.identity_write && arm64::MatchesControlStep(encoding, 0, point);
          }
          return MatchesStateStep(encoding, lifted);
        };
        CHECK(MatchesStateStep(word, raw) && matches_lift(word));
        if (!shift) {
          CHECK(!matches_lift(word ^ (1u << 16)));
          if (high != 31 || low != 31) CHECK(!matches_lift(word | (1u << 10)));
        }
        if (shift && (high == 31) != (low == 31)) {
          CHECK(lifted.op == native::Op::kUnsignedField && lifted.left == (high == 31 ? low : high));
          CHECK(lifted.field.source == (high == 31 ? shift : 0) &&
                lifted.field.destination == (low == 31 ? width - shift : 0) &&
                lifted.field.width == (high == 31 ? width - shift : shift));
          auto wrong = lifted;
          wrong.field.width--;
          CHECK(!MatchesStateStep(word, wrong));
          wrong = lifted;
          wrong.left ^= 1;
          CHECK(!MatchesStateStep(word, wrong));
          wrong = lifted;
          std::swap(wrong.field.source, wrong.field.destination);
          CHECK(!MatchesStateStep(word, wrong));
          CHECK(!MatchesStateStep(word ^ (1u << (high == 31 ? 5 : 16)), lifted));
        }
        for (unsigned bit = 0; bit < 32; ++bit)
          CHECK(!MatchesStateStep(word ^ (1u << bit), raw));
        CHECK(!matches_lift(word ^ (1u << 22)));
        if (width == 32) CHECK(!MatchesStateStep(word | (1u << 15), lifted));
        lifted.flags = true;
        CHECK(!matches_lift(word));
        auto bad = raw;
        bad.op = native::Op::kRor;
        bad.immediate = true;
        if (high != low || !shift) CHECK(!MatchesStateStep(word, bad));
        bad = raw;
        bad.value += width;
        CHECK(!MatchesStateStep(word, bad));
      }
    }
  }
  for (unsigned vector : {0u, 1u}) for (unsigned kind : {0u, 1u, 2u}) {
    for (int delta : {-1048576, -4, 0, 4, 1048572}) {
      constexpr std::uint64_t pc = 0x200000;
      const auto word = 0x18000000u | (kind << 30) | (vector << 26) |
                        ((std::uint32_t(delta / 4) & 0x7ffffu) << 5) | 31u;
      auto op = decode(word);
      CHECK(op.op == native::Op::kRelativeLoad && op.displacement == delta);
      op.op = native::Op::kLoad;
      op.value = pc + static_cast<std::uint64_t>(delta);
      op.displacement = 0;
      CHECK(!op.PlainDataTransfer() && arm64::OpenMemoryOrder::Supports(op));
      CHECK(arm64::OpenStateChecks::NeedsVectorAccess(op) == bool(vector));
      CHECK(MatchesStateStep(word, op, pc));
      CHECK(!MatchesStateStep(word, op));
      CHECK(!MatchesStateStep(word, op, pc + 4));
      CHECK(!MatchesStateStep(word | 0xc0000000u, op, pc));
      for (unsigned bit : {0u, 5u, 23u, 26u, 30u, 31u})
        CHECK(!MatchesStateStep(word ^ (1u << bit), op, pc));
      op.memory.sign = !op.memory.sign;
      CHECK(!MatchesStateStep(word, op, pc));
      op.memory.sign = !op.memory.sign;
      op.symbolic_pc = true;
      CHECK(!MatchesStateStep(word, op, pc));
      op.symbolic_pc = false;
      op.memory.stack = true;
      CHECK(!MatchesStateStep(word, op, pc));
    }
  }
  // Flip a semantic field while retaining the previously selected operation.
  for (auto word : {0x5ac00020u, 0xdac00020u, 0x5ac00420u, 0xdac00420u, 0x5ac00820u,
                    0xdac00820u, 0xdac00c20u, 0x5ac01020u, 0xdac01020u, 0x5ac01420u, 0xdac01420u}) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit : {0u, 5u, 10u, 16u, 31u}) CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.left_view = native::RegisterView::kVectorLow;
    CHECK(!MatchesStateStep(word, op));
  }
  CHECK(!MatchesStateStep(0x5ac00c20u, decode(0x5ac00820u)));
  // Every legal interval including full-width, shifted and wrapping aliases.
  for (unsigned bits : {32u, 64u}) {
    for (unsigned kind = 0; kind < 3; ++kind) {
      for (unsigned rotate = 0; rotate < bits; ++rotate) {
        for (unsigned last = 0; last < bits; ++last) {
          const auto word = (bits == 64 ? 0x93400020u : 0x13000020u) |
                            (kind << 29) | (rotate << 16) | (last << 10);
          auto op = decode(word);
          CHECK(MatchesStateStep(word, op));
          for (unsigned bit : {0u, 5u, 10u, 16u, 22u, 29u, 30u, 31u})
            CHECK(!MatchesStateStep(word ^ (1u << bit), op));
          CHECK(!MatchesStateStep(word | (3u << 29), op));
          for (unsigned dst : {0u, 1u}) {
            const auto encoding = word | dst;
            native::Operation copy{Op::kOr, bits, dst, 31, 1};
            const bool whole = !rotate && last + 1 == bits;
            const bool unchanged = kind == 1 && dst == 1 && !rotate;
            CHECK(MatchesStateStep(encoding, copy) == (whole || unchanged));
            copy.right = 2;
            CHECK(!MatchesStateStep(encoding, copy));
            native::Point point{};
            point.operation = std::get<native::Operation>(lift_extract(encoding, 0));
            if (bits == 64 && dst && (whole || unchanged)) {
              CHECK(point.operation->identity_write && arm64::MatchesControlStep(encoding, 0, point));
              CHECK(!arm64::MatchesControlStep(encoding ^ (1u << 31), 0, point));
              CHECK(!arm64::MatchesControlStep(encoding ^ (1u << 16), 0, point));
            } else {
              CHECK(MatchesStateStep(encoding, *point.operation));
            }
          }
          const auto zero = word | (31u << 5);
          CHECK(MatchesStateStep(zero, std::get<native::Operation>(lift_extract(zero, 0))));
          op.field.width = 0;
          CHECK(!MatchesStateStep(word, op));
        }
      }
    }
  }
  for (auto word : {0x39801060u, 0x39c01060u, 0x79800460u, 0x79c00460u,
                    0xb9800460u, 0xb8a47860u, 0x69400460u, 0x68c10460u}) {
    auto op = decode(word);
    CHECK(op.memory.sign && MatchesStateStep(word, op));
    CHECK(!MatchesStateStep(word ^ (1u << 22), op));
    op.bits = op.bits == 64 ? 32 : 64;
    CHECK(!MatchesStateStep(word, op));
    op = decode(word);
    op.memory.sign = false;
    CHECK(!MatchesStateStep(word, op));
  }
  CHECK(!MatchesStateStep(0xb9c00460u, decode(0x79c00460u)));
  CHECK(!MatchesStateStep(0xf9800460u, decode(0xb9800460u)));
  CHECK(!MatchesStateStep(0x69000460u, decode(0x69400460u)));
  // Only flag-free Rd=31 writes SP. Rn=31 always reads SP in these
  // classes, while an extended Rm=31 contributes zero.
  for (unsigned wide : {0u, 1u})
    for (unsigned action = 0; action < 4; ++action)
      for (unsigned base : {7u, 31u})
        for (unsigned dst : {9u, 31u}) {
          const auto fields = (wide << 31) | (action << 29) | (base << 5) | dst;
          const bool stack = base == 31 || (dst == 31 && !(action & 1));
          for (unsigned operand : {0x11001400u, 0x11400400u, 0x0b210c00u, 0x0b3fd000u}) {
            const auto word = fields | operand;
            auto op = decode(word);
            CHECK(MatchesStateStep(word, op));
            for (unsigned bit : {0u, 5u, 10u, 16u, 29u, 30u, 31u})
              CHECK(!MatchesStateStep(word ^ (1u << bit), op));
            if (stack) {
              op.subtract_offset = !op.subtract_offset;
              CHECK(!MatchesStateStep(word, op));
              op = decode(word);
              op.op = action & 2 ? Op::kSub : Op::kAdd;
              CHECK(!MatchesStateStep(word, op));
            }
            op = decode(word);
            if (op.immediate) ++op.displacement;
            else op.right_extension.sign = !op.right_extension.sign;
            CHECK(!MatchesStateStep(word, op));
          }
        }
  const auto extended_sp = decode(0x8b2143ffu);
  CHECK(!MatchesStateStep(0x8b2157ffu, extended_sp));  // reserved scale
  CHECK(!MatchesStateStep(0x8b0103ffu, extended_sp));  // shifted ZR operands
  for (auto [word, mask] : std::initializer_list<std::pair<std::uint32_t, std::uint32_t>>{
           {0xf8695903, 0x8000}, {0xb8287941, 0x1000}, {0xb8786937, 0x2000},
           {0x8b294908, 0x400}, {0x1aca0909, 0x400}, {0x1ac82535, 0x400},
           {0x9ba97d01, 0x800000}, {0x9bab3153, 0x400}, {0x1b08a542, 0x8000},
           {0x1b082408, 0x10000}, {0x1b087c28, 0x80000000},
           {0xd37e7d01, 0x400}, {0x53013d4a, 0x10000}, {0x531f7908, 0x400000},
           {0x121f396b, 0x10000}, {0x720002df, 0x60000000}, {0x0a210108, 0x200000},
           {0x72a00337, 0x200000}, {0x1a9616d6, 0x1000}, {0x1a9f07e8, 0x400},
           {0x1a891102, 0x40000000}, {0x9e6703e0, 0x10000}, {0x1e604000, 0x400000},
           {0x6f03e541, 0x20}, {0x6f00e400, 0x40000000}, {0x4f07e7e1, 0x20000000}}) {
    const auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    CHECK(!MatchesStateStep(word ^ mask, op));
    CHECK(!MatchesStateStep(word ^ 1, op));
  }
  for (unsigned imm = 0; imm < 256; ++imm) {
    for (auto base : {0x1e201006u, 0x1e601006u, 0x1ee01006u}) {
      const auto word = base | (imm << 13);
      auto op = std::get<native::Operation>(half_compare(word, 0));
      CHECK(MatchesStateStep(word, op));
      for (unsigned bit = 0; bit < 32; ++bit)
        CHECK(!MatchesStateStep(word ^ (1u << bit), op));
      op.value ^= 1;
      CHECK(!MatchesStateStep(word, op));
    }
    for (unsigned mode : {1u, 3u, 5u, 7u, 9u, 11u}) {
      for (unsigned form : {0u, 1u, 2u, 3u}) {
        const auto word = 0x0f000405u | (form << 29) | (mode << 12) |
                          ((imm & 224) << 11) | ((imm & 31) << 5);
        auto op = decode(word);
        CHECK(op.left == op.dst && MatchesStateStep(word, op));
        for (unsigned bit : {0u, 5u, 11u, 12u, 16u, 29u, 30u})
          CHECK(!MatchesStateStep(word ^ (1u << bit), op));
        op.left ^= 1;
        CHECK(!MatchesStateStep(word, op));
        op.left ^= 1;
        op.value ^= 1;
        CHECK(!MatchesStateStep(word, op));
      }
    }
    for (auto mode : {0u, 2u, 4u, 6u, 8u, 10u, 12u, 13u, 14u, 15u}) {
      for (unsigned invert : {0u, 1u}) {
        const auto word = 0x4f000405u | (invert << 29) | (mode << 12) |
                          ((imm & 224) << 11) | ((imm & 31) << 5);
        auto op = decode(word);
        CHECK(MatchesStateStep(word, op));
        CHECK(!MatchesStateStep(word ^ 32u, op));
        if (mode < 12) CHECK(!MatchesStateStep(word | 0x1000u, op));
        op.value ^= 1;
        CHECK(!MatchesStateStep(word, op));
      }
    }
  }
  for (auto word : {0x4e080d00u, 0x0e010f08u, 0x4e040c40u, 0x4e180421u, 0x0e1f0401u}) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit : {0u, 5u, 11u, 29u, 30u, 31u})
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    if (word & 0x800) op.source_bits ^= 96;
    else op.source_lane ^= 1;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned bits : {16u, 32u, 64u}) for (unsigned shape : {0u, 4u, 5u}) {
    if (bits == 64 && !shape) continue;
    for (unsigned u : {0u, 1u}) for (unsigned frac = 1; frac <= bits; ++frac) {
      for (unsigned base : {0x0f00e420u, 0x0f00fc20u}) {
        const auto word = base | (shape << 28) | (u << 29) | ((2 * bits - frac) << 16);
        auto op = std::get<native::Operation>(half_compare(word, 0));
        CHECK(op.fractional_bits == frac && MatchesStateStep(word, op));
        for (unsigned bit = 0; bit < 32; ++bit)
          CHECK(!MatchesStateStep(word ^ (1u << bit), op));
        op.rounding = native::Rounding::kPositive;
        CHECK(!MatchesStateStep(word, op));
        op = std::get<native::Operation>(half_compare(word, 0));
        op.fractional_bits = 0;
        CHECK(!MatchesStateStep(word, op));
      }
    }
  }
  for (unsigned base : {0x0e79d820u, 0x7e79c820u, 0x4e79a820u, 0x5ef9b820u}) {
    const auto op = std::get<native::Operation>(half_compare(base, 0));
    CHECK(MatchesStateStep(base, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(base ^ (1u << bit), op));
  }
  for (auto word : {0x1e220121u, 0x9e630142u, 0x1e02e960u, 0x9e58fc83u, 0x1e38001fu,
                    0x1e22c022u, 0x1e624021u, 0x1e612000u, 0x1e202028u,
                    0x7e61d800u, 0x7e21d900u, 0x5e21a800u, 0x5ea1b800u,
                    0x1e214231u, 0x1e264001u, 0x1e61c001u, 0x1e20c001u,
                    0x1e642070u, 0x1e641426u, 0x1e650c83u, 0x1e211802u, 0x1e624821u, 0x1e628821u}) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    if (op.op == Op::kFloatCompare) op.signal_all_nans = !op.signal_all_nans;
    else if (op.op == Op::kIntegerToFloat || op.op == Op::kFloatToInteger)
      ++op.fractional_bits;
    else op.left_view = native::RegisterView::kVectorHigh;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned option = 0; option < 16; ++option) {
    if (!(option & 3)) continue;
    const unsigned word = 0xd50330bfu | (option << 8);
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.value &= ~3u;
    CHECK(!MatchesStateStep(word & ~0x300u, op));
  }
  for (auto word : {0x4e0c1d20u, 0x6e180420u, 0x0e143c0cu, 0x4e183c6au,
                    0x0e403800u, 0x4ee12c01u, 0x2e288d20u, 0x4ee0b800u,
                    0x0e200800u, 0x0e205800u, 0x4e211c01u, 0x4ea21c40u,
                    0x2ea0fa10u, 0x0e20a920u, 0x6e641c41u, 0x6e004001u, 0x2e624400u,
                    0x4e228420u, 0x6e228420u, 0x4e220c20u, 0x4e228c20u}) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit : {0u, 5u, 21u, 30u, 31u})
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.indexed_right = true;
    CHECK(!MatchesStateStep(word, op));
  }
  for (auto word : {0x2eb71f10u, 0x6ee21c20u, 0x2e621c20u}) {
    auto op = decode(word);
    op.extra ^= 1;
    CHECK(!MatchesStateStep(word, op));
  }
  for (unsigned mode = 0; mode <= 5; ++mode) for (unsigned u : {0u, 1u}) {
    if (!u && mode == 4) continue;
    for (unsigned amount = 0; amount < 64; ++amount) {
      const auto word = 0x5f400445u | (u << 29) | (amount << 16) | (mode << 12);
      auto op = decode(word);
      CHECK(MatchesStateStep(word, op));
      for (unsigned bit = 0; bit < 32; ++bit)
        CHECK(!MatchesStateStep(word ^ (1u << bit), op));
      if (op.accumulate_shift || op.insert_shift) {
        op.right ^= 1;
        CHECK(!MatchesStateStep(word, op));
      }
    }
  }
  const auto verify_product = [&](unsigned word) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    if (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub) {
      op.extra ^= 1;
      CHECK(!MatchesStateStep(word, op));
      op.extra ^= 1;
    }
    if (op.indexed_right) {
      op.source_lane ^= 1;
      CHECK(!MatchesStateStep(word, op));
      op.source_lane ^= 1;
    }
    op.input_element_bits = op.element_bits;
    CHECK(!MatchesStateStep(word, op));
  };
  for (unsigned q : {0u, 1u}) for (unsigned size : {0u, 1u, 2u}) {
    const auto shape = (q << 30) | (size << 22);
    for (unsigned base : {0x0e229c20u, 0x0e229420u, 0x2e229420u})
      verify_product(base | shape);
    for (unsigned u : {0u, 1u}) {
      for (unsigned code : {0u, 1u, 2u, 3u, 8u, 10u, 12u})
        verify_product(0x0e220020u | shape | (u << 29) | (code << 12));
    }
    if (!size) continue;
    for (unsigned index = 0; index < 8; ++index) {
      const auto operands = shape | ((index & 4) << 9) | ((index & 2) << 20) |
                            ((index & 1) << 20) | 0x20020u;
      for (unsigned base : {0x0f008000u, 0x2f000000u, 0x2f004000u, 0x0f002000u,
                            0x0f006000u, 0x0f00a000u, 0x2f002000u, 0x2f006000u, 0x2f00a000u})
        verify_product(base | operands);
    }
  }
  for (auto word : {0x5ee28420u, 0x7ee28420u, 0x5ee24420u, 0x7ee25420u,
                    0x5ee23420u, 0x7ee23c20u, 0x5ee28c20u, 0x7ee28c20u,
                    0x5ee0b820u, 0x7ee0b820u, 0x5ee09820u, 0x5ee0a820u,
                    0x2eb71f10u, 0x6ee21c20u, 0x2e621c20u, 0x2e254202u, 0x4ea26020u,
                    0x2f20a421u, 0x0f10a462u, 0x4f0fa420u, 0x4f819000u, 0x4fd99842u,
                    0x0e616800u, 0x4e616820u, 0x0e617820u, 0x4e617820u,
                    0x6e62dc21u, 0x2e22fc20u, 0x4ee2d420u, 0x0e22d420u,
                    0x6e61d821u, 0x0e21d862u, 0x4ea1b820u, 0x0fba9821u,
                    0x0f3f54a5u, 0x0f300400u, 0x2e303800u, 0x5ef1b800u, 0x2e30a800u,
                    0x0ea098a5u, 0x0e612821u, 0x4eb1b800u, 0x2e27c0d0u}) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    op.element_bits *= 2;
    CHECK(!MatchesStateStep(word, op));
  }
  for (auto word : {0x0d40c905u, 0x4d408100u, 0x0d409105u, 0x0d4041c1u,
                    0x0cdf0024u, 0x0c9f883fu, 0x4c82703fu, 0x4c40a020u}) {
    auto op = decode(word);
    CHECK(MatchesStateStep(word, op));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!MatchesStateStep(word ^ (1u << bit), op));
    for (unsigned mode = 0; mode < 4; ++mode) {
      arm64::OpenMemoryOrder group(op);
      group.Site(8, op.TransferSequence().count + (mode == 1));
      group.Structure(op.ReadsMemory(), op.memory.layout, op.bits, op.memory.bits,
                      op.register_count, op.dst + (mode == 2),
                      op.ReadsMemory() ? op.destination_lane : op.source_lane);
      if (op.memory.Writeback() != (mode == 3)) group.Writeback(op.left);
      CHECK(group.Ordered() == (mode == 0));
    }
    op.memory.order = native::MemoryOrder::kAcquireRcpc;
    CHECK(!MatchesStateStep(word, op));
  }
  native::Operation address{Op::kConstant, 64, 8};
  address.value = 0x41f000;
  CHECK(MatchesStateStep(0xf00000e8, address, 0x400ffc));
  CHECK(!MatchesStateStep(0xf00000e8, address));
  CHECK(!MatchesStateStep(0xf00000e8, address, 0x401000));
  address.value = 0x3ff000;
  CHECK(MatchesStateStep(0xf0ffffe8, address, 0x400100));
  address.value = 0x4000ff;
  CHECK(MatchesStateStep(0x70ffffe8, address, 0x400100));
  CHECK(!MatchesStateStep(0x70ffffe8, address, 0x400104));
  // Exercise every legal period, rotation and run length of a mask,
  // including repeated subwords and a set high bit.
  for (unsigned wide : {0u, 1u})
    for (unsigned bits = 0; bits != 8192; ++bits) {
      const auto word = (wide << 31) | 0x12000020u | (bits << 10);
      auto result = arm64::Baseline(word, 0);
      if (auto* op = std::get_if<native::Operation>(&result)) {
        CHECK(MatchesStateStep(word, *op));
        op->value ^= 1;
        CHECK(!MatchesStateStep(word, *op));
      }
    }
}

// Enumerate one loop and one named scope around two distinct calls and
// a return. The interpreter follows the emitted boundaries directly.
// Each position has one successor, so a repeated position proves a cycle.
void TestOpenLoopLayouts() {
  using Kind = native::LayoutRange::Kind;
  std::array<native::Point, 3> graph{};
  graph[0].operation.emplace(Op::kCall, 64);
  graph[1].operation.emplace(Op::kCall, 64);
  graph[2].operation.emplace(Op::kReturn, 64);
  native::ControlLayout layout;
  layout.points.resize(graph.size());
  for (auto& step : layout.points) step.label = true;
  // ABC are the physical events, L..E the loop, S..T the scope,
  // X the loop transfer and Y the scope exit.
  std::string order = "ABCELSTXY";
  layout.ranges.resize(order.size());
  unsigned checked = 0;
  do {
    const auto loop = order.find('L'), end = order.find('E');
    const auto scope = order.find('S'), close = order.find('T');
    const auto jump = order.find('X'), leave = order.find('Y');
    if (!(loop < jump && jump < end && scope < leave && leave < close)) continue;
    if ((loop < scope && scope < end && end < close) ||
        (scope < loop && loop < close && close < end)) continue;
    for (bool restart : {false, true}) {
      ++checked;
      auto& ranges = layout.ranges;
      ranges[loop] = {Kind::kLoop};
      ranges[end] = {Kind::kEnd};
      ranges[scope] = {Kind::kBeginScope, 17};
      ranges[close] = {Kind::kEndScope, 17};
      ranges[jump] = {restart ? Kind::kContinue : Kind::kBreak};
      ranges[leave] = {Kind::kLeave, 17};
      for (std::size_t i = 0; i < graph.size(); ++i)
        ranges[order.find(static_cast<char>('A' + i))] = {Kind::kBlock, i, i + 1};

      const bool proved = native::VerifyOpenControl(graph, layout);
      std::array<bool, 9> visited{};
      std::string trace;
      for (std::size_t pc = 0; pc < order.size() && !visited[pc];) {
        visited[pc] = true;
        const char event = order[pc++];
        if (event == 'E' || (event == 'X' && restart)) pc = loop + 1;
        else if (event == 'X') pc = end + 1;
        else if (event == 'Y') pc = close + 1;
        else if (event <= 'C') {
          trace += event;
          if (event == 'C') break;
        }
      }
      // Unreachable loop headers have no incoming proof obligation.
      if (proved || visited[loop]) CHECK(proved == (trace == "ABC"));
    }
  } while (std::next_permutation(order.begin(), order.end()));
  CHECK(checked == 10080);
}

void EmitRegisterCall(const native::OpenTransfer& event, arm64::OpenRequestEmission& out) {
  out.CaptureRegister(std::get<unsigned>(event.target));
  out.PublishLink(30, *event.resume, false);
  out.Transfer(ir::CallTransfer::kOrdinary, event.pc, false);
}

void TestOpenControlReplay() {
  {
    using arm64::OpenMemoryOrder;
    const auto decode = [](unsigned word) {
      return std::get<native::Operation>(arm64::Baseline(word, 0));
    };
    const auto pair = decode(0xa8c17bfdu);  // LDP X29,X30,[SP],#16
    using native::MemoryWitness;
    CHECK(native::VerifyMemoryRequest(pair, true, 2, 8) == MemoryWitness::kOrdered);
    CHECK(native::VerifyMemoryRequest(pair, true, 1, 16) == MemoryWitness::kMismatch);
    CHECK(native::VerifyMemoryRequest(pair, false, 2, 8) == MemoryWitness::kMismatch);
    auto acquired = pair;
    acquired.memory.order = native::MemoryOrder::kAcquire;
    CHECK(native::VerifyMemoryRequest(acquired, true, 2, 8) == MemoryWitness::kNormalOnly);
    for (auto encoding : {0x08dffc20u, 0x089ffc20u, 0x085f7c20u, 0x08047c20u,
                          0x085ffc20u, 0x0804fc20u}) {
      for (unsigned size = 0; size < 4; ++size) {
        const auto word = encoding | (size << 30);
        const auto op = decode(word);
        CHECK(arm64::MatchesStateStep(word, op) && OpenMemoryOrder::Supports(op));
        for (unsigned bit = 0; bit < 32; ++bit)
          CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), op));
        OpenMemoryOrder witness(op);
        const auto load = op.ReadsMemory();
        if (!load) witness.StoreInput(0);
        witness.Issue(load, 8u << size, false, {op.memory.order, op.memory.exclusive});
        if (load) witness.Publish(0, 0);
        if (op.ConditionalStore()) {
          CHECK(!witness.Complete(op));
          witness.PublishStatus(4);
        }
        CHECK(witness.Complete(op) && witness.Ordered());
        OpenMemoryOrder missing(op);
        if (!load) missing.StoreInput(0);
        missing.Issue(load, 8u << size, false);
        if (load) missing.Publish(0, 0);
        if (op.ConditionalStore()) missing.PublishStatus(4);
        CHECK(!missing.Complete(op));
      }
    }
    // A pair consumes two slots but only the conditional store combines
    // their fault boundary. The monitor protocol must be explicit.
    for (unsigned size : {2u, 3u})
      for (bool load : {false, true})
        for (bool ordered : {false, true})
          for (unsigned second : {2u, 31u}) {
            const auto word = (size << 30) | 0x08200020u | (second << 10) |
                              (load ? 0x005f0000u : 4u << 16) | (ordered ? 0x8000u : 0u);
            const auto op = decode(word);
            CHECK(arm64::MatchesStateStep(word, op) && OpenMemoryOrder::Supports(op));
            for (unsigned bit = 0; bit < 32; ++bit)
              CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), op));
            const auto bits = 8u << size;
            const ir::TransferProtocol protocol{op.memory.order, true, false, true};
            CHECK(native::VerifyMemoryRequest(op, load, load ? 1 : 2, load ? bits / 4 : bits / 8,
                                              protocol) == MemoryWitness::kMismatch);
            auto emit = [&](bool wrong_site, bool reverse, bool omit_pair) {
              OpenMemoryOrder witness(op);
              witness.Site(8, (load != wrong_site) ? 2 : 1);
              if (!load) {
                witness.StoreInput(reverse ? second : 0);
                witness.StoreInput(reverse ? 0 : second);
              }
              auto request = protocol;
              request.exclusive_pair = !omit_pair;
              witness.Issue(load, bits, true, request);
              if (load) {
                witness.Publish(reverse ? 1 : 0, 0);
                if (second != 31) witness.Publish(1, second);
              } else {
                CHECK(!witness.Complete(op));
                witness.PublishStatus(4);
              }
              return witness.Ordered();
            };
            CHECK(emit(false, false, false));
            CHECK(!emit(true, false, false));
            CHECK(!emit(false, true, false));
            CHECK(!emit(false, false, true));
          }
    const auto lse = *arm64::SelectDecoder("arm64+lse");
    for (unsigned action = 0; action <= 8; ++action)
      for (unsigned size = 0; size < 4; ++size)
        for (unsigned order = 0; order < 4; ++order)
          for (unsigned reg : {5u, 31u}) {
            const auto word = 0x38200000u | (size << 30) | (order << 22) | (reg << 16) |
                              (action << 12) | (reg << 5) | reg;
            CHECK(std::holds_alternative<native::Failure>(arm64::Baseline(word, 0)));
            auto op = std::get<native::Operation>(lse(word, 0));
            CHECK(arm64::MatchesStateStep(word, op) && OpenMemoryOrder::Supports(op));
            for (unsigned bit = 0; bit < 32; ++bit)
              CHECK(arm64::MatchesStateStep(word ^ (1u << bit), op) == (bit == 23 && reg == 31));
            const auto& m = op.memory;
            OpenMemoryOrder request(op);
            request.IssueAtomic(reg, m.action, reg, m.bits, m.order);
            CHECK(request.Complete(op) == (reg == 31));
            if (reg != 31) request.Publish(0, reg);
            CHECK(request.Ordered());
            request.IssueAtomic(reg, m.action, reg, m.bits, m.order);
            CHECK(!request.Complete(op));
            OpenMemoryOrder split(op), wrong_input(op);
            split.Issue(true, m.bits, false, {m.order, false, true});
            wrong_input.IssueAtomic(reg, m.action, 0, m.bits, m.order);
            if (reg != 31) {
              split.Publish(0, reg);
              wrong_input.Publish(0, reg);
            }
            CHECK(!split.Complete(op) && !wrong_input.Complete(op));
            op.memory.action = native::AtomicAction::kCompareExchange;
            CHECK(!arm64::MatchesStateStep(word, op) && !OpenMemoryOrder::Supports(op));
          }
    for (unsigned size = 0; size < 4; ++size)
      for (unsigned order = 0; order < 4; ++order)
        for (unsigned expected : {0u, 4u, 31u})
          for (unsigned replacement : {4u, 6u, 31u}) {
            const unsigned word = 0x08a07c00u | (size << 30) | ((order & 2) << 21) |
                                  ((order & 1) << 15) | (expected << 16) | (4u << 5) | replacement;
            auto op = std::get<native::Operation>(lse(word, 0));
            CHECK(arm64::MatchesStateStep(word, op));
            for (unsigned bit = 0; bit < 32; ++bit)
              CHECK(arm64::MatchesStateStep(word ^ (1u << bit), op) == (bit == 22 && expected == 31));
            const auto& m = op.memory;
            auto emit = [&](unsigned input, std::optional<unsigned> prior, unsigned output) {
              OpenMemoryOrder request(op);
              request.IssueAtomic(4, m.action, input, m.bits, m.order, prior);
              if (output != 31) request.Publish(0, output);
              return request.Ordered();
            };
            CHECK(emit(replacement, expected, expected));
            CHECK(!emit(replacement, {}, expected));
            CHECK(!emit(replacement, expected ^ 1, expected));
            CHECK(!emit(replacement ^ 1, expected, expected));
            CHECK(!emit(replacement, expected, expected ^ 1));
            op.memory.pair = true;
            CHECK(!arm64::MatchesStateStep(word, op) && !emit(replacement, expected, expected));
          }
    // One 64-bit exclusive store and two 32-bit slots have the same
    // total byte count. Neither can witness the other's protocol.
    const auto conditional = decode(0xc804fc20u);
    const auto pair_store = decode(0x88248820u);
    CHECK(native::VerifyMemoryRequest(conditional, false, 1, 8,
          {native::MemoryOrder::kRelease, true, false, true}) == MemoryWitness::kMismatch);
    CHECK(native::VerifyMemoryRequest(pair_store, false, 1, 8,
          {native::MemoryOrder::kRelease, true}) == MemoryWitness::kMismatch);
    for (unsigned id : {0u, 4u, 31u}) {
      OpenMemoryOrder bad(conditional);
      bad.StoreInput(0);
      bad.Issue(false, 64, false, {native::MemoryOrder::kRelease, true});
      bad.PublishStatus(id);
      if (id == 4) bad.PublishStatus(id);
      CHECK(!bad.Complete(conditional));
    }
    const auto clear = decode(0xd5033f5fu);
    CHECK(arm64::MatchesStateStep(0xd5033f5fu, clear));
    CHECK(!arm64::MatchesStateStep(0xd503305fu, clear));
    OpenMemoryOrder good(pair);
    good.Issue(true, 64, true);
    good.Publish(0, 29);
    CHECK(!good.Complete(pair));
    good.Publish(1, 30);
    CHECK(!good.Complete(pair));
    CHECK(!good.Ordered());
    good.Writeback(31);
    CHECK(good.Complete(pair) && good.Ordered());
    const auto other = pair;
    CHECK(!good.Complete(other));
    good.Writeback(31);
    CHECK(!good.Complete(pair) && !good.Ordered());
    for (unsigned mutation = 0; mutation < 6; ++mutation) {
      OpenMemoryOrder bad(pair);
      if (mutation == 0) bad.Publish(0, 29);
      bad.Issue(true, mutation == 1 ? 32 : 64, mutation != 2);
      if (mutation == 3) bad.Issue(true, 64, true);
      bad.Publish(0, 29);
      if (mutation == 4) bad.Writeback(31);
      bad.Publish(mutation == 5 ? 0 : 1, 30);
      if (mutation != 4) bad.Writeback(31);
      CHECK(!bad.Complete(pair) && !bad.Ordered());
    }
    const auto save = decode(0xa9bf7bfdu);
    OpenMemoryOrder swapped(save);
    swapped.StoreInput(30);
    swapped.StoreInput(29);
    swapped.Issue(false, 64, true);
    swapped.Writeback(31);
    CHECK(!swapped.Complete(save));
    const auto discard = decode(0xf940007fu);
    OpenMemoryOrder zero(discard);
    zero.Issue(true, 64, false);
    CHECK(zero.Complete(discard));
    const auto vector = decode(0x3dc003ffu);
    OpenMemoryOrder last(vector);
    last.Issue(true, 128, false);
    CHECK(!last.Complete(vector));
    last.Publish(0, 31);
    CHECK(last.Complete(vector));
    auto indexed = decode(0xb8a47860u);
    indexed.subtract_offset = true;
    CHECK(!arm64::MatchesStateStep(0xb8a47860u, indexed));
  }
  {
    // A request must match the actual SVC word, immediate and successor.
    // Neither a service nor a BLR can stand in for a BR to the same register.
    const std::uint8_t branch[]{0xe0, 0x00, 0x1f, 0xd6};
    const std::uint8_t invoke[]{0xe0, 0x00, 0x3f, 0xd6};
    std::array<native::Point, 1> graph;
    auto& op = graph[0].operation.emplace(Op::kRegionExit);
    op.register_target = true;
    op.left = 7;
    CHECK(!arm64::OpenStateChecks(invoke, graph, 0).RegisterExit(0));
    arm64::OpenStateChecks proof(branch, graph, 0x1000);
    op.left = 8;
    CHECK(!proof.RegisterExit(0));
    op.left = 7;
    CHECK(!proof.Supervisor(0));
    CHECK(proof.RegisterExit(0) == 0x1000 && !proof.RegisterExit(0));
    const auto paths = std::move(proof).Finish();
    CHECK(paths.register_exits == 1 && !paths.requests && !paths.tails && !paths.supervisor_sites);
    CHECK(!paths.CoversLeaf());
  }
  {
    // Only the final word can be projected as an out-of-extent handoff.
    const std::uint8_t code[]{0x21, 0, 0, 0xd4, 0xe1, 0xff, 0x1f, 0xd4};
    std::array<native::Point, 2> graph;
    graph[0].operation = std::get<native::Operation>(arm64::Baseline(0xd4000021, 0));
    graph[1].operation = std::get<native::Operation>(arm64::Baseline(0xd41fffe1, 4));
    arm64::OpenStateChecks proof(code, graph, 0);
    graph[0].operation->value = 2;
    CHECK(!proof.Supervisor(0));
    graph[0].operation->value = 1;
    graph[0].operation->op = Op::kRegionExit;
    CHECK(!proof.Supervisor(0));
    graph[0].operation->op = Op::kSupervisorCall;
    const auto first_service = proof.Supervisor(0);
    CHECK(first_service && first_service->pc == 0 && first_service->immediate == 1 &&
          first_service->local_successor && !proof.Supervisor(0));
    CHECK(!proof.Supervisor(1));
    graph[1].operation->op = Op::kRegionExit;
    const auto final_service = proof.Supervisor(1);
    CHECK(final_service && final_service->pc == 4 && final_service->immediate == 65535 &&
          !final_service->local_successor);
    const auto paths = std::move(proof).Finish();
    CHECK(paths.matched == 2 && paths.reachable == 2 && !paths.unresolved_local_exits);
    CHECK(paths.terminal_supervisor && !paths.returns && !paths.requests &&
          paths.supervisor_sites == 2 && paths.CoversLeaf() && !paths.interaction_closed);
    artifact::RedirectComposition composition;
    artifact::RecoveryEvidence::OpenRelation adapter;
    adapter.dispatch = adapter.modular = true;
    adapter.resume = artifact::OpenResumeProof::kTailOnly;
    CHECK(composition.Include(adapter, 1));
    composition.IncludeTailLeaf({"body", true, paths});
    CHECK(composition.CoversTails() && composition.SupervisorSites() == 2);
    composition.IncludeTailLeaf({"body", false, paths});
    CHECK(!composition.CoversTails() && composition.CoversRedirects());
    arm64::OpenStateChecks missing(code, graph, 0);
    CHECK(missing.Supervisor(1).has_value());
    const auto partial = std::move(missing).Finish();
    CHECK(!partial.terminal_supervisor && !partial.CoversLeaf());
    // The taken edge reaches the service before the other predecessor
    // withdraws its proof. An unverified region boundary is not a service.
    std::array<native::Point, 3> fork;
    fork[0].operation = std::get<native::Operation>(arm64::Baseline(0xb4000040, 0));
    fork[0].target = 2;
    fork[1].operation = std::get<native::Operation>(arm64::Baseline(0xd2800021, 4));
    fork[2].operation = graph[1].operation;
    const std::uint8_t image[]{0x40, 0, 0, 0xb4, 0x21, 0, 0x80, 0xd2, 0xe1, 0xff, 0x1f, 0xd4};
    const auto handoff = [&](bool valid, bool checked) {
      arm64::OpenStateChecks checks(image, fork, 0);
      checks.Record(0);
      if (valid) checks.Record(1);
      if (checked) CHECK(checks.Supervisor(2).has_value());
      const auto settled = std::move(checks).Finish();
      CHECK(settled.supervisor_sites == unsigned(valid && checked));
      return settled.terminal_supervisor && settled.CoversLeaf();
    };
    CHECK(handoff(true, true));
    CHECK(!handoff(false, true));
    CHECK(!handoff(true, false));
    arm64::OpenStateChecks overflow(code, graph, UINT64_MAX - 3);
    CHECK(!overflow.Supervisor(0));
  }
  {
    // Run the same closure on a diamond and a loop. Omitting a transfer
    // from either predecessor must revoke a provisional join, even if its
    // downstream request has already been visited.
    const auto solve = [](std::initializer_list<std::uint32_t> words, std::size_t missing,
                          bool wrong_target = false, bool check_vectors = false) {
      std::vector<std::uint8_t> bytes;
      std::vector<native::Point> points(words.size());
      std::size_t site = 0;
      const auto decode = *arm64::SelectDecoder("arm64+pauth+lse+bti+sve+clrbhb");
      for (auto word : words) {
        auto& point = points[site];
        point.operation = std::get<native::Operation>(decode(word, site * 4));
        if (native::Branch(point.operation->op))
          point.target = site + point.operation->displacement / 4 + wrong_target;
        for (unsigned n = 0; n < 4; ++n) bytes.push_back(std::uint8_t(word >> (8 * n)));
        ++site;
      }
      arm64::OpenStateChecks checks(bytes, points, 0);
      for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& op = *points[i].operation;
        if (i == missing) continue;
        if (op.op == Op::kCall) {
          CHECK(checks.Request(i, {4 * i, false, op.left}, EmitRegisterCall));
        } else if (op.AccessesMemory()) {
          arm64::OpenMemoryOrder memory(op);
          memory.Site(4 * i, op.TransferSequence().count);
          if (op.op == Op::kAtomic) {
            memory.IssueAtomic(op.left, op.memory.action, op.right, op.memory.bits, op.memory.order);
          } else {
            if (op.WritesMemory()) {
              memory.StoreInput(op.dst);
              if (op.memory.pair) memory.StoreInput(op.memory.second);
            }
            memory.Issue(op.ReadsMemory(), op.memory.bits, op.memory.pair);
          }
          if (op.ReadsMemory()) {
            memory.Publish(0, op.dst);
            if (op.memory.pair) memory.Publish(1, op.memory.second);
          }
          if (op.memory.Writeback()) memory.Writeback(op.left);
          checks.Record(i, &memory);
        } else if (op.op == Op::kBranchTargetIdentification) {
          CHECK(checks.Landing(i) == 4 * i);
        } else if (op.ScalarScalableCount()) {
          const auto count = checks.ScalableCount(i);
          CHECK(count && count->pc == 4 * i && !checks.ScalableCount(i));
        } else if (op.Waits()) {
          const auto wait = checks.Wait(i);
          CHECK(wait && wait->pc == 4 * i && !checks.Wait(i));
        } else if (op.op == Op::kSystemRead || op.op == Op::kSystemWrite || op.SingleSystemInstruction()) {
          const auto event = checks.SystemRegisterAccess(i);
          CHECK(event && event->pc == 4 * i);
        } else if (op.op == Op::kPointerTransform) {
          auto event = checks.Pointer(i);
          CHECK(event && event->pc == 4 * i && !checks.Pointer(i));
        } else if (check_vectors && arm64::OpenStateChecks::NeedsVectorAccess(op)) {
          checks.Record(i, nullptr, 4 * i);
        } else checks.Record(i);
      }
      return std::move(checks).Finish();
    };
    const auto diamond = {0xb4000060u, 0xd2800021u, 0x14000002u, 0xd2800041u,
                          0xd63f0060u, 0xd65f03c0u};
    const auto joined = solve(diamond, SIZE_MAX);
    const auto signed_reads = solve({0x69400460u, 0xd63f0060u, 0x39c01060u, 0xd65f03c0u}, SIZE_MAX);
    CHECK(signed_reads.Covers(1) && signed_reads.memory_steps == 3);
    CHECK(joined.reachable == 6 && joined.matched == 6 && joined.requests == 1);
    CHECK(solve(diamond, 1).requests == 0);
    CHECK(solve(diamond, 3).requests == 0);
    CHECK(solve(diamond, SIZE_MAX, true).reachable == 0);
    CHECK(!solve(diamond, 0).Covers(1));
    CHECK(!solve(diamond, 5).Covers(1));
    const auto loop = {0xd2800021u, 0xd63f0060u, 0x91000421u, 0xb5ffffc2u, 0xd65f03c0u};
    CHECK(solve(loop, SIZE_MAX).requests == 1);
    const auto lost = solve(loop, 2);
    CHECK(lost.reachable == 5 && lost.matched == 1 && lost.requests == 0);
    const auto updates = {0xd2800021u, 0xf8e20021u, 0xd63f0060u, 0x91000421u,
                          0xb5ffffa2u, 0xd65f03c0u};
    const auto committed = solve(updates, SIZE_MAX);
    CHECK(committed.Covers(1) && committed.interaction_closed && committed.atomic_updates == 1 &&
          committed.memory_steps == 1 && committed.ordered_fault_steps == 1 &&
          committed.ordered_accesses == 1 && !committed.store_prefixes);
    const auto invalidated = solve(updates, 3);
    CHECK(!invalidated.atomic_updates && !invalidated.ordered_accesses && !invalidated.memory_steps &&
          !invalidated.requests && !invalidated.interaction_closed);
    const auto scratch_loop = {0xd2800021u, 0xd503219fu, 0xd63f0220u, 0x91000421u,
                               0xb5ffffa2u, 0xd65f03c0u};
    const auto witnessed = solve(scratch_loop, SIZE_MAX);
    CHECK(witnessed.Covers(1) && witnessed.pointer_operations == 1 && witnessed.interaction_closed);
    const auto withdrawn = solve(scratch_loop, 3);
    CHECK(withdrawn.matched == 1 && !withdrawn.requests && !withdrawn.pointer_operations &&
          !withdrawn.interaction_closed);
    // Losing the backedge also revokes the pair load and the exit.
    const auto reload = {0xd2800021u, 0xd63f0060u, 0xa8c17bfdu, 0x8b0000c6u,
                         0xb5ffffa2u, 0xd65f03c0u};
    const auto complete = solve(reload, SIZE_MAX);
    CHECK(complete.Covers(1) && complete.memory_steps == 2 && complete.returns == 1);
    CHECK(complete.ordered_fault_steps == 2 && !complete.unresolved_local_exits);
    const auto revoked = solve(reload, 3);
    CHECK(!revoked.Covers(1) && !revoked.memory_steps && !revoked.requests && !revoked.returns);
    CHECK(!revoked.interaction_closed && complete.interaction_closed);
    // The local graph and instruction count are insufficient. A tail
    // witness cannot justify a resuming edge at the same position.
    std::array<native::Point, 2> edges{};
    edges[0].operation.emplace(Op::kCall, 64);
    edges[1].operation.emplace(Op::kReturn, 64);
    using Step = native::OpenStep;
    for (auto event : {Step::Boundary::kLocal, Step::Boundary::kTail, Step::Boundary::kInvoke}) {
      std::array<Step, 2> marks{};
      marks[0].state = Step::kMatched;
      marks[0].boundary = event;
      const auto paired = native::VerifyOpenPaths(edges, marks, [](auto, const auto&) { return true; });
      CHECK(paired.interaction_closed == (event == Step::Boundary::kInvoke));
    }
    std::array<native::Point, 3> sparse{};
    sparse[0].operation.emplace(Op::kBranch);
    sparse[0].original_word = 0;
    sparse[0].target = 2;
    sparse[2].operation.emplace(Op::kRegionExit);
    sparse[2].original_word = 42;
    for (auto event : {Step::Boundary::kTerminal, Step::Boundary::kEnvironment}) {
      std::array<Step, 3> marks{};
      marks[2].state = Step::kMatched;
      marks[2].boundary = event;
      const auto cut = native::VerifyOpenPaths(sparse, marks, [](auto, const auto&) { return true; },
                                               false, 2, 43);
      CHECK(cut.CoversStoppedPrefix() == (event == Step::Boundary::kTerminal));
      CHECK(!cut.supervisor_sites && !cut.CoversLoadedLeaf());
    }
    for (auto op : {Op::kSupervisorCall, Op::kHypervisorCall, Op::kMonitorCall, Op::kDebugHalt,
                    Op::kSystemRead, Op::kSystemWrite, Op::kSystemReadPair, Op::kSystemInstruction,
                    Op::kSystemInstructionResult, Op::kSystemInstructionPair}) {
      const native::Operation request{op, 32};
      Step witness{};
      CHECK(!witness.MatchesBoundary(request));
      witness.boundary = Step::Boundary::kEnvironment;
      CHECK(witness.MatchesBoundary(request) ==
            (op == Op::kSupervisorCall || op == Op::kSystemRead || op == Op::kSystemWrite));
      CHECK(witness.MatchesBoundary(native::Operation{op, 64}) ==
            (op == Op::kSupervisorCall || op == Op::kSystemRead || op == Op::kSystemWrite ||
             op == Op::kSystemInstruction || op == Op::kSystemInstructionResult));
    }
    const auto system_loop = {0xd2800021u, 0xd63f0060u, 0xd53bd041u, 0xd51bd05fu,
                              0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    const auto system = solve(system_loop, SIZE_MAX);
    CHECK(system.Covers(1) && system.system_register_sites == 2 &&
          !system.unresolved_local_exits && !system.supervisor_sites && system.interaction_closed);
    const auto lost_system = solve(system_loop, 4);
    CHECK(!lost_system.system_register_sites && !lost_system.requests && !lost_system.interaction_closed);
    const auto maintenance_loop = {0xd2800021u, 0xd63f0060u, 0xd50b7521u, 0xd5298302u,
                                   0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    const auto maintenance = solve(maintenance_loop, SIZE_MAX);
    CHECK(maintenance.Covers(1) && maintenance.system_instruction_sites == 2 &&
          !maintenance.system_register_sites && !maintenance.supervisor_sites && maintenance.interaction_closed);
    const auto lost_maintenance = solve(maintenance_loop, 4);
    CHECK(!lost_maintenance.system_instruction_sites && !lost_maintenance.requests &&
          !lost_maintenance.interaction_closed);
    CHECK(!revoked.ordered_fault_steps && !revoked.store_prefixes);
    const auto save_loop = {0xd2800021u, 0xd63f0060u, 0xa9bf7bfdu, 0x8b0000c6u,
                            0xb5ffffa2u, 0xd65f03c0u};
    const auto saved = solve(save_loop, SIZE_MAX);
    CHECK(saved.Covers(1) && saved.ordered_fault_steps == 2 && saved.store_prefixes == 1);
    const auto lost_store = solve(save_loop, 3);
    CHECK(!lost_store.Covers(1) && !lost_store.ordered_fault_steps && !lost_store.store_prefixes);
    // A matched vector move proves its normal result, not the absence of
    // other exits in an unspecified execution environment.
    const auto vector_move = solve({0x1e204020u, 0xd63f0060u, 0xd65f03c0u}, SIZE_MAX);
    CHECK(vector_move.Covers(1) && vector_move.unresolved_local_exits == 1);
    const auto checked_move = solve({0x1e204020u, 0xd63f0060u, 0xd65f03c0u}, SIZE_MAX, false, true);
    CHECK(checked_move.Covers(1) && checked_move.vector_access_sites == 1 && !checked_move.unresolved_local_exits);
    const auto guarded_loop = {0xd2800021u, 0xd63f0060u, 0x1e204020u, 0x8b0000c6u,
                               0xb5ffffa2u, 0xd65f03c0u};
    CHECK(solve(guarded_loop, SIZE_MAX, false, true).vector_access_sites == 1);
    CHECK(!solve(guarded_loop, 3, false, true).vector_access_sites);
    const auto hints = {0xd2800021u, 0xf9800c20u, 0x0ea16400u, 0xd63f0060u,
                        0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    const auto active = solve(hints, SIZE_MAX, false, true);
    CHECK(active.Covers(1) && active.prefetch_sites == 1 && !active.memory_steps &&
          active.vector_access_sites == 1 && !active.ordered_fault_steps);
    CHECK(!solve(hints, SIZE_MAX).Covers(1));
    const auto lost_hints = solve(hints, 4, false, true);
    CHECK(!lost_hints.prefetch_sites && !lost_hints.vector_access_sites && !lost_hints.requests);
    const auto barrier_loop = {0xd2800021u, 0xd63f0060u, 0xd50339bfu, 0x8b0000c6u,
                               0xb5ffffa2u, 0xd65f03c0u};
    CHECK(solve(barrier_loop, SIZE_MAX).data_barriers == 1);
    CHECK(!solve(barrier_loop, 3).data_barriers);
    const auto event_loop = {0xd2800021u, 0xd63f0060u, 0xd50320bfu, 0xd5033fdfu,
                             0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    const auto events = solve(event_loop, SIZE_MAX);
    CHECK(events.Covers(1) && events.execution_hints == 1 && events.other_barriers == 1 &&
          !events.data_barriers && !events.memory_steps);
    const auto lost_events = solve(event_loop, 4);
    CHECK(!lost_events.execution_hints && !lost_events.other_barriers && !lost_events.requests);
    const auto hint_loop = {0xd2800021u, 0xd63f0060u, 0xd50322dfu, 0x8b0000c6u,
                            0xb5ffffa2u, 0xd65f03c0u};
    const auto hint_paths = solve(hint_loop, SIZE_MAX);
    CHECK(hint_paths.Covers(1) && hint_paths.system_hints == 1 && !hint_paths.execution_hints);
    CHECK(!solve(hint_loop, 3).system_hints);
    const auto wait_loop = {0xd2800021u, 0xd63f0060u, 0xd50320bfu, 0xd503205fu,
                            0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    const auto waiting = solve(wait_loop, SIZE_MAX);
    CHECK(waiting.Covers(1) && waiting.execution_hints == 1 && waiting.wait_sites == 1 &&
          waiting.interaction_closed && !waiting.supervisor_sites && !waiting.unresolved_local_exits);
    const auto lost_wait = solve(wait_loop, 4);
    CHECK(!lost_wait.wait_sites && !lost_wait.execution_hints && !lost_wait.interaction_closed);
    const auto count_loop = {0xd2800021u, 0xd63f0060u, 0x04bf501fu, 0x04e0e3e2u,
                             0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    const auto counted = solve(count_loop, SIZE_MAX);
    CHECK(counted.Covers(1) && counted.scalable_count_sites == 2 && counted.interaction_closed &&
          !counted.supervisor_sites && !counted.vector_access_sites && !counted.unresolved_local_exits);
    const auto lost_count = solve(count_loop, 4);
    CHECK(!lost_count.scalable_count_sites && !lost_count.requests && !lost_count.interaction_closed);
    const auto float_loop = {0xd2800021u, 0xd63f0060u, 0x1e211802u, 0x8b0000c6u,
                             0xb5ffffa2u, 0xd65f03c0u};
    CHECK(!solve(float_loop, SIZE_MAX).Covers(1));
    const auto float_path = solve(float_loop, SIZE_MAX, false, true);
    CHECK(float_path.Covers(1) && float_path.floating_sites == 1 &&
          float_path.vector_access_sites == 1);
    const auto float_lost = solve(float_loop, 3, false, true);
    CHECK(!float_lost.floating_sites && !float_lost.vector_access_sites && !float_lost.requests);
    const auto fused_loop = {0xd2800021u, 0xd63f0060u, 0x1f020c20u, 0x4fa21820u,
                             0x8b0000c6u, 0xb5ffff82u, 0xd65f03c0u};
    CHECK(!solve(fused_loop, SIZE_MAX).Covers(1));
    const auto fused_path = solve(fused_loop, SIZE_MAX, false, true);
    CHECK(fused_path.Covers(1) && fused_path.floating_sites == 2 &&
          fused_path.packed_floating_sites == 1 && fused_path.vector_access_sites == 2);
    const auto fused_lost = solve(fused_loop, 4, false, true);
    CHECK(!fused_lost.floating_sites && !fused_lost.vector_access_sites && !fused_lost.requests);
    const auto packed_loop = {0xd2800021u, 0xd63f0060u, 0x4f819000u, 0x8b0000c6u,
                              0xb5ffffa2u, 0xd65f03c0u};
    CHECK(!solve(packed_loop, SIZE_MAX).Covers(1));
    const auto packed_path = solve(packed_loop, SIZE_MAX, false, true);
    CHECK(packed_path.Covers(1) && packed_path.packed_floating_sites == 1 &&
          packed_path.floating_sites == 1 && !float_path.packed_floating_sites);
    const auto packed_lost = solve(packed_loop, 3, false, true);
    CHECK(!packed_lost.packed_floating_sites && !packed_lost.floating_sites && !packed_lost.requests);
    const auto landing_loop = {0xd2800021u, 0xd63f0060u, 0xd503245fu, 0x8b0000c6u,
                               0xb5ffffa2u, 0xd65f03c0u};
    CHECK(solve(landing_loop, SIZE_MAX).landing_checks == 1);
    const auto revoked_landing = solve(landing_loop, 3);
    CHECK(!revoked_landing.landing_checks && !revoked_landing.requests &&
          !revoked_landing.returns && revoked_landing.matched == 1);
    artifact::RecoveryEvidence result;
    auto& proof = result.verification;
    auto& summary = result.summary;
    summary.decoded = true;
    summary.calls.push_back({4, false, 3});
    using Binding = artifact::OpenImageBinding;
    const Binding fixed{0x1000, (complete.reachable + 1) * 4, 4, Binding::Model::kFixed};
    proof.open_binding = fixed;
    proof.open_control_verified = proof.open_requests_verified = proof.open_completions_verified = true;
    proof.open_paths = complete;
    const auto relation = [&] { return result.VisitCalls([](const auto&) {}); };
    CHECK(!relation().normal);
    result.open_body = "adapter";
    CHECK(relation().normal && !proof.closed);
    CHECK(relation().terminal_faults && relation().ordered_memory);
    CHECK(relation().resume != artifact::OpenResumeProof::kExplicitDestination);
    using Resume = artifact::OpenResumeProof;
    proof.open_resume = Resume::kExplicitDestination;
    CHECK(relation().resume == Resume::kExplicitDestination && !proof.closed);
    proof.open_paths.tails = proof.open_paths.requests;
    CHECK(relation().resume != artifact::OpenResumeProof::kExplicitDestination);
    proof.open_paths = complete;
    CHECK(!relation().dispatch);
    proof.unique_open_entry = true;
    CHECK(relation().dispatch);
    CHECK(relation().CanChain() && relation().modular && !proof.closed);
    summary.open_control = summary.reading_omits_handlers = summary.reading_control_available = true;
    CHECK(!relation().unwind_prefix && !relation().modular);
    proof.open_unwind_prefix = true;
    CHECK(!relation().unwind_prefix);  // Conflicting completion scopes.
    proof.open_completions_verified = false;
    CHECK(relation().unwind_prefix && !relation().normal && !relation().terminal_faults &&
          !relation().modular && !relation().dispatch && !relation().CanChain());
    proof.unique_open_entry = false;
    CHECK(!relation().unwind_prefix);
    proof.unique_open_entry = true;
    proof.open_paths.ordered_fault_steps = 0;
    CHECK(!relation().unwind_prefix);
    proof.open_paths = complete;
    proof.open_resume = Resume::kUnverified;
    CHECK(!relation().unwind_prefix);
    proof.open_resume = Resume::kExplicitDestination;
    proof.open_unwind_prefix = false;
    proof.open_completions_verified = true;
    summary.open_control = summary.reading_omits_handlers = summary.reading_control_available = false;
    summary.open_control = summary.reading_environment_boundary = summary.reading_control_available = true;
    CHECK(!relation().normal);
    ++proof.open_paths.reachable;
    ++proof.open_paths.matched;
    proof.open_paths.supervisor_sites = 1;
    CHECK(relation().modular && !relation().CanChain() && !relation().dispatch && !proof.closed);
    summary.reading_omits_handlers = true;
    CHECK(!relation().normal);
    summary.reading_omits_handlers = false;
    proof.open_paths.supervisor_sites = proof.open_paths.matched;
    CHECK(!relation().normal);
    summary.open_control = summary.reading_environment_boundary = summary.reading_control_available = false;
    proof.open_paths = complete;
    proof.open_paths.interaction_closed = false;
    CHECK(!relation().modular && relation().CanChain());
    const auto unproved = relation();
    proof.open_paths = complete;
    for (bool missing_first : {false, true}) {
      artifact::RedirectComposition composition;
      CHECK(!composition.CoversRedirects() && !composition.Include({}, 1));
      CHECK(composition.Include(missing_first ? unproved : relation(), 1));
      CHECK(composition.CoversRedirects() == !missing_first);
      CHECK(composition.Include(missing_first ? relation() : unproved, 1));
      CHECK(composition.Chainable() && !composition.CoversRedirects() && composition.Entries() == 2);
    }
    proof.open_paths = complete;
    summary.calls.front().image_relative = true;
    CHECK(!relation().normal && !relation().CanChain());
    proof.open_image_relative = true;
    CHECK(relation().normal && !relation().dispatch && !relation().CanChain() && !relation().modular);
    proof.open_binding = Binding{0x1000, complete.reachable * 4, 4};
    const auto instance = relation();
    CHECK(instance.modular && !instance.dispatch && !instance.CanChain() && !proof.closed);
    CHECK(instance.maximum_bias == UINT64_MAX - 0x1000 - complete.reachable * 4);
    summary.open_control = summary.reading_environment_boundary = summary.reading_control_available = true;
    ++proof.open_paths.reachable;
    ++proof.open_paths.matched;
    proof.open_paths.supervisor_sites = 1;
    const auto extent = proof.open_paths.reachable * 4;
    proof.open_binding = Binding{0x1000, extent, 4};
    CHECK(relation().modular && !relation().dispatch && !relation().CanChain());
    CHECK(relation().maximum_bias == UINT64_MAX - 0x1000 - extent);
    proof.open_binding->bytes -= 4;
    CHECK(!relation().normal && !relation().modular);
    proof.open_binding.reset();
    CHECK(!relation().normal && !relation().modular);
    summary.open_control = summary.reading_environment_boundary = summary.reading_control_available = false;
    proof.open_paths = complete;
    proof.open_binding = Binding{0x1000, complete.reachable * 4, 4};
    proof.unique_open_entry = false;
    CHECK(!relation().modular && !relation().maximum_bias);
    proof.unique_open_entry = true;
    proof.open_paths.interaction_closed = false;
    CHECK(!relation().modular);
    proof.open_paths = complete;
    proof.open_resume = Resume::kTailOnly;
    CHECK(!relation().modular);
    proof.open_resume = Resume::kExplicitDestination;
    for (const auto& invalid : {Binding{1, 12, 4}, Binding{0, 12, 0}, Binding{0, 12, 3},
                                Binding{0, 10, 4}, Binding{0, 8, 4}, Binding{0, 12, 4}, Binding{UINT64_MAX - 7, 12, 4}}) {
      proof.open_binding = invalid;
      CHECK(!relation().modular && !relation().maximum_bias);
    }
    proof.open_binding = Binding{0x1000, complete.reachable * 4, 4};
    auto& event = summary.calls.front();
    event.offset = 2;
    CHECK(!relation().modular);
    event.offset = 4;
    event.address = artifact::VirtualAddress{0x9000};
    CHECK(relation().maximum_bias == instance.maximum_bias);  // register hint
    event.target_register.reset();
    CHECK(relation().maximum_bias == UINT64_MAX - 0x9000);
    event.address = artifact::VirtualAddress{0x9001};
    CHECK(!relation().modular);
    event.address.reset();
    CHECK(!relation().modular);
    event.target_register = 3;
    proof.open_binding.reset();
    summary.calls.front().image_relative = false;
    CHECK(!relation().normal);
    proof.open_image_relative = false;
    CHECK(!relation().modular && !relation().CanChain());
    proof.open_binding = fixed;
    CHECK(relation().modular && relation().CanChain() && !relation().maximum_bias);
    for (auto offset : {2u, 24u, 28u}) {
      summary.calls.front().offset = offset;
      CHECK(!relation().normal && !relation().CanChain());
    }
    summary.calls.front().offset = 4;
    // The same request count does not prove the same transfer protocol.
    summary.calls.front().tail = true;
    CHECK(!relation().normal && !relation().dispatch && !relation().CanChain());
    summary.calls.front().tail = false;
    summary.calls.push_back({8, true, 4});
    ++proof.open_paths.requests;
    ++proof.open_paths.matched;
    ++proof.open_paths.reachable;
    ++proof.open_paths.tails;
    CHECK(relation().ordinary && relation().CanChain());
    summary.calls.back().offset = 4;
    unsigned observed = 0;
    const auto duplicate = result.VisitCalls([&](const auto&) { ++observed; });
    CHECK(observed == 2 && !duplicate.normal && !duplicate.dispatch && !duplicate.CanChain());
    summary.calls.back().offset = 0;
    CHECK(!relation().normal);
    summary.calls.pop_back();
    proof.open_paths = complete;
    proof.open_resume = Resume::kUnverified;
    CHECK(relation().dispatch && !relation().CanChain());
    proof.open_paths.tails = proof.open_paths.requests;
    CHECK(!relation().CanChain());
    proof.open_resume = Resume::kExplicitDestination;
    CHECK(!relation().CanChain());
    proof.open_resume = Resume::kTailOnly;
    CHECK(!relation().normal && !relation().CanChain());
    summary.calls.front().tail = true;
    CHECK(relation().CanChain());
    proof.open_paths = complete;
    summary.calls.front().tail = false;
    CHECK(!relation().CanChain());
    proof.open_resume = Resume::kExplicitDestination;
    --proof.open_paths.ordered_fault_steps;
    CHECK(relation().resume != artifact::OpenResumeProof::kExplicitDestination);
    CHECK(!relation().dispatch);
    CHECK(relation().normal && !relation().terminal_faults && !relation().ordered_memory);
    proof.open_paths = complete;
    ++proof.open_paths.unresolved_local_exits;
    CHECK(relation().normal && !relation().terminal_faults && relation().ordered_memory);
    proof.open_paths = solve(loop, SIZE_MAX);
    CHECK(relation().normal && relation().terminal_faults && !relation().ordered_memory);
    proof.open_paths = complete;
    summary.open_control = true;
    CHECK(!relation().normal);
    summary.open_control = false;
    proof.open_completions_verified = false;
    CHECK(!relation().terminal_faults);
    CHECK(!relation().normal);
    proof.open_completions_verified = true;
    proof.open_paths = revoked;
    CHECK(!relation().normal && !relation().ordered_memory);
    const auto dead = solve({0x14000002u, 0xd2800021u, 0xd63f0060u, 0xd65f03c0u}, 1);
    CHECK(dead.reachable == 3 && dead.matched == 3 && dead.requests == 1);
    for (auto word : {0x34000040u, 0x37080040u, 0xb6080040u, 0x54000041u}) {
      native::Point point{};
      point.operation = std::get<native::Operation>(arm64::Baseline(word, 0));
      point.target = 2;
      CHECK(arm64::MatchesControlStep(word, 0, point));
      CHECK(!arm64::MatchesControlStep(word ^ 1, 0, point));
      CHECK(!arm64::MatchesControlStep(word ^ (1u << 24), 0, point));
    }
    for (auto word : {0xf100041fu, 0xeb02001fu}) {
      const auto cmp = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(arm64::MatchesStateStep(word, cmp));
      CHECK(!arm64::MatchesStateStep(word ^ (1u << 29), cmp));
    }
  }
  {
    // Compare actual instruction words with the state operation at the
    // emission boundary, including both stack addressing directions.
    using arm64::MatchesStateStep;
    for (auto word : {0xa9bf7bfdu, 0xa8c17bfdu, 0xd10043ffu, 0x910003fdu,
                      0xf90007e0u, 0xf94007e0u, 0xaa1e03e5u, 0x52800006u,
                      0x8b0000c6u, 0xd1000484u, 0xd65f03c0u}) {
      auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(MatchesStateStep(word, op));
      CHECK(!MatchesStateStep(word ^ 1, op));
      if (op.AccessesMemory()) {
        op.memory.stack = false;
        CHECK(!MatchesStateStep(word, op));
        op.memory.stack = true;
        op.displacement += 8;
        CHECK(!MatchesStateStep(word, op));
      }
    }
    auto save = std::get<native::Operation>(arm64::Baseline(0xa9bf7bfdu, 0));
    for (auto word : {0x3dc003e0u, 0x3c804260u, 0xfc190fe8u, 0x6d0127e8u, 0xad401fe6u}) {
      auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(MatchesStateStep(word, op));
      CHECK(!MatchesStateStep(word ^ (1u << 26), op));
      CHECK(!MatchesStateStep(word ^ (1u << 22), op));
      op.data_view = native::RegisterView::kVectorHigh;
      CHECK(!MatchesStateStep(word, op));
    }
    CHECK(MatchesStateStep(0x2a1f03f6u,
          std::get<native::Operation>(arm64::Baseline(0x2a1f03f6u, 0))));
    save.memory.mode = native::AddressMode::kPostIndex;
    CHECK(!MatchesStateStep(0xa9bf7bfdu, save));
    save.memory.mode = native::AddressMode::kPreIndex;
    save.memory.second = 28;
    CHECK(!MatchesStateStep(0xa9bf7bfdu, save));
    const std::array<std::uint8_t, 12> code{0xfd, 0x7b, 0xbf, 0xa9, 0, 0, 0, 0,
                                            0xc0, 0x03, 0x5f, 0xd6};
    std::array<native::Point, 3> points{};
    points[0].operation = std::get<native::Operation>(arm64::Baseline(0xa9bf7bfdu, 0));
    points[2].operation = std::get<native::Operation>(arm64::Baseline(0xd65f03c0u, 8));
    arm64::OpenStateChecks prefix(code, points, 0x4000);
    arm64::OpenStateChecks missing_order(code, points);
    missing_order.Record(0);
    CHECK(!missing_order.Evidence().words);
    arm64::OpenMemoryOrder store(*points[0].operation);
    store.Site(0x4000, 2);
    store.StoreInput(29);
    store.StoreInput(30);
    store.Issue(false, 64, true);
    store.Writeback(31);
    arm64::OpenStateChecks relocated(code, points, 0x4004);
    relocated.Record(0, &store);
    CHECK(!relocated.Evidence().words);
    auto repeated = store;
    repeated.Site(0x4000, 2);
    CHECK(!repeated.At(0x4000));
    arm64::OpenMemoryOrder truncated(*points[0].operation);
    truncated.Site(0x4000, 1);
    CHECK(!truncated.At(0x4000));
    prefix.Record(0, &store);
    prefix.Record(2);
    CHECK(prefix.Evidence().words == 1 && !prefix.Evidence().terminal);
  }
  {
    using enum arm64::RequestStep;
    constexpr arm64::RequestStep reordered[]{kPublishLink, kCapture, kInvokeOnState};
    constexpr arm64::RequestStep repeated[]{kCapture, kPublishLink, kInvokeOnState, kInvokeOnState};
    static_assert(!arm64::ValidRequestOrder(reordered, false));
    static_assert(!arm64::ValidRequestOrder(repeated, false));
    static_assert(!arm64::ValidRequestOrder(arm64::ordinary_request, true));
    static_assert(!arm64::ValidRequestOrder(arm64::tail_request, false));
    constexpr arm64::RequestStep borrowed[]{kTailOnState};
    constexpr arm64::RequestStep clobbered[]{kCapture, kPublishLink, kTailOnState};
    static_assert(!arm64::ValidRequestOrder(borrowed, true));
    static_assert(!arm64::ValidRequestOrder(clobbered, true));
    using R = arm64::ResumeStep;
    constexpr R premature[]{R::kRequest, R::kCaptureDestination, R::kStop,
                            R::kContinueAtLink, R::kRedirect, R::kExit};
    constexpr R twice[]{R::kRequest, R::kStop, R::kCaptureDestination,
                        R::kContinueAtLink, R::kRedirect, R::kRedirect};
    static_assert(!arm64::ValidResumeOrder(premature) && !arm64::ValidResumeOrder(twice));
    static_assert(!arm64::ValidResumeOrder(std::span(arm64::resume_steps).first(5)));
    using Reply = ir::ReplyCase;
    constexpr R request[]{R::kRequest};
    static_assert(arm64::ObserveReply(request, Reply::kThrow)->route == ir::CallRoute::kUnwind);
    static_assert(arm64::ObserveReply(request, Reply::kFault)->route == ir::CallRoute::kFault);
    static_assert(arm64::ObserveReply(request, Reply::kNoReturn) ==
                  ir::ReplyTrace{ir::CallRoute::kStop, false, false, false});
    static_assert(!arm64::ObserveReply(request, Reply::kStopped));
    static_assert(!arm64::ObserveReply(premature, Reply::kStopped));
    static_assert(arm64::ObserveReply(twice, Reply::kAtContinuation)->route == ir::CallRoute::kResume);
    static_assert(!arm64::ObserveReply(twice, Reply::kElsewhere));
    static_assert(arm64::ObserveReply(arm64::resume_steps, Reply::kAtContinuation, false) ==
                  ir::ReplyTrace{ir::CallRoute::kRedirect, true, true, true});
    static_assert(!ir::VerifyCallReplies([](Reply reply) {
      return arm64::ObserveReply(arm64::resume_steps, reply);
    }, false));
    static_assert(arm64::ObserveReply(arm64::resume_steps, Reply::kStopped) ==
                  ir::ReplyTrace{ir::CallRoute::kHostStop, true, false, false});
    static_assert(arm64::ObserveReply(arm64::resume_steps, Reply::kElsewhere) ==
                  ir::ReplyTrace{ir::CallRoute::kRedirect, true, true, true});
    for (auto which : {Reply::kAtContinuation, Reply::kElsewhere, Reply::kStopped,
                       Reply::kThrow, Reply::kFault, Reply::kNoReturn}) {
      for (auto field : {&ir::ReplyTrace::status_read, &ir::ReplyTrace::destination_read,
                         &ir::ReplyTrace::redirected}) {
        CHECK(!ir::VerifyCallReplies([&](Reply kind) {
          auto trace = *arm64::ObserveReply(arm64::resume_steps, kind);
          if (kind == which) trace.*field = !(trace.*field);
          return trace;
        }));
      }
    }
    auto actions = std::to_array(arm64::resume_steps);
    for (auto& step : actions) {
      const auto original = step;
      for (auto replacement : arm64::resume_steps) {
        step = replacement;
        CHECK(arm64::ValidResumeOrder(actions) == (replacement == original));
      }
      step = original;
    }
    do {
      CHECK(arm64::ValidResumeOrder(actions) == std::ranges::equal(actions, arm64::resume_steps));
    } while (std::next_permutation(actions.begin(), actions.end()));
    using enum ir::CallRoute;
    static_assert(!arm64::invoke_exit.Matches(ir::CallTransfer::kTail));
    static_assert(!ir::CallRoutes{kResume, kFault, kUnwind, kStop}.Matches(ir::CallTransfer::kOrdinary));
    static_assert(!ir::CallRoutes{kResume, kUnwind, kFault, kResume}.Matches(ir::CallTransfer::kOrdinary));
    using arm64::VerifyOpenRequest;
    using artifact::VirtualAddress;
    // Same target and register facts must not hide a different source word.
    const std::array<std::uint8_t, 12> code{
        0x00, 0x00, 0x00, 0x94, 0xc0, 0x03, 0x3f, 0xd6, 0xfe, 0xff, 0xff, 0x17};
    native::OpenTransfer event{256, VirtualAddress{256}, 260};
    CHECK(VerifyOpenRequest(code, 256, 0, event));
    CHECK(!VerifyOpenRequest(std::span(code).first(4), 256, 0, event));
    using arm64::ResumeScope;
    CHECK(VerifyOpenRequest(std::span(code).first(4), 256, 0, event, ResumeScope::kRangeEnd));
    CHECK(!VerifyOpenRequest(code, 256, 0, event, ResumeScope::kRangeEnd));
    CHECK(!VerifyOpenRequest(std::span(code).first(4), 256, 0, {256, VirtualAddress{256}, 264},
                             ResumeScope::kRangeEnd));
    event = {260, 30u, 264};
    CHECK(VerifyOpenRequest(code, 256, 4, event));
    event.target = 29u;
    CHECK(!VerifyOpenRequest(code, 256, 4, event));
    auto zero = code;
    zero[4] = 0xe0;
    CHECK(VerifyOpenRequest(zero, 256, 4, {260, 31u, 264}));
    CHECK(!VerifyOpenRequest(zero, 256, 4, {260, 32u, 264}));
    CHECK(!VerifyOpenRequest(zero, 256, 4, {260, VirtualAddress{0}, 264}));
    CHECK(!VerifyOpenRequest(zero, 256, 4, {260, 30u, 264}));
    zero[6] = 0x1f;
    CHECK(!VerifyOpenRequest(zero, 256, 4, {260, 31u, {}}));
    event.target = VirtualAddress{256};
    CHECK(!VerifyOpenRequest(code, 256, 4, event));
    event = {260, 30u, 268};
    CHECK(!VerifyOpenRequest(code, 256, 4, event));
    event = {264, VirtualAddress{256}, {}};
    CHECK(VerifyOpenRequest(code, 256, 8, event));
    event.target = VirtualAddress{256 + (1u << 28)};
    CHECK(!VerifyOpenRequest(code, 256, 8, event));
    event.target = VirtualAddress{257};
    CHECK(!VerifyOpenRequest(code, 256, 8, event));
    event = {264, 30u, {}};
    CHECK(!VerifyOpenRequest(code, 256, 8, event));
    const std::array<std::uint8_t, 12> limits{
        0x00, 0x00, 0x00, 0x16, 0xff, 0xff, 0xff, 0x15, 0xc0, 0x03, 0x1f, 0xd6};
    constexpr std::uint64_t base = 1u << 27;
    CHECK(VerifyOpenRequest(limits, base, 0, {base, VirtualAddress{0}, {}}));
    CHECK(VerifyOpenRequest(limits, base, 4, {base + 4, VirtualAddress{2 * base}, {}}));
    CHECK(VerifyOpenRequest(limits, base, 8, {base + 8, 30u, {}}));
    CHECK(!VerifyOpenRequest(limits, UINT64_MAX - 3, 4, {0, VirtualAddress{base - 4}, {}}));
    CHECK(!VerifyOpenRequest(limits, base, 8, {base + 8, 31u, {}}));
  }
  using native::Transfer;
  using native::VerifyOpenControl;
  using Kind = native::LayoutRange::Kind;
  {
    // MOV X1, #1; BLR X3; MOV X1, #2; RET. The same set of sites
    // cannot witness a different state at the external boundary.
    const std::array<std::uint8_t, 16> bytes{
        0x21, 0, 0x80, 0xd2, 0x60, 0, 0x3f, 0xd6,
        0x41, 0, 0x80, 0xd2, 0xc0, 3, 0x5f, 0xd6};
    std::array<native::Point, 4> points{};
    std::size_t i = 0;
    for (auto word : {0xd2800021u, 0xd63f0060u, 0xd2800041u, 0xd65f03c0u}) {
      points[i].operation = std::get<native::Operation>(arm64::Baseline(word, 4 * i));
      ++i;
    }
    auto replay = [&](std::initializer_list<std::size_t> sequence) {
      arm64::OpenStateChecks checks(bytes, points, 0);
      for (auto site : sequence) {
        if (site == 1) CHECK(checks.Request(site, {4, false, 3}, EmitRegisterCall));
        else checks.Record(site);
      }
      return std::move(checks).Finish().Covers(1);
    };
    for (unsigned option = 0; option < 4; ++option) {
      auto code = bytes;
      auto graph = points;
      graph[0].operation.emplace(native::Op::kBranchTargetIdentification, 64, 31);
      graph[0].operation->value = option;
      const auto word = 0xd503241fu | (option << 6);
      auto bind = [&](unsigned encoding, std::uint64_t base) {
        for (unsigned j = 0; j < 4; ++j) code[j] = encoding >> (j * 8);
        arm64::OpenStateChecks checks(code, graph, base);
        return checks.Landing(0);
      };
      CHECK(bind(word, 256) == 256);
      CHECK(!bind(word, 257));
      for (unsigned bit = 0; bit < 32; ++bit) CHECK(!bind(word ^ (1u << bit), 256));
      CHECK(bind(word, 256) == 256);
      arm64::OpenStateChecks checks(code, graph, 256);
      CHECK(checks.Landing(0) == 256);
      CHECK(!checks.Landing(0));
      CHECK(checks.Request(1, {4, false, 3}, EmitRegisterCall));
      checks.Record(2);
      checks.Record(3);
      const auto paths = std::move(checks).Finish();
      CHECK(paths.Covers(1) && paths.landing_checks == 1 && !paths.unresolved_local_exits);
    }
    for (auto word : {0xffffu, 0xd43fffe0u, 0xd4a00001u, 0xd4a00002u, 0xd4a00003u, 0xd6bf03e0u}) {
      std::array<native::Point, 1> terminal{};
      terminal[0].operation = std::get<native::Operation>(arm64::Baseline(word, 0));
      std::array<std::uint8_t, 4> code{};
      auto bind = [&](unsigned encoding) {
        for (unsigned j = 0; j < 4; ++j) code[j] = encoding >> (j * 8);
        arm64::OpenStateChecks checks(code, terminal, 256);
        auto event = checks.Trap(0);
        if (!event) return false;
        CHECK(event->pc == 256 && event->word == word && !checks.Trap(0));
        CHECK(checks.Evidence().terminal);
        auto paths = std::move(checks).Finish();
        CHECK(paths.terminal_traps == 1 && paths.matched == 1 &&
              !paths.returns && !paths.unresolved_local_exits);
        CHECK(paths.CoversLoadedLeaf() && !paths.CoversLeaf() && !paths.CoversReturningLeaf());
        paths.returns = 1;
        CHECK(!paths.CoversLoadedLeaf());
        paths.returns = 0;
        paths.terminal_traps = 0;
        CHECK(!paths.CoversLoadedLeaf());
        return true;
      };
      CHECK(bind(word));
      for (unsigned bit = 0; bit < 32; ++bit) CHECK(!bind(word ^ (1u << bit)));
    }
    CHECK(replay({0, 1, 2, 3}));
    CHECK(!replay({0, 0, 1, 2, 3}));
    CHECK(!replay({0, 1, 2, 3, 2}));
    CHECK(!replay({0, 2, 1, 3}));
    CHECK(!replay({1, 0, 2, 3}));
    CHECK(!replay({0, 1, 3}));
    CHECK(!replay({0, 1, 2}));
    // The order cursor follows layout ranges, not numerical IDs. CFG
    // legality of the layout itself is independently checked below.
    const native::LayoutRange ranges[]{{Kind::kBlock, 2, 3}, {Kind::kElse},
                                       {Kind::kBlock, 0, 2}, {Kind::kEnd},
                                       {Kind::kBlock, 3, 4}};
    native::OpenEmissionOrder order(points, ranges);
    for (auto site : {2u, 0u, 1u, 3u}) CHECK(order.Consume(site));
    CHECK(order.Finish());
  }
  {
    // BLR X30 must retain the dynamic register even with an exact address
    // in the report. Only the next physical instruction can resume.
    std::array<native::Point, 2> points{};
    points[0].operation.emplace(Op::kCall, 64, 0, 30);
    points[0].operation->register_target = true;
    points[1].operation.emplace(Op::kReturn, 64);
    artifact::ReadingCall call{0, false, 30, artifact::VirtualAddress{512}};
    {
      auto layout = native::PlanControl(points);
      std::array<artifact::ReadingCall, 2> summary{call, {4, false, 30}};
      layout.reading_calls = std::span(summary).first(1);
      const native::StructuredFunction body{points, layout, points.size(), artifact::ByteOrder::kLittle};
      CHECK(std::get<artifact::Failure>(arm64::Render(body)).reason == "inconsistent_reading_call");
      artifact::RecoveryEvidence evidence;
      artifact::Function entries[]{
          {artifact::VirtualAddress{512}, artifact::Evidence::kDefinedFunction, "local", {}, {}}};
      native::ReadingOrigins origins{evidence.reading_inputs, evidence.reading_positions, 256, entries};
      layout.reading_origins = &origins;
      CHECK(std::holds_alternative<artifact::Source>(arm64::Render(body)));
      const auto rejected = [&] {
        CHECK(std::get<artifact::Failure>(arm64::Render(body)).reason == "inconsistent_reading_call");
      };
      summary[0].address.reset();
      summary[0].target_input = 3;
      CHECK(std::get<artifact::Source>(arm64::Render(body)).text.find("callback_from_x3_at_0") !=
            std::string::npos);
      summary[0].target_input = arm64::kRegisters.zero;
      rejected();
      summary[0].target_input = arm64::kRegisters.size;
      summary[0].input_requires_preservation = true;
      rejected();
      summary[0] = call;
      summary[0].image_relative = true;
      rejected();
      summary[0] = call;
      summary[0].function = 0;
      summary[0].symbol = "local";
      CHECK(std::get<artifact::Source>(arm64::Render(body)).text.find("normal_return_of(s.x30,") !=
            std::string::npos);
      entries[0].preemptible = true;
      rejected();
      entries[0].preemptible = false;
      summary[0].symbol = "stale";
      rejected();
      summary[0].symbol = "local";
      summary[0].function = 1;
      rejected();
      summary[0].function = 0;
      points[0].operation->register_target = false;
      points[0].operation->displacement = 256;
      summary[0].target_register.reset();
      CHECK(std::holds_alternative<artifact::Source>(arm64::Render(body)));
      origins.base = 260;
      rejected();
      origins.base = 256;
      entries[0].start = artifact::VirtualAddress{516};
      rejected();
      entries[0].start = artifact::VirtualAddress{512};
      points[1].original_word = 2;
      rejected();
      points[1].original_word = 1;
      points[0].operation->register_target = true;
      points[0].operation->displacement = 0;
      summary[0] = call;
      summary[0].target_register = 29;
      CHECK(std::get<artifact::Failure>(arm64::Render(body)).reason == "inconsistent_reading_call");
      summary[0] = call;
      summary[0].tail = true;
      CHECK(std::get<artifact::Failure>(arm64::Render(body)).reason == "inconsistent_reading_call");
      summary[0] = call;
      layout.reading_calls = summary;
      CHECK(std::get<artifact::Failure>(arm64::Render(body)).reason == "omitted_reading_call");
    }
    const auto bind = [&] (std::uint64_t base = 256) {
      return native::BindOpenTransfer(points, 0, call, base, arm64::kRegisters);
    };
    const auto event = bind();
    CHECK(event && std::get<unsigned>(event->target) == 30 && event->resume == 260);
    {
      const auto original = call;
      call.address.reset();
      call.target_input = 3;
      call.input_requires_preservation = true;
      CHECK(bind() && std::get<unsigned>(bind()->target) == 30);
      call.target_input = UINT8_MAX;
      CHECK(!bind());
      call.target_input = 3;
      call.target_register = arm64::kRegisters.zero;
      points[0].operation->left = arm64::kRegisters.zero;
      CHECK(!bind());
      call.target_input.reset();
      call.input_requires_preservation = false;
      CHECK(bind() && std::get<unsigned>(bind()->target) == arm64::kRegisters.zero);
      call = original;
      points[0].operation->left = *call.target_register;
    }
    call.requires_preservation = true;
    CHECK(bind() && std::get<unsigned>(bind()->target) == 30);
    call.requires_preservation = false;
    call.function = 0;
    call.preemptible = true;
    CHECK(!bind());
    call.function.reset();
    call.preemptible = false;
    const std::array<std::uint8_t, 8> raw{0xc0, 3, 0x3f, 0xd6, 0xc0, 3, 0x5f, 0xd6};
    {
      // Reuse the same output across success, rejection, a revoked suffix,
      // and a new image. No proof may survive from the previous emission.
      using Resume = artifact::OpenResumeProof;
      auto image = raw;
      auto graph = points;
      graph[1].operation = std::get<native::Operation>(arm64::Baseline(0xd65f03c0u, 4));
      native::OpenLowering proof{image};
      std::array<artifact::ReadingCall, 2> sites{call, {4, true, 4}};
      auto render = [&](std::size_t first, std::size_t count) {
        auto nodes = std::span(graph).subspan(first);
        auto layout = native::PlanControl(nodes);
        layout.open_call_base = 256 + first * 4;
        layout.reading_calls = std::span(sites).subspan(first, count);
        return arm64::Render({nodes, layout, nodes.size(), artifact::ByteOrder::kLittle,
                              nullptr, nullptr, &proof});
      };
      CHECK(std::holds_alternative<artifact::Source>(render(0, 1)));
      CHECK(proof.resume == Resume::kExplicitDestination && proof.paths.Covers(1));
      CHECK(std::get<artifact::Failure>(render(0, 2)).reason == "omitted_open_call");
      CHECK(proof.resume == Resume::kUnverified && !proof.requests_verified &&
            !proof.completions_verified && !proof.entry.words && !proof.paths.reachable);
      image[4] = 0xa0;  // RET X29 in the image, RET X30 in the graph.
      CHECK(std::holds_alternative<artifact::Source>(render(0, 1)));
      CHECK(proof.paths.requests == 1 && !proof.paths.Covers(1) &&
            proof.resume == Resume::kUnverified);
      image[4] = 0x80;
      image[5] = 0;
      image[6] = 0x1f;  // BR X4, an indirect tail after BLR X30.
      graph[1].operation.emplace(Op::kTailCall, 64, 0, 4);
      graph[1].operation->register_target = true;
      CHECK(std::holds_alternative<artifact::Source>(render(0, 2)));
      CHECK(proof.resume == Resume::kExplicitDestination && proof.paths.Covers(2) &&
            proof.paths.tails == 1);
      proof.code = std::span(image).subspan(4);
      sites[1].offset = 0;
      graph[1].original_word = 1;  // A stale offset from the enclosing graph.
      CHECK(std::get<artifact::Failure>(render(1, 1)).reason == "missing_reading_call");
      CHECK(proof.resume == Resume::kUnverified);
      graph[1].original_word = 0;
      CHECK(std::holds_alternative<artifact::Source>(render(1, 1)));
      CHECK(proof.resume == Resume::kTailOnly && proof.paths.Covers(1) && proof.paths.tails == 1);
    }
    arm64::OpenStateChecks bypass(raw, points, 256);
    bypass.Record(0);
    CHECK(!bypass.Evidence().words && !std::move(bypass).Finish().requests);
    auto wrong = raw;
    wrong[0] = 0xa0;  // Original BLR X29 conflicts with both graph and reading.
    arm64::OpenStateChecks conflict(wrong, points, 256);
    CHECK(!conflict.Request(0, call, EmitRegisterCall) && !conflict.Evidence().words);
    // The terminal and the local protocol issue the same request. A
    // mismatch in either direction must still invalidate the witness.
    for (auto expected : {artifact::ResumeScope::kLocal, artifact::ResumeScope::kRangeEnd}) {
      for (auto actual : {artifact::ResumeScope::kLocal, artifact::ResumeScope::kRangeEnd}) {
        const native::OpenTransfer event{256, 30u, 260};
        arm64::OpenRequestEmission emission(event, false, expected);
        emission.CaptureRegister(30);
        emission.PublishLink(30, 260, false);
        emission.Transfer(ir::CallTransfer::kOrdinary, 256, false, actual);
        CHECK(emission.Complete() == (expected == actual));
      }
    }
    arm64::OpenStateChecks validated(raw, points, 256);
    CHECK(!validated.Request(0, {0, true, 30}, EmitRegisterCall));
    CHECK(validated.Request(0, call, EmitRegisterCall) && !validated.Request(0, call, EmitRegisterCall));
    for (unsigned mutation = 0; mutation < 10; ++mutation) {
      arm64::OpenStateChecks altered(raw, points, 256);
      CHECK(!altered.Request(0, call, [&](const auto& event, auto& out) {
        if (mutation == 0) return;
        if (mutation == 1) out.PublishLink(30, 260, false);
        if (mutation == 2) out.CaptureAddress(512, false);
        else out.CaptureRegister(mutation == 3 ? 29 : 30);
        if (mutation != 1)
          out.PublishLink(mutation == 4 ? 29 : 30, mutation == 5 ? 264 : 260, false);
        if (mutation == 6) return;
        out.Transfer(mutation == 7 ? ir::CallTransfer::kTail : ir::CallTransfer::kOrdinary,
                     event.pc + (mutation == 8 ? 4 : 0), false);
        if (mutation == 9) out.Transfer(ir::CallTransfer::kOrdinary, event.pc, false);
      }));
      CHECK(!altered.Request(0, call, EmitRegisterCall));
      CHECK(!altered.Evidence().words && !std::move(altered).Finish().reachable);
    }
    const native::OpenTransfer direct{256, artifact::VirtualAddress{512}, {}};
    for (unsigned mask = 0; mask < 4; ++mask) {
      arm64::OpenRequestEmission out(direct, true);
      out.CaptureAddress(512, mask & 1);
      out.Transfer(ir::CallTransfer::kTail, 256, mask & 2);
      CHECK(out.Complete() == (mask == 3));
    }
    validated.Record(1);
    CHECK(validated.Evidence().requests == 1 && std::move(validated).Finish().requests == 1);
    CHECK(!bind(UINT64_MAX - 3));
    points[1].original_word = 2;
    CHECK(!bind());
    points[1].original_word = 1;
    call.target_register = 29;
    CHECK(!bind());
    points[0].operation->register_target = false;
    call.target_register.reset();
    points[0].operation->displacement = 256;
    CHECK(bind() && std::get<artifact::VirtualAddress>(bind()->target).value == 512);
    call.tail = true;
    CHECK(!bind());
    points[0].operation->op = Op::kTailCall;
    CHECK(bind() && !bind()->resume);
    points[0].operation->displacement = -260;
    call.address->value = UINT64_MAX - 3;
    CHECK(!bind());
  }
  // Both arms call and join at the same RET. Swapping arms keeps all
  // static calls and their arguments, but changes their execution guards.
  std::array<native::Point, 5> graph{};
  graph[0].operation.emplace(Op::kZero, 64, 0, 1);
  graph[0].target = 3;
  graph[1].operation.emplace(Op::kCall, 64);
  graph[2].operation.emplace(Op::kBranch, 64);
  graph[2].target = 4;
  graph[3].operation.emplace(Op::kCall, 64);
  graph[4].operation.emplace(Op::kReturn, 64);
  auto layout = native::PlanControl(graph);
  CHECK(VerifyOpenControl(graph, layout));
  CHECK(layout.points[0].transfer == Transfer::kGuard);
  layout.points[0].negated = !layout.points[0].negated;
  CHECK(!VerifyOpenControl(graph, layout));
  layout.points[0].negated = true;
  layout.points[2].transfer = Transfer::kFallthrough;
  layout.points[4].closes = 0;
  layout.ranges = {{Kind::kBlock, 0, 3}, {Kind::kElse}, {Kind::kBlock, 3, 4},
                   {Kind::kEnd}, {Kind::kBlock, 4, 5}};
  CHECK(VerifyOpenControl(graph, layout));
  layout.ranges[2].first = 1;
  CHECK(!VerifyOpenControl(graph, layout));

  // Same calls, same count. Reversing them, losing their continuation,
  // or resuming a tail transfer cannot preserve the original event trace.
  std::array<native::Point, 3> sequence{graph[1], graph[3], graph[4]};
  native::ControlLayout order;
  order.ranges = {{Kind::kBlock, 0, 1}, {Kind::kBlock, 1, 3}};
  CHECK(VerifyOpenControl(sequence, order));
  order.ranges = {{Kind::kLoop}, {Kind::kEnd}, {Kind::kBlock, 0, 3}};
  CHECK(!VerifyOpenControl(sequence, order));
  // The physical sequence must call twice and return. A label in a
  // bypassed block cannot justify a synthetic backedge on another path.
  {
    native::ControlLayout spin;
    spin.points.resize(sequence.size());
    spin.points.front().label = true;
    spin.ranges = {{Kind::kLoop}, {Kind::kContinue}, {Kind::kBlock, 0, 3}, {Kind::kEnd}};
    CHECK(!VerifyOpenControl(sequence, spin));
    spin.ranges = {{Kind::kLoop}, {Kind::kBeginScope, 7}, {Kind::kLeave, 7},
                   {Kind::kBlock, 0, 3}, {Kind::kEndScope, 7}, {Kind::kEnd}};
    CHECK(!VerifyOpenControl(sequence, spin));
    spin.ranges = {{Kind::kLoop}, {Kind::kLoop}, {Kind::kBreak}, {Kind::kBlock, 0, 3},
                   {Kind::kEnd}, {Kind::kContinue}, {Kind::kEnd}};
    CHECK(!VerifyOpenControl(sequence, spin));
    spin.ranges = {{Kind::kLoop}, {Kind::kBlock, 0, 1}, {Kind::kBreak}, {Kind::kEnd},
                   {Kind::kBlock, 1, 3}};
    CHECK(VerifyOpenControl(sequence, spin));

    // A goto into a transparent chain must still execute the successor
    // of its label. The branch and NOP cannot substitute for that call.
    std::array<native::Point, 5> via_label{graph[2], {}, {}, sequence[0], sequence[2]};
    via_label[0].target = 2;
    via_label[2].operation.emplace(Op::kNop, 64);
    spin.points.resize(5);
    spin.points[2].label = spin.points[3].label = true;
    spin.ranges = {{Kind::kLoop}, {Kind::kBlock, 0, 3}, {Kind::kContinue},
                   {Kind::kBlock, 3, 5}, {Kind::kEnd}};
    CHECK(!VerifyOpenControl(via_label, spin));
    spin.ranges.clear();
    CHECK(VerifyOpenControl(via_label, spin));
    via_label[2].operation.emplace(Op::kBranch, 64);
    via_label[2].target = 0;
    CHECK(!VerifyOpenControl(via_label, spin));
  }
  for (unsigned count : {1u, 2u, 200u, 201u, 402u, 804u}) {
    std::vector<native::Point> cycle(count + 1);
    cycle.front() = sequence.front();
    for (unsigned i = 1; i < count; ++i) cycle[i].operation.emplace(Op::kNop);
    cycle.back().operation.emplace(Op::kBranch);
    cycle.back().target = 1;
    native::ControlLayout loop;
    loop.points.resize(cycle.size());
    loop.points[1].loop = native::LoopKind::kUnconditional;
    loop.points.back().transfer = Transfer::kLoopEnd;
    CHECK(!VerifyOpenControl(cycle, loop));
    native::PlanOpenProgress(cycle, loop);
    CHECK(loop.points.back().open_progress && VerifyOpenControl(cycle, loop));
    loop.points.back().transfer = Transfer::kFallthrough;
    CHECK(!VerifyOpenControl(cycle, loop));
    loop.points.back().transfer = Transfer::kLoopEnd;
    cycle.back().target = 0;  // The backedge must execute the call again.
    native::PlanOpenProgress(cycle, loop);
    CHECK(!loop.points.back().open_progress && !VerifyOpenControl(cycle, loop));
    loop.points[1].loop = native::LoopKind::kNone;
    loop.points[0].loop = native::LoopKind::kUnconditional;
    CHECK(VerifyOpenControl(cycle, loop));
  }
  {
    // A transparent feeder must not be mistaken for a member of either
    // cycle. Jump targets need not follow the order of the layout.
    std::array<native::Point, 6> redirects{};
    native::ControlLayout plan;
    plan.points.resize(redirects.size());
    const unsigned targets[]{3, 0, 2, 1, 3, 6};
    for (unsigned i = 0; i < redirects.size(); ++i) {
      redirects[i].operation.emplace(Op::kBranch);
      redirects[i].target = targets[i];
    }
    native::PlanOpenProgress(redirects, plan);
    for (unsigned i = 0; i < redirects.size(); ++i)
      CHECK(plan.points[i].open_progress == (i == 2 || i == 3));
    redirects[1].operation->register_target = true;
    redirects[2].operation.reset();
    native::PlanOpenProgress(redirects, plan);
    for (const auto& point : plan.points) CHECK(!point.open_progress);
  }
  // A goto cannot refer to a return label missing from the emitted ranges.
  std::array<native::Point, 3> jump{graph[0], graph[4], graph[4]};
  jump[0].target = 2;
  {
    auto mixed = jump;
    mixed[1].operation->left = arm64::kRegisters.link;
    mixed[2].operation->left = 7;
    native::ControlLayout collapsed;
    collapsed.points.resize(3);
    collapsed.points[0].transfer = Transfer::kReturn;
    CHECK(!VerifyOpenControl(mixed, collapsed, arm64::kRegisters.link));
    mixed[2].operation->left = arm64::kRegisters.link;
    CHECK(VerifyOpenControl(mixed, collapsed, arm64::kRegisters.link));
    for (unsigned reg = 0; reg < 32; ++reg) {
      const auto word = 0xd65f0000u | (reg << 5);
      auto ret = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(arm64::MatchesStateStep(word, ret));
      ret.left ^= 1;
      CHECK(!arm64::MatchesStateStep(word, ret));
    }
  }
  native::ControlLayout labels;
  labels.points.resize(3);
  labels.points[2].label = true;
  CHECK(VerifyOpenControl(jump, labels));
  labels.ranges = {{Kind::kBlock, 0, 2}};
  CHECK(!VerifyOpenControl(jump, labels));
  // Both returns have the same continuation identity. Coverage must
  // still reject repeated positions in the prefix and reordered suffix.
  labels.ranges = {{Kind::kBlock, 0, 1}, {Kind::kBlock, 2, 3}, {Kind::kBlock, 1, 2}};
  CHECK(VerifyOpenControl(jump, labels));
  labels.ranges.push_back({Kind::kBlock, 2, 3});
  CHECK(!VerifyOpenControl(jump, labels));
  labels.ranges = {{Kind::kBlock, 0, 3}, {Kind::kBlock, 2, 3}};
  CHECK(!VerifyOpenControl(jump, labels));
  labels.ranges = {{Kind::kBlock, 0, 1}, {Kind::kBlock, 2, 3}};
  labels.points[1].label = true;
  CHECK(!VerifyOpenControl(jump, labels));
  jump[0].operation.emplace(Op::kBranch, 64);
  jump[0].target = 1;
  jump[1] = sequence[0];
  CHECK(VerifyOpenControl(jump, {}));
  order.ranges = {{Kind::kBlock, 1, 2}, {Kind::kBlock, 0, 1}, {Kind::kBlock, 2, 3}};
  CHECK(!VerifyOpenControl(sequence, order));
  order.ranges = {{Kind::kBlock, 0, 2}};
  CHECK(!VerifyOpenControl(sequence, order));
  sequence[1].operation.emplace(Op::kTailCall, 64);
  CHECK(VerifyOpenControl(sequence, order));

  // A callback on a short-circuit path, followed by a conditional latch.
  graph[1].operation.emplace(Op::kNonzero, 64, 0, 2);
  graph[0].target = graph[1].target = 3;
  graph[2].operation.emplace(Op::kCall, 64);
  graph[3].operation.emplace(Op::kNonzero, 64, 0, 3);
  graph[3].target = 0;
  layout = native::PlanControl(graph);
  CHECK(VerifyOpenControl(graph, layout));
  CHECK(layout.points[0].after != native::PredicateJoin::kLeaf);
  layout.points[0].after = layout.points[0].after == native::PredicateJoin::kOr
                               ? native::PredicateJoin::kAnd : native::PredicateJoin::kOr;
  CHECK(!VerifyOpenControl(graph, layout));
  layout = native::PlanControl(graph);
  graph[3].target = 2;
  CHECK(!VerifyOpenControl(graph, layout));
  graph[3].operation.emplace(Op::kBranch, 64);
  graph[3].target = 3;
  CHECK(!VerifyOpenControl(graph, layout));
}

void TestProjectedGuardOwnership() {
  using native::Transfer;
  // The inner CBZ leaves the loop through the first RET. Once emitted as a
  // return, that edge no longer enters the continuation's fallthrough arm.
  std::vector<native::Point> graph(8);
  graph[0].operation.emplace(Op::kZero, 64, 0, 1);
  graph[0].target = 4;
  graph[1].operation.emplace(Op::kZero, 64, 0, 2);
  graph[1].target = 5;
  graph[2].operation.emplace(Op::kSub, 64, 1, 1, 3);
  graph[3].operation.emplace(Op::kBranch, 64);
  graph[3].target = 0;
  graph[4].operation.emplace(Op::kNonzero, 64, 0, 2);
  graph[4].target = 6;
  graph[5].operation.emplace(Op::kReturn, 64);
  graph[6].operation.emplace(Op::kAdd, 32, 0, 0, 2);
  graph[7].operation.emplace(Op::kReturn, 64);
  auto projected = [](const auto& points) {
    const auto layout = native::PlanControl(points);
    CHECK(native::VerifyOpenControl(points, layout));
    const auto& steps = layout.points;
    CHECK(steps[1].transfer == Transfer::kReturn);
    CHECK(steps[4].transfer == Transfer::kGuard);
    const auto continuation = points[4].target;
    CHECK(!steps[continuation].label && steps[continuation].closes == 1);
  };
  projected(graph);

  // NOP; B to a separate plain epilogue is equally transparent.
  auto chain = graph;
  chain.resize(10);
  chain[4].target = 7;
  chain[5].operation.emplace(Op::kNop, 64);
  chain[6].operation.emplace(Op::kBranch, 64);
  chain[6].target = 9;
  chain[7] = graph[6];
  chain[8] = graph[7];
  chain[9].operation.emplace(Op::kReturn, 64);
  projected(chain);

  // An external edge that still executes the arm must retain its target.
  // A separately validated traversal can reorder blocks instead.
  auto live_entry = [](const auto& points, unsigned from) {
    const auto layout = native::PlanControl(points);
    const auto& steps = layout.points;
    CHECK(steps[from].transfer != Transfer::kReturn);
    if (!layout.ranges.empty()) return;
    CHECK(steps[4].transfer != Transfer::kGuard);
    if (steps[from].transfer == Transfer::kOriginal) CHECK(steps[points[from].target].label);
  };
  graph[5].operation->link_modifier = native::LinkModifier::kStack;
  live_entry(graph, 1);
  auto cycle = chain;
  cycle.pop_back();  // The cycle replaces the separate epilogue.
  cycle[6].target = 5;
  live_entry(cycle, 1);
  chain[5].operation.emplace(Op::kStore, 64, 0, 3).memory.bits = 64;
  live_entry(chain, 1);

  // One edge reaches the plain epilogue through the jump, but the other
  // enters before the store. Projecting the former must not erase the latter.
  chain[1].target = 6;
  chain[2].operation.emplace(Op::kZero, 64, 0, 4);
  chain[2].target = 5;
  live_entry(chain, 2);
}

void TestJoinOwnership() {
  // The outer test owns a jump shared by both paths of a nested guard.
  // Compacted instruction indices need not match physical word offsets.
  std::vector<native::Point> graph(8);
  for (std::size_t i = 0; i < graph.size(); ++i) {
    graph[i].operation.emplace().op = Op::kNop;
    graph[i].original_word = 20 + i;
  }
  graph[0].operation->op = Op::kZero;
  graph[0].target = 5;
  graph[2].operation->op = Op::kNonzero;
  graph[2].target = 4;
  graph[4].operation->op = Op::kBranch;
  graph[4].target = 6;
  graph[7].operation->op = Op::kReturn;
  const auto structured = native::PlanControl(graph).points;
  CHECK(structured[0].transfer == native::Transfer::kGuard);
  CHECK(structured[2].transfer == native::Transfer::kGuard);
  CHECK(structured[4].transfer == native::Transfer::kElse);
  CHECK(structured[6].closes == 1);
  // An early exit bypasses the proposed join, even when all lexical
  // incoming edges of the closing jump are still internal.
  graph[5].operation->op = Op::kReturn;
  CHECK(native::PlanControl(graph).points[4].transfer != native::Transfer::kElse);
  graph[5].operation->op = Op::kTailCall;
  CHECK(native::PlanControl(graph).points[4].transfer != native::Transfer::kElse);
  // The common destination is in a component with no path to an exit.
  graph[5].operation->op = Op::kNop;
  graph[7].operation->op = Op::kBranch;
  graph[7].target = 6;
  CHECK(native::PlanControl(graph).points[4].transfer != native::Transfer::kElse);
}

// The taken arm reaches the call with x1 == 64. The adjacent arm
// overwrites x1 and either exits the projection or falls through.
void TestRegisterExitEdges() {
  constexpr native::RegisterRoles roles{30, 18, 19, 29, 31, 32, 29};
  native::Flow flow;
  flow.graph.resize(6);
  flow.leaders = 3;
  flow.calls = {4};
  auto& points = flow.graph;
  points[0].operation = native::Operation{Op::kConstant, 64, 1};
  points[0].operation->value = 64;
  points[1].operation = native::Operation{Op::kZero, 64};
  points[1].target = 4;
  points[2].leader = 1;
  points[2].operation = native::Operation{Op::kConstant, 64, 1};
  points[2].operation->value = 128;
  points[4].leader = 2;
  points[4].operation = native::Operation{Op::kCall, 64, 0, 1};
  points[4].operation->register_target = true;
  points[5].operation = native::Operation{Op::kReturn, 64};
  for (auto op : {Op::kResume, Op::kReturn, Op::kTailCall, Op::kConstant}) {
    points[3].operation = native::Operation{op, 64, 2};
    auto facts =
        native::ProveRegisterReads(flow, roles, native::CallDomain{0, true});
    const auto target =
        facts.At(4, native::RegisterFacts::Purpose::kCallTarget);
    if (op == Op::kConstant) {
      CHECK(!target);
    } else {
      CHECK(target == 64);
    }
  }
  // Both branch outcomes enter the overwrite. There is no longer a
  // direct contribution of 64 to the call, even through a loop backedge.
  points[1].target = 2;
  for (auto target : {2u, 4u}) {
    points[3].operation = native::Operation{Op::kZero, 64};
    points[3].target = target;
    auto facts =
        native::ProveRegisterReads(flow, roles, native::CallDomain{0, true});
    CHECK(facts.At(4, native::RegisterFacts::Purpose::kCallTarget) == 128);
    points[2].operation->op = Op::kNop;
    facts = native::ProveRegisterReads(flow, roles, native::CallDomain{0, true});
    CHECK(facts.At(4, native::RegisterFacts::Purpose::kCallTarget) == 64);
    points[2].operation->op = Op::kConstant;
  }
}

void TestSelectInputs() {
  constexpr Op variants[]{Op::kSelect, Op::kSelectIncrement,
                          Op::kSelectInvert, Op::kSelectNegate};
  for (unsigned cond = 0; cond < 16; ++cond) {
    for (unsigned right : {1u, 2u}) {
      for (unsigned kind = 0; kind < 4; ++kind) {
        for (unsigned width : {0u, 1u}) {
          const auto word = 0x1a800020u | (width << 31) | ((kind & 2) << 29) |
                            (right << 16) | (cond << 12) | ((kind & 1) << 10);
          auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
          CHECK(op.bits == (width ? 64u : 32u) && !op.flags && op.dst == 0);
          CHECK(arm64::MatchesStateStep(word, op));
          const bool copies = cond >= 14 || (!kind && right == 1);
          native::Operation copy{Op::kOr, op.bits, 0, 31, 1};
          CHECK(arm64::MatchesStateStep(word, copy) == copies);
          CHECK(!arm64::MatchesStateStep(word | (1u << 11), copy));
          native::Point identity{};
          identity.operation.emplace(Op::kNop, 64, 1);
          identity.operation->identity_write = true;
          CHECK(arm64::MatchesControlStep(word | 1, 0, identity) == (width && copies));
          if (cond >= 14 || (!kind && right == 1)) {
            CHECK(op.op == Op::kOr && op.left == 31 && op.right == 1);
          } else {
            CHECK(op.op == variants[kind] && op.condition == cond);
            CHECK(op.left == 1 && op.right == right);
          }
        }
      }
      const auto word = 0x1e200c20u | (right << 16) | (cond << 12);
      auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
      CHECK(op.op == (cond >= 14 || right == 1 ? Op::kBitMove : Op::kFloatSelect));
      CHECK(op.left == 1 && op.bits == 32 && !op.GeneralData());
      CHECK(arm64::MatchesStateStep(word, op));
      op.op = Op::kBitMove;
      CHECK(arm64::MatchesStateStep(word, op) == (cond >= 14 || right == 1));
    }
  }
}

void TestScalarBindings() {
  constexpr native::RegisterRoles roles{30, 18, 19, 29, 31, 32, 29};
  std::array<native::Point, 4> graph{};
  graph[0].operation.emplace(Op::kAdd, 32, 0, 1, 0);
  graph[1].operation.emplace(Op::kXor, 64, 1, 0, 0);
  graph[2].operation.emplace(Op::kSub, 64, 0, 1, 0);
  graph[3].operation.emplace(Op::kReturn, 64);
  auto analyze = [&] {
    return native::PlanScalarLocals(graph, roles, abi::Aapcs64::scalar);
  };
  auto plan = analyze().bindings;
  CHECK(plan.size() == graph.size() && plan[0].local && !plan[0].publish);
  CHECK(plan[1].local && plan[1].publish);
  CHECK(plan[1].left == 1 && plan[1].right == 1);
  CHECK(plan[2].local && plan[2].publish);
  CHECK(plan[2].left == 2 && plan[2].right == 1);
  graph[1].leader = 1;
  CHECK(analyze().bindings.empty());
  graph[1].leader = 0;
  graph[1].operation->flags = true;
  CHECK(analyze().bindings.empty());
  graph[1].operation->flags = false;
  for (auto kind : {Op::kSelect, Op::kSelectIncrement, Op::kSelectInvert,
                    Op::kSelectNegate, Op::kAddCarry, Op::kSubCarry}) {
    graph[1].operation.emplace(kind, 64, 0, 0, 0);
    const auto local = analyze();
    CHECK(!local.interface_facts.result_bits);
    CHECK(local.bindings.size() == graph.size());
    CHECK(local.bindings[0].local && local.bindings[1].local);
    CHECK(local.bindings[1].left == 1 && local.bindings[1].right == 1);
    CHECK(local.bindings[2].right == 2);
    graph[1].operation->flags = true;
    const auto flagged = analyze();
    CHECK(!flagged.interface_facts.result_bits && !flagged.computation.result_bits);
    if (kind == Op::kAddCarry || kind == Op::kSubCarry) {
      const auto& state = flagged.bindings;
      CHECK(state.size() == graph.size());
      // Both carry inputs use the same private value before replacing X0.
      CHECK(state[0].local && !state[0].write_state && !state[0].dead &&
            state[1].left == 1 && state[1].right == 1);
      CHECK(state[1].local && !state[1].dead && !state[1].inline_next && state[2].right == 2);
    } else {
      CHECK(flagged.bindings.empty());  // Select cannot also produce flags.
    }
  }
  graph[1].operation.emplace(Op::kInsert, 64, 0);
  plan = analyze().bindings;
  CHECK(plan.size() == graph.size() && plan[1].left == 1 && plan[2].right == 2);
  graph[1].operation.emplace(Op::kMultiplyAdd, 64, 0, 1, 1, 0);
  plan = analyze().bindings;
  CHECK(plan.size() == graph.size() && plan[1].accumulator == 1);
  for (auto boundary : {Op::kLoad, Op::kStore, Op::kCall, Op::kWriteFlags,
                        Op::kConditional, Op::kDataMemoryBarrier}) {
    graph[1].operation->op = boundary;
    CHECK(analyze().bindings.empty());
  }
}

unsigned ExpectedInputBucket(unsigned bits) {
  for (unsigned width : {1u, 8u, 16u, 32u})
    if (bits <= width) return width;
  return 64;
}

void TestPackedInputs() {
  using Store = native::detail::StoreInputs;
  unsigned count = 0;
  for (unsigned inputs = 0; inputs <= 255; ++inputs) {
    for (unsigned wide = 0; wide <= 255; ++wide) {
      if (wide & ~inputs) continue;
      ++count;
      const auto code = Store::Encode(inputs, wide);
      CHECK(code < Store::combinations);
      for (unsigned flags : {0u, unsigned(Store::no_read), unsigned(Store::no_throw),
                             unsigned(Store::no_read | Store::no_throw)}) {
        const auto decoded = Store::Decode(static_cast<std::uint16_t>(code | flags));
        CHECK(decoded.inputs == inputs && decoded.wide == wide);
      }
    }
  }
  CHECK(count == Store::combinations);
  using Exact = native::detail::PreciseInputs;
  for (unsigned slot = 0; slot < Exact::slots; ++slot) {
    for (unsigned bits = 1; bits <= 64; ++bits) {
      artifact::ScalarInterface facts{};
      facts.inputs = 1u << slot;
      facts.wide_inputs = bits > 32 ? facts.inputs : 0;
      facts.input_widths[slot] = static_cast<std::uint8_t>(bits);
      const auto decoded = Exact::Decode(Exact::Encode(facts));
      CHECK(decoded.inputs == facts.inputs && decoded.wide_inputs == facts.wide_inputs);
      CHECK(decoded.DemandWidth(slot) == bits);
    }
  }
  const auto all = Exact::Decode(Exact::combinations - 1);
  CHECK(all.inputs == 255 && all.wide_inputs == 255);
  CHECK(Exact::Encode(all) == Exact::combinations - 1);
  using Codec = native::detail::PackedInputs;
  static_assert(Codec::combinations == 1679616);
  constexpr unsigned widths[] = {0, 64, 32, 16, 8, 1};
  for (unsigned code = 0; code < Codec::combinations; ++code) {
    const auto scalar = Codec::Decode(code);
    CHECK(Codec::Encode(scalar) == code);
    CHECK(!(scalar.wide_inputs & ~scalar.inputs));
    unsigned digits = code;
    for (unsigned slot = 0; slot < 8; ++slot, digits /= 6) {
      const auto width = scalar.inputs & (1u << slot) ? scalar.RequiredWidth(slot) : 0;
      CHECK(width == widths[digits % 6]);
    }
  }

  auto set_width = [](artifact::ScalarInterface& facts, unsigned slot, unsigned bits) {
    facts.inputs |= 1u << slot;
    if (bits > 32) facts.wide_inputs |= 1u << slot;
    facts.input_widths[slot] = static_cast<std::uint8_t>(bits);
  };
  auto round_trip = [](const artifact::ScalarInterface& facts, bool sparse) {
    const auto code = Codec::Encode(facts);
    const auto decoded = Codec::Decode(code);
    CHECK(decoded.inputs == facts.inputs && decoded.wide_inputs == facts.wide_inputs);
    CHECK(Codec::Encode(decoded) == code);
    for (unsigned slot = 0; slot < Codec::slots; ++slot) {
      if (!(facts.inputs & (1u << slot))) continue;
      const auto bits = facts.input_widths[slot];
      const auto bucket = ExpectedInputBucket(bits);
      CHECK(decoded.RequiredWidth(slot) == bucket);
      CHECK(decoded.DemandWidth(slot) == (sparse ? bits : bucket));
    }
  };
  // Reserved, reversed, conflicting and noncanonical sparse codes.
  CHECK(!Codec::Decode(Codec::limit).inputs);
  CHECK(!Codec::Decode(Codec::combinations + ((64u + 4) << 9) + 4).inputs);
  CHECK(!Codec::Decode(Codec::combinations + (4u << 9) + 5).inputs);
  CHECK(!Codec::Decode(Codec::combinations).inputs);
  // Every singleton and unordered slot pair, with independent widths.
  for (unsigned first = 0; first < Codec::slots; ++first) {
    for (unsigned a = 1; a <= 64; ++a) {
      artifact::ScalarInterface one{};
      set_width(one, first, a);
      round_trip(one, true);
      for (unsigned second = first + 1; second < Codec::slots; ++second) {
        for (unsigned b = 1; b <= 64; ++b) {
          auto two = one;
          set_width(two, second, b);
          round_trip(two, true);
        }
      }
    }
  }
  // The third active slot switches the whole signature to base-six buckets.
  for (unsigned bits = 1; bits <= 64; ++bits) {
    artifact::ScalarInterface dense{};
    set_width(dense, 7, bits);
    set_width(dense, 0, 5);
    for (unsigned slot = 1; slot < 7; ++slot) {
      set_width(dense, slot, 1 + (bits + 7 * slot) % 64);
      round_trip(dense, false);
    }
  }
}

void TestScalarComputation() {
  std::array<native::Point, 5> graph{};
  auto& first = graph[0].operation.emplace(Op::kAdd, 32, 9, 0, 7);
  graph[1].operation.emplace(Op::kXor, 64, 10, 1, 2);
  graph[2].operation.emplace(Op::kSub, 64, 11, 10, 9);
  auto& result = graph[3].operation.emplace(Op::kMultiplyAdd, 64, 0, 9, 11, 10);
  graph[4].operation.emplace(Op::kReturn, 64);
  auto analyze = [&] {
    return native::PlanScalarLocals(graph, arm64::kRegisters, abi::Aapcs64::scalar);
  };
  for (unsigned width : {32u, 64u}) {
    result.bits = width;
    const auto plan = analyze();
    CHECK(!plan.interface_facts.result_bits);
    CHECK(plan.computation.result_bits == width && plan.computation.result_register == 0);
    // X9..X11 are defined locally. Only X1 and X2 need wide entry values,
    // even when the final multiply consumes just the low words.
    CHECK(plan.computation.inputs == 0x87 && plan.computation.wide_inputs == 0x06);
    CHECK(plan.extra_outputs == ((1u << 9) | (1u << 10) | (1u << 11)));
    const auto& b = plan.bindings;
    CHECK(b.size() == graph.size());
    for (unsigned i = 0; i < 4; ++i) CHECK(b[i].local && b[i].publish && !b[i].dead);
    CHECK(!b[0].left && !b[0].right && !b[1].left && !b[1].right);
    CHECK(b[2].left == 2 && b[2].right == 1);
    CHECK(b[3].left == 1 && b[3].right == 3 && b[3].accumulator == 2);
  }

  auto no_helper = [&] {
    const auto plan = analyze();
    CHECK(!plan.computation.result_bits && !plan.extra_outputs);
    for (const auto& binding : plan.bindings) CHECK(!binding.publish);
  };
  first.flags = true;
  no_helper();
  first.flags = false;
  first.right = 8;  // X8 is an entry read, unlike the local X9..X11.
  no_helper();
  {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(b.size() == graph.size());
    for (unsigned i = 0; i < 3; ++i)
      CHECK(b[i].local && b[i].write_state && !b[i].inline_next);
    CHECK(!b[3].local && !b[3].write_state);
    CHECK(b[2].left == 2 && b[2].right == 1);
    CHECK(b[3].left == 1 && b[3].right == 3 && b[3].accumulator == 2);
  }
  first.right = 7;
  result.dst = 12;  // Reading W0 does not establish a return definition.
  no_helper();
  result.dst = 0;
  result.right = 7;
  graph[2].operation.emplace(Op::kCall, 64);
  no_helper();

  // ABI inputs alone do not justify a helper when X0 is only read.
  {
    std::array<native::Point, 4> leaf{};
    leaf[0].operation.emplace(Op::kAdd, 64, 2, 0, 3);
    leaf[1].operation.emplace(Op::kNop, 64);
    auto& use = leaf[2].operation.emplace(Op::kSub, 64, 1, 2, 4);
    leaf[3].operation.emplace(Op::kReturn, 64);
    auto state_plan = [&] {
      auto plan = native::PlanScalarLocals(leaf, arm64::kRegisters, abi::Aapcs64::scalar);
      CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
      CHECK(!plan.extra_outputs);
      return plan;
    };
    const auto plan = state_plan();
    const auto& b = plan.bindings;
    CHECK(b.size() == leaf.size());
    CHECK(b[0].local && b[0].write_state && !b[0].publish && b[2].left == 1);
    CHECK(!b[2].local && !b[2].write_state);

    auto no_mirror = [&] {
      const auto plain = state_plan();
      for (const auto& binding : plain.bindings) CHECK(!binding.write_state);
    };
    use.left = 0;  // Independent final writes need no local copies.
    no_mirror();
    use.left = 2;
    auto& store = leaf[1].operation.emplace(Op::kStore, 64, 0, 3);
    no_mirror();  // An unspecified transfer width is still opaque.
    store.memory.bits = 64;
    const auto across = state_plan();
    CHECK(across.bindings.size() == leaf.size() && across.bindings[2].left == 1);
    CHECK(across.bindings[0].write_state && !across.bindings[0].inline_next);
  }

  // Two independent outputs do not justify a computation helper.
  graph[2].operation.emplace(Op::kNop, 64);
  graph[1].operation.emplace(Op::kNop, 64);
  graph[3].operation.emplace(Op::kSub, 64, 0, 1, 2);
  no_helper();
  // A private definition feeding its replacement is still insufficient.
  graph[1].operation.emplace(Op::kAdd, 64, 9, 9, 3);
  no_helper();

  // Only the private X2 sum feeds another output. MUL reads it twice
  // before an independent SUB replaces it with the published X2.
  graph[0].operation.emplace(Op::kAdd, 64, 2, 0, 1);
  graph[1].operation.emplace(Op::kMultiplyAdd, 64, 0, 2, 2, arm64::kRegisters.zero);
  graph[2].operation.emplace(Op::kSub, 64, 2, 1, 1);
  graph[3].operation.emplace(Op::kNop, 64);
  for (unsigned width : {32u, 64u}) {
    graph[1].operation->bits = width;
    const auto plan = analyze();
    CHECK(!plan.interface_facts.result_bits && plan.extra_outputs == (1u << 2));
    CHECK(plan.computation.result_register == 0 && plan.computation.result_bits == width);
    CHECK(plan.computation.inputs == 3 && plan.computation.wide_inputs == (width == 64 ? 3u : 0u));
    const auto& b = plan.bindings;
    CHECK(b.size() == graph.size());
    CHECK(b[0].local && !b[0].dead && !b[0].publish && !b[0].inline_next);
    CHECK(b[1].local && b[1].publish && b[1].left == 1 && b[1].right == 1);
    CHECK(b[2].local && b[2].publish && !b[2].left && !b[2].right);
  }
  // A cancelled read does not carry the private definition to the return.
  graph[1].operation.emplace(Op::kXor, 64, 0, 2, 2);
  no_helper();
  graph[1].operation.emplace(Op::kMultiplyAdd, 64, 0, 2, 2, arm64::kRegisters.zero);
  graph[0].operation->right = 9;  // The private sum now requires a non-ABI input.
  no_helper();
  graph[0].operation->right = 1;
  graph[3].operation = graph[2].operation;
  graph[2].operation = graph[1].operation;
  for (auto effect : {Op::kCall, Op::kStore}) {
    graph[1].operation.emplace(effect, 64);
    no_helper();
  }

  // Only the low word of the private X9 sum reaches the two W outputs.
  std::array<native::Point, 4> chain{};
  auto& source = chain[0].operation.emplace(Op::kAdd, 64, 9, 0, 1);
  auto& sum = chain[1].operation.emplace(Op::kAdd, 32, 0, 9, 2);
  auto& last = chain[2].operation.emplace(Op::kAdd, 32, 9, 0);
  last.immediate = true;
  last.value = 1;
  chain[3].operation.emplace(Op::kReturn, 64);
  constexpr unsigned x9 = 1u << 9;
  auto check = [&](unsigned inputs, unsigned wide, unsigned outputs, unsigned ignored = 0) {
    const auto plan = native::PlanScalarLocals(chain, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(!plan.interface_facts.result_bits && plan.extra_outputs == outputs);
    CHECK(plan.computation.result_register == 0 && plan.computation.result_bits == sum.bits);
    CHECK(plan.computation.inputs == inputs && plan.computation.wide_inputs == wide);
    CHECK(plan.ignored_inputs == ignored);
    const auto& b = plan.bindings;
    CHECK(b.size() == chain.size());
    for (unsigned i = 0; i < 3; ++i) CHECK(b[i].local && !b[i].dead);
    CHECK(b[0].publish == (last.dst != source.dst));
    CHECK(b[1].publish && b[1].left == 1 && b[2].publish && b[2].left == 2);
  };
  check(7, 0, x9);
  sum.bits = 64;
  check(7, 7, x9);  // The full sum reaches X0 before X9 is overwritten.
  sum.bits = 32;
  last.dst = 10;
  check(7, 3, x9 | (1u << 10));  // X9 itself is now published in full.
  last.dst = 9;
  source.op = Op::kLsr;
  check(7, 1, x9);  // High bits of X0 can shift into W9. The count stays narrow.
  source.op = Op::kXor;
  source.left = source.right = 8;
  check(4, 0, x9, 1u << 8);  // X8 cancels before the private value is consumed.
}

void TestScalarInlining() {
  constexpr auto roles = arm64::kRegisters;
  auto analyze = [&](const auto& graph) {
    return native::PlanScalarLocals(graph, roles, abi::Aapcs64::scalar);
  };
  std::array<native::Point, 3> pair{};
  pair[2].operation.emplace(Op::kReturn, 64);
  auto separate = [&] {
    const auto b = analyze(pair).bindings;
    CHECK(b.size() == pair.size() && b[1].left == 1 && !b[0].inline_next);
  };
  for (unsigned bits : {32u, 64u}) {
    for (auto kind : {Op::kAdd, Op::kSub, Op::kAnd, Op::kOr, Op::kXor, Op::kMultiplyAdd}) {
      // MUL is MADD with the zero register as accumulator.
      pair[0].operation.emplace(kind, bits, 0, 1, 2, roles.zero);
      pair[1].operation.emplace(Op::kSub, bits, 0, 0, 3);
      const auto left = analyze(pair).bindings;
      CHECK(left.size() == pair.size() && left[0].local && left[0].inline_next);
      CHECK(left[1].left == 1 && !left[1].inline_next);

      pair[0].operation.emplace(Op::kAdd, bits, 0, 1, 2);
      pair[1].operation.emplace(kind, bits, 0, 3, 0, roles.zero);
      const auto right = analyze(pair).bindings;
      CHECK(right.size() == pair.size() && right[0].inline_next && right[1].right == 1);
    }
    pair[1].operation.emplace(Op::kAdd, bits, 0, 0, 0);
    const auto repeated = analyze(pair).bindings;
    CHECK(repeated.size() == pair.size() && !repeated[0].inline_next);
    CHECK(repeated[1].left == 1 && repeated[1].right == 1);
    pair[1].operation.emplace(Op::kSub, bits == 32 ? 64 : 32, 0, 0, 3);
    separate();
  }
  pair[1].operation.emplace(Op::kUDiv, 64, 0, 0, 3);
  separate();
  pair[0].operation->op = Op::kUDiv;
  pair[1].operation->op = Op::kAdd;
  separate();

  for (unsigned bits : {32u, 64u}) {
    for (auto kind : {Op::kLsl, Op::kLsr, Op::kAsr, Op::kRor}) {
      // The terminal ADD can group the shifted value as a single operand.
      pair[0].operation.emplace(kind, bits, 0, 0, 1);
      pair[1].operation.emplace(Op::kAdd, bits, 0, 0, 2);
      const auto shifted = analyze(pair).bindings;
      CHECK(shifted.size() == pair.size() && shifted[0].inline_next && shifted[1].left == 1);

      std::array<native::Point, 4> prefix{};
      prefix[0].operation.emplace(Op::kAdd, bits, 0, 0, 1);
      prefix[1].operation.emplace(Op::kSub, bits, 0, 0, 2);
      prefix[2].operation.emplace(kind, bits, 0, 0, 3);
      prefix[3].operation.emplace(Op::kReturn, 64);
      const auto folded = analyze(prefix).bindings;
      CHECK(folded.size() == prefix.size() && folded[0].inline_next && folded[1].left == 1);
      CHECK(folded[1].inline_next && folded[2].left == 2);

      // Using the difference as both the value and shift count needs a name.
      prefix[2].operation->right = 0;
      const auto twice = analyze(prefix).bindings;
      CHECK(twice.size() == prefix.size() && !twice[1].inline_next);
      CHECK(twice[2].left == 2 && twice[2].right == 2);
    }
  }

  // A flat left-associated chain needs no named intermediate between pairs.
  constexpr unsigned length = 65, middle = length / 2;
  std::array<native::Point, length + 1> chain{};
  chain.back().operation.emplace(Op::kReturn, 64);
  auto check_chain = [&](unsigned split = 0) {
    const auto bindings = analyze(chain).bindings;
    CHECK(bindings.size() == chain.size());
    for (unsigned i = 1; i < length; ++i) {
      CHECK(bindings[i].left == i && bindings[i - 1].local);
      CHECK(bindings[i - 1].inline_next == (i != split));
    }
    CHECK(!bindings[length - 1].inline_next);
  };
  for (unsigned bits : {32u, 64u}) {
    for (auto kind : {Op::kAdd, Op::kSub, Op::kAnd, Op::kOr, Op::kXor, Op::kMultiplyAdd}) {
      for (unsigned i = 0; i < length; ++i)
        chain[i].operation.emplace(kind, bits, 0, 0, 1 + i % 7, roles.zero);
      check_chain();
    }
    for (unsigned i = 0; i < length; ++i)
      chain[i].operation.emplace(i % 2 ? Op::kSub : Op::kAdd, bits, 0, 0, 1 + i % 7);
    check_chain();

    // Only the edge into the double read or width change needs a name.
    chain[middle].operation->right = 0;
    check_chain(middle);
    chain[middle].operation->right = 1 + middle % 7;
    for (unsigned i = middle; i < length; ++i)
      chain[i].operation->bits = bits == 32 ? 64 : 32;
    check_chain(middle);
  }

  // A commutative consumer can put the right-fed prefix first without
  // changing the definition IDs of the original operands.
  for (unsigned bits : {32u, 64u}) {
    std::array<native::Point, 6> right_chain{};
    right_chain.back().operation.emplace(Op::kReturn, 64);
    for (auto kind : {Op::kAdd, Op::kAnd, Op::kOr, Op::kXor, Op::kMultiplyAdd}) {
      right_chain[0].operation.emplace(kind, bits, 0, 0, 1, roles.zero);
      for (unsigned i = 1; i < 5; ++i)
        right_chain[i].operation.emplace(kind, bits, 0, i + 1, 0, roles.zero);
      const auto flat = analyze(right_chain);
      CHECK(flat.interface_facts.result_bits == bits);
      const auto& links = flat.bindings;
      CHECK(links.size() == right_chain.size() && !links[4].inline_next);
      for (unsigned i = 1; i < 5; ++i) {
        CHECK(links[i - 1].local && links[i - 1].inline_next);
        CHECK(!links[i].left && links[i].right == i);
      }
    }

    std::array<native::Point, 4> prefix{};
    prefix[0].operation.emplace(Op::kAdd, bits, 0, 0, 1);
    auto& next = prefix[1].operation.emplace(Op::kAdd, bits, 0, 1, 0, roles.zero);
    prefix[2].operation.emplace(Op::kSub, bits, 0, 0, 1);
    prefix[3].operation.emplace(Op::kReturn, 64);
    auto check_prefix = [&](bool fold) {
      const auto links = analyze(prefix).bindings;
      CHECK(links.size() == prefix.size() && links[0].inline_next == fold);
      CHECK(links[1].right == 1 && links[1].inline_next && links[2].left == 2);
    };
    check_prefix(true);
    next.op = Op::kSub;
    check_prefix(false);  // X1 minus the sum cannot swap operands.
    next.op = Op::kMultiplyAdd;
    check_prefix(false);  // The sum still needs grouping under MUL.
    next.op = Op::kAdd;
    next.left = 0;
    check_prefix(false);  // Both operands read the sum.
    next.left = 1;
    next.flags = true;
    const auto flagged = analyze(prefix);
    CHECK(!flagged.interface_facts.result_bits);
    for (const auto& binding : flagged.bindings) CHECK(!binding.inline_next);
  }

  // Skipped instructions do not renumber definitions. The last ADD reads
  // the SUB at instruction three even though it is the second live operation.
  for (unsigned bits : {32u, 64u}) {
    std::array<native::Point, 6> spaced{};
    spaced[0].operation.emplace(Op::kAdd, bits, 0, 0, 1);
    spaced[1].operation.emplace(Op::kNop, 64);
    spaced[2].operation.emplace(Op::kSub, bits, 0, 0, 2);
    spaced[3].operation.emplace(Op::kNop, 64);
    spaced[4].operation.emplace(Op::kAdd, bits, 0, 0, 3);
    spaced[5].operation.emplace(Op::kReturn, 64);
    const auto flat = analyze(spaced);
    CHECK(flat.interface_facts.result_bits == bits);
    const auto& links = flat.bindings;
    CHECK(links.size() == spaced.size());
    CHECK(links[0].inline_next && links[2].left == 1);
    CHECK(links[2].inline_next && links[4].left == 3);
    CHECK(!links[1].inline_next && !links[3].inline_next && !links[4].inline_next);

    // MUL overwrites the intervening X0 without reading it. The first X2
    // is private and feeds MUL before SUB publishes a different X2.
    std::array<native::Point, 5> skipped{};
    skipped[0].operation.emplace(Op::kAdd, bits, 2, 0, 1);
    skipped[1].operation.emplace(Op::kAdd, bits, 0, 1, 1);
    auto& mul = skipped[2].operation.emplace(Op::kMultiplyAdd, bits, 0, 2, 1, roles.zero);
    auto& sub = skipped[3].operation.emplace(Op::kSub, bits, 2, 1);
    sub.immediate = true;
    sub.value = 1;
    skipped[4].operation.emplace(Op::kReturn, 64);
    auto check_gap = [&](bool substitute) {
      const auto result = analyze(skipped);
      CHECK(result.computation.result_bits == mul.bits && result.extra_outputs == 4);
      const auto& bindings = result.bindings;
      CHECK(bindings.size() == skipped.size());
      CHECK(bindings[0].local && !bindings[0].publish && bindings[0].inline_next == substitute);
      CHECK(bindings[1].dead && !bindings[1].inline_next);
      CHECK(bindings[2].left == 1 && bindings[2].right == (mul.right == 2 ? 1u : 0u));
      CHECK(bindings[2].publish && bindings[3].publish);
    };
    check_gap(true);
    mul.right = 2;
    check_gap(false);
    mul.right = 1;
    mul.bits = bits == 32 ? 64 : 32;
    check_gap(false);
    mul.bits = bits;
    skipped[1].operation.emplace(Op::kStore, bits, 0, 1);
    const auto blocked = analyze(skipped);
    CHECK(!blocked.computation.result_bits);
    for (const auto& binding : blocked.bindings) CHECK(!binding.inline_next);
  }

  // Only the first X9 is private. X0 also has one adjacent use but must
  // remain available as a published result alongside the final X9.
  std::array<native::Point, 4> graph{};
  graph[0].operation.emplace(Op::kAdd, 64, 9, 1, 2);
  graph[1].operation.emplace(Op::kSub, 64, 0, 3, 9);
  graph[2].operation.emplace(Op::kOr, 64, 9, 0, 4);
  graph[3].operation.emplace(Op::kReturn, 64);
  const auto plan = analyze(graph);
  CHECK(plan.computation.result_bits == 64 && plan.extra_outputs == (1u << 9));
  const auto& b = plan.bindings;
  CHECK(b.size() == graph.size() && b[0].inline_next && !b[0].publish);
  CHECK(b[1].right == 1 && b[1].publish && !b[1].inline_next);
  CHECK(b[2].left == 2 && b[2].publish && !b[2].inline_next);

  graph[2].operation->right = 9;  // A later read before the overwrite.
  const auto shared = analyze(graph).bindings;
  CHECK(shared.size() == graph.size() && !shared[0].inline_next);
  CHECK(shared[1].right == 1 && shared[2].right == 1);
  graph[1].operation.emplace(Op::kCall, 64).value = 64;
  const auto barrier = analyze(graph).bindings;
  for (const auto& binding : barrier) CHECK(!binding.inline_next);
}

void TestScalarRuns() {
  constexpr auto roles = arm64::kRegisters;
  std::array<native::Point, 6> graph{};
  graph[0].operation.emplace(Op::kRbit, 32, 0, 1);
  graph[1].operation.emplace(Op::kUDiv, 64, 0, 0, 1);
  graph[3].operation.emplace(Op::kClz, 64, 0, 0);
  graph[4].operation.emplace(Op::kCrc32, 32, 0, 1, 0).source_bits = 64;
  graph[5].operation.emplace(Op::kReturn, 64);
  auto analyze = [&] {
    return native::PlanScalarLocals(graph, roles, abi::Aapcs64::scalar);
  };
  for (auto boundary : {Op::kLoad, Op::kStore, Op::kWriteFlags, Op::kYieldHint,
                        Op::kSendEvent, Op::kDataMemoryBarrier}) {
    graph[2].operation.emplace(boundary, 64);
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(!plan.interface_facts.result_bits && b.size() == graph.size());
    CHECK(b[0].local && b[1].left == 1 && !b[1].local);
    CHECK(!b[2].local && !b[2].left && !b[2].right);
    CHECK(!b[3].left && b[3].local && b[4].right == 4);
  }
  graph[2].operation.emplace(Op::kNop, 64);
  auto plan = analyze();
  CHECK(plan.interface_facts.result_bits == 32);
  CHECK(plan.bindings.size() == graph.size() && plan.bindings[1].local);
  CHECK(plan.bindings[3].left == 2 && plan.bindings[4].right == 4);
  graph[4].operation->source_bits = 48;
  CHECK(!analyze().interface_facts.result_bits);
  for (auto& point : graph) point.operation.emplace(Op::kNop, 64);
  graph.back().operation.emplace(Op::kReturn, 64);
  CHECK(!analyze().interface_facts.result_bits);
}

void TestScalarInterface() {
  constexpr auto roles = arm64::kRegisters;
  std::array<native::Point, 3> graph{};
  auto& first = graph[0].operation.emplace(Op::kAdd, 32, 0, 1, 7);
  auto& last = graph[1].operation.emplace(Op::kXor, 64, 0, 0, 1);
  graph[2].operation.emplace(Op::kReturn, 64);
  auto project = [&] {
    return native::PlanScalarLocals(graph, roles, abi::Aapcs64::scalar)
        .interface_facts;
  };
  auto scalar = project();
  CHECK(scalar.inputs == 0x82 && scalar.wide_inputs == 2);
  CHECK(scalar.result_register == 0 && scalar.result_bits == 64);
  first.right = 8;  // Indirect result location is not a scalar argument.
  CHECK(!project().result_bits);
  first.right = roles.zero;
  CHECK(project().inputs == 2);
  first.dst = 1;
  CHECK(!project().result_bits);
  first.dst = 0;
  last.left = 1;  // Previous result is overwritten without a use.
  first.right = 9;
  const auto cancelled = native::PlanScalarLocals(graph, roles, abi::Aapcs64::scalar);
  CHECK(cancelled.interface_facts.result_bits == 64 && !cancelled.interface_facts.inputs);
  CHECK(cancelled.constant_result == 0);
  last.distance = 1;  // X1 ^ (X1 << 1) still reads X1.
  const auto dead = native::PlanScalarLocals(graph, roles, abi::Aapcs64::scalar);
  CHECK(dead.interface_facts.result_bits == 64 && dead.interface_facts.inputs == 2);
  CHECK(dead.bindings.size() == graph.size() && dead.bindings[0].dead);
  first.flags = true;
  CHECK(!project().result_bits);
  first.flags = false;
  first.right = roles.zero;
  last.left = 0;
  last.distance = 0;
  last.flags = true;
  CHECK(!project().result_bits);
}

void TestScalarBitDemand() {
  const auto& roles = arm64::kRegisters;
  native::Flow flow;
  flow.graph.resize(6);
  flow.leaders = 3;
  auto& p = flow.graph;
  auto& shift = p[0].operation.emplace(Op::kXor, 64, 0, roles.zero, 1);
  auto& branch = p[1].operation.emplace(Op::kBitSet, 64, 0, 0);
  p[1].target = 4;
  p[2].leader = 2;
  p[2].operation.emplace(Op::kConstant, 32, 0);
  p[3].operation.emplace(Op::kReturn, 64);
  p[4].leader = 1;
  p[4].operation.emplace(Op::kConstant, 32, 0).value = 1;
  p[5].operation.emplace(Op::kReturn, 64);
  std::array<native::Point, 3> linear{};
  auto& mask = linear[1].operation.emplace(Op::kAnd, 64, 0, 0);
  mask.immediate = true;
  linear[2].operation.emplace(Op::kReturn, 64);
  // Push the high-half difference forward independently of the backward
  // solver. A mask and a control test of the same bit must agree.
  for (auto kind : {native::Shift::kLeft, native::Shift::kRight,
                    native::Shift::kArithmetic, native::Shift::kRotate}) {
    shift.shift = kind;
    for (unsigned distance = 0; distance < 64; ++distance) {
      shift.distance = distance;
      linear[0] = p[0];
      constexpr std::uint64_t high = 0xffffffff00000000ull;
      const auto changed = kind == native::Shift::kLeft ? high << distance
                         : kind == native::Shift::kRight ? high >> distance
                         : kind == native::Shift::kRotate ? std::rotr(high, distance)
                         : ~(std::uint64_t{UINT32_MAX} >> distance);
      for (unsigned bit = 0; bit < 64; ++bit) {
        branch.value = bit;
        mask.value = std::uint64_t{1} << bit;
        const auto expected = (changed & mask.value) ? 2u : 0u;
        const auto any = kind == native::Shift::kLeft ? UINT64_MAX << distance
                       : kind == native::Shift::kRight ? UINT64_MAX >> distance
                       : UINT64_MAX;
        const auto live = (any & mask.value) ? 2u : 0u;
        const auto direct = native::PlanScalarLocals(linear, roles, abi::Aapcs64::scalar);
        const auto joined = native::PlanScalarJoins(flow, roles, abi::Aapcs64::scalar);
        // Shifted-in zeros select the narrow fallthrough constant. A live
        // bit still selects two different returns and requires storage.
        CHECK(joined.interface_facts.result_bits == 32);
        CHECK(joined.constant_result.has_value() == !live);
        if (live) CHECK(joined.result_storage_bits == 32);
        else CHECK(*joined.constant_result == 0);
        CHECK(direct.constant_result.has_value() == !live);
        if (!live) CHECK(*direct.constant_result == 0);
        for (const auto* plan : {&direct, &joined}) {
          CHECK(plan->interface_facts.result_bits != 0);
          CHECK(plan->interface_facts.inputs == live);
          CHECK(plan->ignored_inputs == (plan == &joined && !live ? 0 : (2u ^ live)));
          CHECK(plan->interface_facts.wide_inputs == expected);
        }
      }
    }
  }
  // Doubling and squaring both move the first possible contribution
  // of the upper word to bit 33. An independent accumulator does not.
  for (auto kind : {Op::kAdd, Op::kMultiplyAdd, Op::kMultiplySub}) {
    const bool product = kind != Op::kAdd;
    p[0].operation.emplace(kind, 64, 0, 1, 1, 2);
    linear[0] = p[0];
    for (unsigned bit = 0; bit < 64; ++bit) {
      mask.value = std::uint64_t{1} << bit;
      branch.value = bit;
      const auto inputs = product ? 6u : bit ? 2u : 0u;
      const auto wide = (bit >= 33 ? 2u : 0u) | (product && bit >= 32 ? 4u : 0u);
      const auto direct = native::PlanScalarLocals(linear, roles, abi::Aapcs64::scalar);
      const auto joined = native::PlanScalarJoins(flow, roles, abi::Aapcs64::scalar);
      for (const auto* plan : {&direct, &joined}) {
        CHECK(plan->interface_facts.result_bits);
        CHECK(plan->interface_facts.inputs == inputs);
        CHECK(plan->interface_facts.wide_inputs == wide);
      }
    }
  }
  // A self-quotient only exposes bit zero. Conversely x +/- x*x
  // always clears that bit. Exercise both transfers through control edges.
  for (auto kind : {Op::kUDiv, Op::kSDiv, Op::kMultiplyAdd, Op::kMultiplySub}) {
    const bool quotient = kind == Op::kUDiv || kind == Op::kSDiv;
    p[0].operation.emplace(kind, 64, 0, 1, 1, 1);
    linear[0] = p[0];
    for (unsigned bit = 0; bit < 64; ++bit) {
      mask.value = std::uint64_t{1} << bit;
      branch.value = bit;
      const auto direct = native::PlanScalarLocals(linear, roles, abi::Aapcs64::scalar);
      const auto joined = native::PlanScalarJoins(flow, roles, abi::Aapcs64::scalar);
      const bool live = quotient ? bit == 0 : bit != 0;
      for (const auto* plan : {&direct, &joined}) {
        CHECK(plan->interface_facts.result_bits);
        CHECK(plan->interface_facts.inputs == (live ? 2u : 0u));
        CHECK(plan->interface_facts.wide_inputs == (live && (quotient || bit >= 32) ? 2u : 0u));
      }
    }
  }
}

void TestVariableShiftDemand() {
  // Push a single set bit through every possible register shift. If it
  // cannot reach the observation, the count is irrelevant. Keep the count
  // conservatively whenever a one can reach it (including sign fill).
  for (unsigned bits : {32u, 64u}) {
    std::array<native::Point, 4> graph{};
    auto& data = graph[0].operation.emplace(Op::kConstant, bits, 0);
    auto& shift = graph[1].operation.emplace(Op::kLsl, bits, 0, 0, 1);
    auto& mask = graph[2].operation.emplace(Op::kAnd, bits, 0, 0);
    mask.immediate = true;
    graph[3].operation.emplace(Op::kReturn, 64);
    for (auto kind : {Op::kLsl, Op::kLsr, Op::kAsr, Op::kRor}) {
      shift.op = kind;
      for (unsigned source = 0; source < bits; ++source) {
        data.value = std::uint64_t{1} << source;
        std::uint64_t possible = 0, guaranteed = UINT64_MAX;
        for (unsigned n = 0; n < bits; ++n) {
          std::uint64_t shifted;
          if (kind == Op::kLsl)
            shifted = data.value << n;
          else if (kind == Op::kRor)
            shifted = std::uint64_t{1} << ((source + bits - n) % bits);
          else if (kind == Op::kAsr && source + 1 == bits)
            shifted = UINT64_MAX << (source - n);
          else
            shifted = data.value >> n;
          possible |= shifted;
          guaranteed &= shifted;
        }
        for (unsigned bit = 0; bit < bits; ++bit) {
          mask.value = std::uint64_t{1} << bit;
          const auto plan = native::PlanScalarLocals(
              graph, arm64::kRegisters, abi::Aapcs64::scalar);
          // The sign bit of a negative ASR source stays set for every
          // count. A reachable one alone does not imply input dependence.
          const bool varies = (possible ^ guaranteed) & mask.value;
          CHECK(plan.interface_facts.result_bits == bits);
          CHECK(plan.interface_facts.inputs == (varies ? 2u : 0u));
          CHECK(!plan.interface_facts.wide_inputs);
          CHECK(plan.constant_result.has_value() == !varies);
          if (!varies) CHECK(*plan.constant_result == (guaranteed & mask.value));
        }
      }
    }
  }
}

void TestShiftCountMerge() {
  // Both successors demand every data bit, but use distinct shift counts.
  // The second contribution must survive even if the first is already queued.
  native::Flow flow;
  flow.graph.resize(6);
  flow.leaders = 4;
  auto& p = flow.graph;
  auto& data = p[0].operation.emplace(Op::kConstant, 64, 0);
  p[1].operation.emplace(Op::kZero, 32, 0, 2);
  p[1].target = 4;
  p[2].leader = 1;
  p[2].operation.emplace(Op::kLsl, 64, 0, 0, 1);
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 5;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kLsr, 64, 0, 0, 3);
  p[5].leader = 3;
  p[5].operation.emplace(Op::kReturn, 64);
  for (bool swap : {false, true}) {
    if (swap) std::swap(p[2].leader, p[4].leader);
    for (unsigned initial : {0u, 1u}) {
      data.value = initial;
      const auto plan = native::PlanScalarJoins(
          flow, arm64::kRegisters, abi::Aapcs64::scalar);
      CHECK(plan.interface_facts.inputs == (initial ? 0xeu : 0u));
      CHECK(!plan.ignored_inputs);
      if (!initial) CHECK(plan.constant_result == 0);
      CHECK(!plan.interface_facts.wide_inputs);
      CHECK(plan.interface_facts.result_bits == 64);
    }
  }
  // Separate the high and low byte demands. One arm shifts into a
  // discarded region, while the other can still depend on its count.
  flow.graph.resize(8);
  p[1].target = 5;
  p[3].operation.emplace(Op::kAnd, 64, 0, 0);
  p[3].operation->immediate = true;
  p[3].operation->value = 255;
  p[4] = {};
  p[4].operation.emplace(Op::kBranch, 64);
  p[4].target = 7;
  p[5].leader = 2;
  p[5].operation.emplace(Op::kLsr, 64, 0, 0, 3);
  p[6].operation = p[3].operation;
  p[6].operation->value = 0xff00;
  p[7].leader = 3;
  p[7].operation.emplace(Op::kReturn, 64);
  for (bool swap : {false, true}) {
    p[2].leader = swap ? 2 : 1;
    p[5].leader = swap ? 1 : 2;
    for (unsigned value : {0u, 1u, 255u, 256u, 257u, 65536u}) {
      p[0].operation->value = value;
      const auto plan = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
      const auto counts = (value & 255 ? 2u : 0u) | (value >= 256 ? 8u : 0u);
      CHECK(plan.interface_facts.inputs == (value ? 4u | counts : 0u));
      CHECK(plan.ignored_inputs == (value ? 0xau & ~counts : 0u));
      CHECK(plan.interface_facts.result_bits == 64);

      // Both arms now read the same count. Either byte must keep it live,
      // even if the other successor's contribution arrived first.
      p[5].operation->right = 1;
      const auto shared = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
      CHECK(shared.interface_facts.inputs == (value ? 6u : 0u));
      CHECK(!shared.ignored_inputs);
      if (!value) CHECK(plan.constant_result == 0 && shared.constant_result == 0);
      p[5].operation->right = 3;
    }
  }

  // One arm observes only the sign. The other observes either the sign
  // or the next bit. Test both distinct and shared count registers.
  p[0].operation.emplace(Op::kNop, 64);
  for (unsigned bits : {32u, 64u}) {
    p[2].operation.emplace(Op::kAsr, bits, 0, 0, 1);
    p[3].operation->bits = p[6].operation->bits = bits;
    p[3].operation->value = std::uint64_t{1} << (bits - 1);
    for (unsigned reg : {1u, 3u}) {
      p[5].operation.emplace(Op::kAsr, bits, 0, 0, reg);
      for (unsigned offset : {0u, 1u}) {
        p[6].operation->value = p[3].operation->value >> offset;
        const auto plan = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
        const auto live = 5u | (offset << reg);
        CHECK(plan.interface_facts.inputs == live);
        CHECK(plan.ignored_inputs == ((2u | (1u << reg)) & ~live));
        CHECK(plan.interface_facts.wide_inputs == (bits == 64 ? 1u : 0u));
      }
    }
  }
}

void TestScalarPredicateDemand() {
  using Relation = native::IntegerRelation;
  native::Flow flow;
  flow.graph.resize(6);
  flow.leaders = 3;
  auto& p = flow.graph;
  auto& mask = p[0].operation.emplace(Op::kAnd, 64, 0, 1);
  mask.immediate = true;
  auto& branch = p[1].operation.emplace(Op::kCompareBranch, 64, 0, 0, 0);
  branch.immediate = true;
  p[1].target = 4;
  for (unsigned i : {2u, 4u}) {
    p[i].leader = i / 2;
    p[i].operation.emplace(Op::kConstant, 64, 0).value = i;
    p[i + 1].operation.emplace(Op::kReturn, 64);
  }
  auto check = [&](unsigned inputs, unsigned wide) {
    const auto plan = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(plan.interface_facts.result_bits == 64);
    CHECK(plan.interface_facts.inputs == inputs);
    CHECK(plan.interface_facts.wide_inputs == wide);
  };
  branch.unsigned_integer = true;
  branch.relation = Relation::kGreater;
  for (unsigned n = 1; n <= 6; ++n) {
    branch.value = (1u << n) - 1;
    mask.value = branch.value;
    check(0, 0);
    mask.value |= 1u << n;
    check(2, 0);
  }
  mask.value = UINT32_MAX;
  branch.value = 0;
  branch.relation = Relation::kLess;
  check(0, 0);
  branch.unsigned_integer = false;
  check(0, 0);
  mask.value = UINT64_MAX;
  check(2, 2);
  branch.bits = 32;
  check(2, 0);
  branch.immediate = false;
  branch.right = branch.left;
  check(0, 0);
  branch.right = 2;
  check(6, 0);
  branch.left = arm64::kRegisters.zero;
  branch.right = 0;
  branch.relation = Relation::kGreater;
  check(2, 0);
  branch.unsigned_integer = true;
  check(0, 0);
  // Unsigned zero cannot exceed W0. The direct return becomes feasible
  // again when equality is allowed, and must then preserve the high half.
  p[1].target = 5;
  p[4].leader = 0;
  p[4].operation.reset();
  p[5].leader = 2;
  check(0, 0);
  CHECK(native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
            .constant_result == 2);
  branch.relation = Relation::kGreaterEqual;
  check(2, 2);
}

void TestLiveScalarRequirements() {
  native::Flow flow;
  flow.graph.resize(5);
  flow.leaders = 3;
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 32, 0, 1);
  p[0].target = 3;
  p[1].leader = 1;
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 3;
  p[3].leader = 2;
  p[4].operation.emplace(Op::kReturn, 64);
  auto project = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
  };
  for (auto kind : {Op::kSelect, Op::kSelectIncrement, Op::kSelectInvert,
                    Op::kSelectNegate, Op::kAddCarry, Op::kSubCarry}) {
    p[1].operation.emplace(kind, 64, 0, 9, 1);
    p[3].operation.emplace(Op::kConstant, 32, 0);
    const auto plan = project();
    CHECK(plan.bindings.size() == p.size() && plan.bindings[1].dead);
    CHECK(!plan.interface_facts.inputs && !plan.interface_facts.wide_inputs);
    CHECK(plan.interface_facts.result_bits == 32 && plan.constant_result == 0);
    p[1].operation->flags = true;
    CHECK(!project().interface_facts.result_bits);
    p[1].operation->flags = false;
    p[1].operation->left = 1;
    p[3].operation.emplace(Op::kAdd, 32, 0, 0, 1);
    CHECK(!project().interface_facts.result_bits);
  }
  p[1].operation = std::get<native::Operation>(arm64::Baseline(0x910023e0, 0));  // ADD X0,SP,#8
  CHECK(!project().interface_facts.result_bits);
  p[3].operation.emplace(Op::kConstant, 32, 0);
  const auto dead_address = project();
  CHECK(dead_address.bindings.size() == p.size() && dead_address.bindings[1].dead);
  CHECK(dead_address.interface_facts.result_bits == 32 && dead_address.constant_result == 0);
}

void TestCommonScalarReturn() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(7);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kNonzero, 64, 0, 1);
  p[0].target = 4;
  p[1].leader = 2;
  p[1].operation.emplace(Op::kConstant, 32, 0).value = UINT32_MAX;
  auto& increment = p[2].operation.emplace(Op::kAdd, 32, 0, 0);
  increment.immediate = true;
  increment.value = 1;
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 5;
  p[4].leader = 1;
  p[4].operation.emplace(Op::kConstant, 64, 0);
  p[5].leader = 3;
  auto& add = p[5].operation.emplace(Op::kAdd, 64, 0, 0);
  add.immediate = true;
  add.value = 9;
  p[6].operation.emplace(Op::kReturn, 64);
  auto project = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
  };
  const auto common = project();
  CHECK(common.constant_result == 9 && common.interface_facts.result_bits == 64);
  CHECK(!common.interface_facts.inputs);
  p[4].operation->value = 1;
  const auto distinct = project();
  CHECK(!distinct.constant_result && distinct.interface_facts.inputs == 2);
  p[4].operation->value = std::uint64_t{1} << 32;
  CHECK(!project().constant_result);  // Low words agree, full results do not.
  p[4].operation->value = 0;
  p[3].target = 1;  // One arm never returns.
  CHECK(!project().constant_result);
  p[3].target = 5;
  increment.flags = true;
  CHECK(!project().constant_result);
  increment.flags = false;
  p[0].target = 5;  // Direct entry to the suffix carries an unknown result.
  p[4].operation.reset();
  const auto passthrough = project();
  CHECK(!passthrough.constant_result && passthrough.interface_facts.inputs == 3);
}

void TestFeasibleScalarReturns() {
  auto constant = [](const native::Flow& flow) {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
        .constant_result;
  };
  native::Flow flow;
  flow.leaders = 3;
  flow.graph.resize(7);
  auto& p = flow.graph;
  auto& seed = p[0].operation.emplace(Op::kConstant, 64, 0);
  p[1].operation.emplace(Op::kNop, 64);
  auto& guard = p[2].operation.emplace(Op::kZero, 64, 0, 0);
  p[2].target = 5;
  p[3].leader = 1;
  p[3].operation.emplace(Op::kConstant, 32, 0).value = 7;
  p[4].operation.emplace(Op::kReturn, 64);
  p[5].leader = 2;
  constexpr auto high = std::uint64_t{1} << 63;
  constexpr auto taken = high | 11;
  p[5].operation.emplace(Op::kConstant, 64, 0).value = taken;
  p[6].operation.emplace(Op::kReturn, 64);

  // W0 sees zero while X0 sees a set high bit. Check the value, independent
  // of whether the interface retains the wider of the two return definitions.
  seed.value = high;
  for (unsigned width : {32u, 64u}) {
    guard.bits = width;
    guard.op = Op::kZero;
    CHECK(constant(flow) == (width == 32 ? taken : 7));
    guard.op = Op::kNonzero;
    CHECK(constant(flow) == (width == 64 ? taken : 7));
    guard.value = width - 1;
    guard.op = Op::kBitSet;
    CHECK(constant(flow) == (width == 64 ? taken : 7));
    guard.op = Op::kBitClear;
    CHECK(constant(flow) == (width == 32 ? taken : 7));
  }

  guard.value = 0;  // X0 is nonzero, but its low bit is clear.
  CHECK(constant(flow) == taken);
  guard.op = Op::kBitSet;
  CHECK(constant(flow) == 7);

  guard.op = Op::kCompareBranch;
  guard.right = arm64::kRegisters.zero;
  for (unsigned width : {8u, 16u, 32u, 64u}) {
    guard.bits = width;
    seed.value = std::uint64_t{1} << (width - 1);
    guard.relation = native::IntegerRelation::kGreater;
    guard.unsigned_integer = false;
    CHECK(constant(flow) == 7);
    guard.unsigned_integer = true;
    CHECK(constant(flow) == taken);
    guard.right = 1;
    CHECK(!constant(flow));
    guard.right = arm64::kRegisters.zero;
    guard.relation = native::IntegerRelation::kEqual;
    seed.value = width == 64 ? 0 : high;
    CHECK(constant(flow) == taken);
  }
  seed.value = high;
  // An exact X0 says nothing about X1 or the incoming flags.
  guard.op = Op::kNonzero;
  guard.left = 1;
  CHECK(!constant(flow));
  guard.left = 0;
  guard.op = Op::kConditional;
  CHECK(!constant(flow));
  guard.op = Op::kNonzero;
  p[1].operation.emplace(Op::kDataMemoryBarrier, 64);
  CHECK(!constant(flow));
  p[1].operation.emplace(Op::kNop, 64);
  CHECK(constant(flow) == taken);

  // The original graph must be acyclic, even if pruning would hide the loop.
  p[4].operation.emplace(Op::kBranch, 64);
  p[4].target = 3;
  CHECK(!constant(flow));
  seed.value = 0;  // The loop is now the only feasible continuation.
  CHECK(!constant(flow));

  // On a full-width zero edge the incoming return register is proven
  // zero. A word test leaves the other half unconstrained.
  native::Flow zero;
  zero.leaders = 3;
  zero.graph.resize(4);
  auto& z = zero.graph;
  z[0].operation.emplace(Op::kZero, 64, 0, 0);
  z[0].target = 3;
  z[1].leader = 1;
  z[1].operation.emplace(Op::kConstant, 64, 0);
  z[2].operation.emplace(Op::kReturn, 64);
  z[3].leader = 2;
  z[3].operation.emplace(Op::kReturn, 64);
  CHECK(constant(zero) == 0);
  z[0].operation->bits = 32;
  CHECK(!constant(zero));
  z[0].operation->bits = 64;
  z[0].operation->left = 1;
  CHECK(!constant(zero));
  // Even two edges to one target count separately for structural closure.
  z[0].target = 1;
  z[3].operation.reset();
  zero.leaders = 2;
  CHECK(constant(zero) == 0);

  p[4].operation.emplace(Op::kReturn, 64);
  seed.value = 256;
  p[1].operation.emplace(Op::kLsr, 64, 0, 0, 1);
  guard.op = Op::kBitClear;
  guard.value = 8;
  CHECK(!constant(flow));  // A runtime count can move the tested bit.

  // Both edges of an unreachable split must retire at the common return
  // without its constant writes manufacturing reachable values.
  native::Flow nested;
  nested.leaders = 6;
  nested.graph.resize(9);
  auto& q = nested.graph;
  q[0].operation.emplace(Op::kConstant, 64, 0).value = 1;
  q[1].operation.emplace(Op::kNonzero, 64, 0, 0);
  q[1].target = 7;
  q[2].leader = 1;
  q[2].operation.emplace(Op::kZero, 64, 0, 1);
  q[2].target = 5;
  for (unsigned i : {3u, 5u}) {
    q[i].leader = (i + 1) / 2;
    q[i].operation.emplace(Op::kConstant, 64, 0).value = i;
    q[i + 1].operation.emplace(Op::kBranch, 64);
    q[i + 1].target = 8;
  }
  q[7].leader = 4;
  q[7].operation.emplace(Op::kConstant, 64, 0).value = 19;
  q[8].leader = 5;
  q[8].operation.emplace(Op::kReturn, 64);
  CHECK(constant(nested) == 19);
  q[0].operation->value = 0;  // Both distinct inner values now reach the join.
  CHECK(!constant(nested));
}

void TestScalarEdgeFacts() {
  using Relation = native::IntegerRelation;
  constexpr auto zero = arm64::kRegisters.zero;
  native::Flow flow;
  flow.leaders = 3;
  flow.graph.resize(5);
  auto& p = flow.graph;
  auto& guard = p[0].operation.emplace(Op::kCompareBranch, 64, 0, 0, zero);
  p[0].target = 3;
  p[1].leader = 1;
  p[3].leader = 2;
  for (unsigned i : {2u, 4u}) p[i].operation.emplace(Op::kReturn, 64);

  // One arm observes the incoming X0. The other returns a literal.
  enum Edge { kTaken, kFallthrough };
  auto project = [&](Edge edge, const native::Operation& observe, std::uint64_t literal) {
    p[edge == kTaken ? 3 : 1].operation = observe;
    p[edge == kTaken ? 1 : 3].operation.emplace(Op::kConstant, 64, 0).value = literal;
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
        .constant_result;
  };
  const native::Operation original{Op::kNop, 64};
  native::Operation low{Op::kAnd, 64, 0, 0};
  low.immediate = true;
  for (auto relation : {Relation::kEqual, Relation::kNotEqual}) {
    guard.relation = relation;
    const auto equal = relation == Relation::kEqual ? kTaken : kFallthrough;
    const auto unequal = equal == kTaken ? kFallthrough : kTaken;
    for (unsigned bits : {8u, 16u, 32u, 64u}) {
      guard.bits = bits;
      guard.immediate = false;
      guard.value = 0;
      low.value = UINT64_MAX >> (64 - bits);
      CHECK(project(equal, low, 0) == 0);
      CHECK(!project(unequal, low, 0));
      const auto full = project(equal, original, 0);
      CHECK(bits == 64 ? full == 0 : !full);
      if (bits < 64) {
        low.value |= std::uint64_t{1} << bits;
        CHECK(!project(equal, low, 0));  // One untested bit is enough.
      }
      if (bits < 32) continue;  // Narrow comparisons have register operands only.
      guard.immediate = true;
      guard.value = 37;
      low.value = UINT32_MAX;
      CHECK(project(equal, low, 37) == 37);
      CHECK(!project(equal, low, 36));
      const auto unmasked = project(equal, original, 37);
      CHECK(bits == 64 ? unmasked == 37 : !unmasked);
    }
  }
  guard.relation = Relation::kEqual;
  guard.left = 1;  // X1 == 37 does not constrain X0.
  CHECK(!project(kTaken, original, 37));
  guard.left = 0;
  guard.immediate = false;
  guard.right = 1;
  CHECK(!project(kTaken, original, 0));  // X0 == X1, with X1 unknown.

  // Logical shift right by four observes exactly bits 4..63.
  native::Operation shift{Op::kUnsignedField, 64, 0, 0};
  shift.field = {4, 0, 60};
  guard.right = zero;
  guard.immediate = true;
  guard.unsigned_integer = true;
  guard.relation = Relation::kLess;
  guard.value = 16;
  CHECK(project(kTaken, shift, 0) == 0);
  CHECK(!project(kFallthrough, shift, 0));
  guard.value = 17;  // 16 >> 4 is one.
  CHECK(!project(kTaken, shift, 0));
  guard.relation = Relation::kGreater;
  guard.value = 15;
  CHECK(project(kFallthrough, shift, 0) == 0);
  guard.unsigned_integer = false;
  CHECK(!project(kFallthrough, shift, 0));  // Signed X0 <= 15 includes negatives.

  native::Operation sign{Op::kUnsignedField, 64, 0, 0};
  sign.field = {63, 0, 1};
  guard.relation = Relation::kLess;
  guard.value = 0;
  CHECK(project(kTaken, sign, 1) == 1);
  CHECK(project(kFallthrough, sign, 0) == 0);
  guard.immediate = false;
  guard.relation = Relation::kGreaterEqual;
  CHECK(project(kTaken, sign, 0) == 0);
  CHECK(project(kFallthrough, sign, 1) == 1);
  guard.left = zero;
  guard.right = 0;
  guard.relation = Relation::kGreater;  // 0 > X0 reverses the operand order.
  CHECK(project(kTaken, sign, 1) == 1);
  CHECK(project(kFallthrough, sign, 0) == 0);
  sign.field = {62, 0, 2};
  CHECK(!project(kTaken, sign, 3));  // Both 10 and 11 are negative prefixes.
}

void TestChainedScalarFacts() {
  auto constant = [](const native::Flow& flow) {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
        .constant_result;
  };

  // Fall through TBZ and TBNZ only when the two low bits are 01.
  native::Flow chain;
  chain.leaders = 4;
  chain.graph.resize(7);
  auto& p = chain.graph;
  p[0].operation.emplace(Op::kBitClear, 32, 0, 0).value = 0;
  p[0].target = 5;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kNop, 64);
  auto& second = p[2].operation.emplace(Op::kBitSet, 32, 0, 0);
  second.value = 1;
  p[2].target = 5;
  p[3].leader = 2;
  auto& mask = p[3].operation.emplace(Op::kAnd, 64, 0, 0);
  mask.immediate = true;
  mask.value = 3;
  p[4].operation.emplace(Op::kReturn, 64);
  p[5].leader = 3;
  p[5].operation.emplace(Op::kConstant, 64, 0).value = 1;
  p[6].operation.emplace(Op::kReturn, 64);
  CHECK(constant(chain) == 1);
  second.value = 2;
  CHECK(!constant(chain));  // X0 = 3 still falls through.
  second.value = 1;
  second.left = 1;
  CHECK(!constant(chain));  // W1 cannot constrain bit 1 of X0.
  second.left = 0;
  auto& overwrite = p[1].operation.emplace(Op::kAdd, 64, 0, 1);
  overwrite.immediate = true;
  overwrite.value = 1;
  CHECK(!constant(chain));  // The first guard tested the previous X0.

  // An unknown W0 definition clears X0[63:32]. The same X0 arithmetic
  // leaves those bits unknown, including on a path through a W0 guard.
  second.value = 63;
  second.bits = 64;
  second.op = Op::kBitClear;
  overwrite.bits = 32;
  CHECK(constant(chain) == 1);
  overwrite.bits = 64;
  CHECK(!constant(chain));

  // Join two possible X0 values before TBZ. Both 1 and 3 are odd.
  native::Flow join;
  join.leaders = 6;
  join.graph.resize(9);
  auto& q = join.graph;
  q[0].operation.emplace(Op::kZero, 64, 0, 1);
  q[0].target = 3;
  q[1].leader = 1;
  q[1].operation.emplace(Op::kConstant, 64, 0).value = 1;
  q[2].operation.emplace(Op::kBranch, 64);
  q[2].target = 4;
  q[3].leader = 2;
  auto& other = q[3].operation.emplace(Op::kConstant, 64, 0);
  other.value = 3;
  q[4].leader = 3;
  q[4].operation.emplace(Op::kBitClear, 32, 0, 0).value = 0;
  q[4].target = 7;
  q[5].leader = 4;
  q[5].operation.emplace(Op::kConstant, 64, 0).value = 11;
  q[6].operation.emplace(Op::kReturn, 64);
  q[7].leader = 5;
  q[7].operation.emplace(Op::kConstant, 64, 0).value = 23;
  q[8].operation.emplace(Op::kReturn, 64);
  CHECK(constant(join) == 11);
  other.value = 2;
  CHECK(!constant(join));

  // Expose all bits on the taken edge so backward demand alone cannot
  // discard the differing bit before the join.
  q[7].operation.emplace(Op::kNop, 64);
  CHECK(!constant(join));
  other.value = 3;
  CHECK(constant(join) == 11);
}

void TestPartialScalarTransfers() {
  native::Flow flow;
  flow.leaders = 3;
  flow.graph.resize(7);
  auto& p = flow.graph;
  auto& seed = p[0].operation.emplace(Op::kAnd, 64, 0, 1);
  seed.immediate = true;
  seed.value = 0xff;
  p[1].operation.emplace(Op::kNop, 64);
  auto& branch = p[2].operation.emplace(Op::kBitSet, 64, 0, 0);
  p[2].target = 5;
  p[3].leader = 1;
  p[3].operation.emplace(Op::kConstant, 64, 0).value = 7;
  p[4].operation.emplace(Op::kReturn, 64);
  p[5].leader = 2;
  p[5].operation.emplace(Op::kConstant, 64, 0).value = 8;
  p[6].operation.emplace(Op::kReturn, 64);
  auto result = [&](unsigned bit) {
    branch.value = bit;
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
        .constant_result;
  };

  // AND X0,X1,#0xff clears bit 9 without determining the low byte.
  CHECK(result(9) == 7);
  CHECK(!result(7));
  auto& force = p[1].operation.emplace(Op::kOr, 64, 0, 0);
  force.immediate = true;
  force.value = 1u << 5;
  CHECK(result(5) == 8);
  CHECK(result(9) == 7);
  CHECK(!result(4));

  // EOR flips a known zero, but two unrelated unknown bits need not agree.
  force.op = Op::kXor;
  force.value = 1u << 9;
  CHECK(result(9) == 8);
  CHECK(!result(7));
  p[1].operation.emplace(Op::kXor, 64, 0, 0, 2);
  CHECK(!result(7));
  CHECK(!result(9));  // Even the cleared bit now depends on X2.

  // ORR X0,X1,#0x200 fixes only bit 9. Track its new position and
  // verify that the neighboring bit remains unknown after each transfer.
  seed.op = Op::kOr;
  seed.value = 1u << 9;
  p[1].operation.emplace(Op::kRbit, 64, 0, 0);
  CHECK(result(54) == 8);
  CHECK(!result(55));
  p[1].operation.emplace(Op::kRev, 64, 0, 0);
  CHECK(result(49) == 8);  // Byte 1 moves to byte 6, bit 1 within the byte.
  CHECK(!result(48));
  auto& shift = p[1].operation.emplace(Op::kUnsignedField, 64, 0, 0);
  shift.field = {4, 0, 60};  // LSR X0,X0,#4
  CHECK(result(5) == 8);
  CHECK(!result(6));
  CHECK(result(60) == 7);  // Zero fill begins at bit 60.
  CHECK(!result(59));

  // Only the low five bits of the count are fixed. A word shift
  // by 31 moves bit 0 to bit 31, whereas X0 may shift by 31 or 63.
  seed.op = Op::kOr;
  seed.value = 31;
  p[1].operation.emplace(Op::kLsl, 32, 0, 0, 0);
  CHECK(result(31) == 8);
  CHECK(result(32) == 7);
  p[1].operation.emplace(Op::kLsl, 64, 0, 0, 0);
  CHECK(!result(31));
  CHECK(result(30) == 7);

  for (auto kind : {Op::kAdd, Op::kSub}) {
    const bool add = kind == Op::kAdd;
    // Increment a low byte of ones or decrement a low byte of zeros.
    // Carry or borrow reaches bit 8, whose original value is unknown.
    seed.op = add ? Op::kOr : Op::kAnd;
    seed.value = add ? 0xff : ~std::uint64_t{0xff};
    auto& step = p[1].operation.emplace(kind, 64, 0, 0);
    step.immediate = true;
    step.value = 1;
    CHECK(result(7) == (add ? 7 : 8));
    CHECK(!result(8));

    // With an unknown low byte, even a known zero at bit 8 can change.
    seed.op = Op::kAnd;
    seed.value = 0xff;
    CHECK(!result(8));

    // X2 is independent of X1. Its shifted low zeros preserve bit 7,
    // but X2[0] can toggle bit 8 despite the known one on the left.
    seed.op = Op::kOr;
    seed.value = 0x1ff;
    auto& shifted = p[1].operation.emplace(kind, 64, 0, 0, 2);
    shifted.shift = native::Shift::kLeft;
    shifted.distance = 8;
    CHECK(result(7) == 8);
    CHECK(!result(8));

    // W0 wraps to zero or UINT32_MAX and clears the high half of X0.
    // The same arithmetic on X0 still depends on X1[32].
    seed.op = add ? Op::kOr : Op::kAnd;
    seed.value = add ? UINT32_MAX : UINT64_MAX ^ UINT32_MAX;
    auto& wrap = p[1].operation.emplace(kind, 32, 0, 0);
    wrap.immediate = true;
    wrap.value = 1;
    CHECK(result(31) == (add ? 7 : 8));
    CHECK(result(32) == 7);
    wrap.bits = 64;
    CHECK(!result(32));
  }

  // A four-bit input plus one is below 32, but can equal 16. The
  // comparison consumes the partial result before any join.
  seed.op = Op::kAnd;
  seed.value = 15;
  auto& increment = p[1].operation.emplace(Op::kAdd, 64, 0, 0);
  increment.immediate = true;
  increment.value = 1;
  branch.op = Op::kCompareBranch;
  branch.immediate = true;
  branch.unsigned_integer = true;
  branch.relation = native::IntegerRelation::kLess;
  CHECK(result(32) == 8);
  CHECK(!result(16));
  branch.bits = 8;
  seed.value = 127;
  branch.unsigned_integer = false;
  CHECK(!result(0));  // 127 + 1 sets the byte sign bit.
  seed.value = 63;
  CHECK(result(0) == 7);
}

void TestScalarJoinMasks() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(6);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 32, 0, 1);
  p[0].target = 3;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kConstant, 64, 0);
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  auto& alternate = p[3].operation.emplace(Op::kConstant, 64, 0);
  p[4].leader = 3;
  auto& mask = p[4].operation.emplace(Op::kAnd, 64, 0, 0);
  mask.immediate = true;
  p[5].operation.emplace(Op::kReturn, 64);
  for (unsigned bit = 0; bit < 64; ++bit) {
    mask.value = std::uint64_t{1} << bit;
    for (const auto other : {mask.value, ~mask.value}) {
      alternate.value = other;
      const auto plan = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
      CHECK(plan.interface_facts.result_bits == 64);
      if (other & mask.value) {
        CHECK(!plan.constant_result && plan.interface_facts.inputs == 2);
      } else {
        CHECK(plan.constant_result == 0 && !plan.interface_facts.inputs);
      }
    }
  }
}

void TestJoinedScalarComputation() {
  auto analyze = [](const native::Flow& flow) {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
  };
  auto check = [&](const native::Flow& flow, unsigned bits, unsigned inputs,
                   unsigned wide, unsigned outputs) {
    const auto plan = analyze(flow);
    CHECK(!plan.interface_facts.result_bits);
    CHECK(plan.computation.result_register == 0 && plan.computation.result_bits == bits);
    CHECK(plan.computation.inputs == inputs && plan.computation.wide_inputs == wide);
    CHECK(plan.extra_outputs == outputs);
    CHECK(plan.result_storage_bits == ((wide & 1u) ? 64u : bits));
    CHECK(plan.local_outputs == outputs);
    CHECK(!(plan.wide_local_outputs & ~plan.local_outputs));
    return plan.wide_local_outputs;
  };

  // Both definitions read their own entry values. Each can initialize a
  // constant local when it runs once and dominates all exits.
  native::Flow entry;
  entry.leaders = 3;
  entry.graph.resize(5);
  auto& e = entry.graph;
  e[0].operation.emplace(Op::kAdd, 64, 0, 0, 2);
  auto& step = e[1].operation.emplace(Op::kSub, 32, 1, 1);
  step.immediate = true;
  step.value = 1;
  e[2].operation.emplace(Op::kZero, 32, 0, 1);
  e[2].target = 4;
  e[3].leader = 1;
  e[3].operation.emplace(Op::kNop, 64);
  e[4].leader = 2;
  e[4].operation.emplace(Op::kReturn, 64);
  auto check_entry = [&](unsigned constants) {
    const auto plan = analyze(entry);
    CHECK(!plan.interface_facts.result_bits && plan.computation.result_bits == 64);
    CHECK(plan.computation.inputs == 7 && plan.computation.wide_inputs == 5);
    CHECK(plan.entry_constants == constants);
    CHECK(plan.result_storage_bits == 64 && plan.extra_outputs == 2);
    CHECK(plan.local_outputs == 2 && !plan.wide_local_outputs);
  };
  check_entry(3);

  // Both W1 definitions reach the return Phi, one on each edge.
  e[3].operation.emplace(Op::kAdd, 32, 1, 1, 2);
  check_entry(1);
  // A single X0 write on the fallthrough path cannot initialize the
  // output on the bypass path. W1 still has a single entry definition.
  e[3].operation = e[0].operation;
  e[0].operation.emplace(Op::kNop, 64);
  check_entry(2);
  // The same entry writes can execute repeatedly with a backedge to entry.
  e[0].operation = e[3].operation;
  e[3].operation.emplace(Op::kBranch, 64);
  e[3].target = 0;
  check_entry(0);

  native::Flow diamond;
  diamond.leaders = 4;
  diamond.graph.resize(6);
  auto& p = diamond.graph;
  p[0].operation.emplace(Op::kZero, 32, 0, 2);
  p[0].target = 3;
  p[1].leader = 1;
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  p[4].leader = 3;
  p[5].operation.emplace(Op::kReturn, 64);
  auto reject = [&] {
    const auto plan = analyze(diamond);
    CHECK(!plan.computation.result_bits && !plan.extra_outputs);
    CHECK(!plan.interface_facts.result_bits);
  };
  for (unsigned reg : {9u, 1u}) {
    // Both arms define the operand of the joined add. Only registers 2..4
    // are read at entry, and the predicate always reads W2.
    for (unsigned width : {64u, 32u}) {
      auto& plus = p[1].operation.emplace(Op::kAdd, width, reg, 3);
      plus.immediate = true;
      plus.value = 1;
      auto& minus = p[3].operation.emplace(Op::kSub, width, reg, 3);
      minus.immediate = true;
      minus.value = 1;
      p[4].operation.emplace(Op::kAdd, width, 0, reg, 4);
      const auto wide = check(diamond, width, 0x1c, width == 64 ? 0x18 : 0, 1u << reg);
      CHECK(wide == (width == 64 ? 1u << reg : 0u));
    }

    // A single X write must keep the merged local wide even if W0 only
    // consumes its low half. The full extra output is still observable.
    p[3].operation->bits = 64;
    CHECK(check(diamond, 32, 0x1c, 0x08, 1u << reg) == (1u << reg));

    // The taken arm preserves the entire entry register, even though
    // the joined arithmetic only reads its low word.
    p[3].operation.emplace(Op::kNop, 64);
    if (reg == 1)
      check(diamond, 32, 0x1e, 0x02, 0x02);
    else
      reject();
  }

  // Both paths preserve X0. X2 is visible at RET and feeds X1 locally.
  {
    auto leaf = diamond;
    auto& g = leaf.graph;
    g[0].operation.emplace(Op::kZero, 64, 0, 3);
    g[1].operation.emplace(Op::kAdd, 32, 2, 0, 4);
    g[3].operation.emplace(Op::kSub, 64, 2, 0, 4);
    g[4].operation.emplace(Op::kAnd, 64, 1, 2, 5);
    auto check_state = [&](bool bypass) {
      const auto plan = analyze(leaf);
      CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
      CHECK(!plan.extra_outputs);
      const auto& b = plan.bindings;
      CHECK(b.size() == g.size());
      const auto name = bypass ? 2u : 4u;
      CHECK(b[1].destination == name && b[1].write_state && b[4].left == name);
      CHECK(b[1].entry_value == bypass && !b[3].entry_value);
      CHECK(b[3].destination == (bypass ? 0u : name) && b[3].write_state == !bypass);
      CHECK(!b[4].write_state);
    };
    check_state(false);
    g[3].operation.emplace(Op::kNop, 64);
    check_state(true);

    // A store with an unknown width remains a hard barrier.
    g[3].operation.emplace(Op::kStore, 64, 0, 4);
    const auto plan = analyze(leaf);
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
    CHECK(!plan.extra_outputs);
    for (const auto& binding : plan.bindings) CHECK(!binding.write_state);
  }

  // X8 prevents an ABI helper. Both arms still commit X2 to state and
  // share a local for the joined read, owned by the wider definition.
  {
    auto leaf = diamond;
    auto& g = leaf.graph;
    g[0].operation.emplace(Op::kZero, 64, 0, 1);
    g[1].operation.emplace(Op::kAdd, 32, 2, 8, 1);
    g[3].operation.emplace(Op::kSub, 64, 2, 8, 1);
    g[4].operation.emplace(Op::kAnd, 64, 0, 2, 0);
    auto state_plan = [&] {
      auto plan = analyze(leaf);
      CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
      CHECK(!plan.extra_outputs);
      return plan;
    };
    for (unsigned wide_site : {3u, 1u}) {
      g[1].operation->bits = wide_site == 1 ? 64 : 32;
      g[3].operation->bits = wide_site == 3 ? 64 : 32;
      const auto plan = state_plan();
      const auto& b = plan.bindings;
      CHECK(b.size() == g.size());
      CHECK(b[1].destination == wide_site + 1 && b[3].destination == b[1].destination);
      CHECK(!b[1].entry_value && !b[3].entry_value);
      CHECK(b[1].write_state && b[3].write_state && b[4].left == b[1].destination);
    }

    // Even a W2 definition shares a name with the full entry X2 carried
    // by the taken edge. Only the fallthrough writes architectural state.
    g[3].operation.emplace(Op::kNop, 64);
    for (unsigned bits : {32u, 64u}) {
      g[1].operation->bits = bits;
      const auto plan = state_plan();
      const auto& b = plan.bindings;
      CHECK(b.size() == g.size());
      CHECK(b[1].destination == 2 && b[1].entry_value && b[1].write_state);
      CHECK(!b[3].destination && !b[3].write_state);
      CHECK(b[4].left == b[1].destination);
    }

    // Opposite arms bypass X1 and X2. Their unknown entry values must
    // initialize distinct locals, both consumed by the same 64-bit AND.
    {
      auto split = leaf;
      auto& s = split.graph;
      s[0].operation.emplace(Op::kZero, 64, 0, 0);
      s[1].operation.emplace(Op::kAdd, 32, 2, 8, 0);
      s[3].operation.emplace(Op::kSub, 64, 1, 8, 0);
      s[4].operation.emplace(Op::kAnd, 64, 0, 2, 1);
      const auto plan = analyze(split);
      CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
      CHECK(!plan.extra_outputs);
      const auto& b = plan.bindings;
      CHECK(b.size() == s.size());
      CHECK(b[1].destination == 2 && b[1].entry_value && b[1].write_state);
      CHECK(b[3].destination == 4 && b[3].entry_value && b[3].write_state);
      CHECK(b[4].left == b[1].destination && b[4].right == b[3].destination);
    }

    auto no_shared_read = [&] {
      const auto plan = state_plan();
      const auto& b = plan.bindings;
      if (b.empty()) return;
      CHECK(b.size() == g.size());
      const auto taken = g[0].target;
      CHECK(!b[1].destination && !b[taken].destination && !b[taken + 1].left);
    };
    g[3].operation.emplace(Op::kSub, 32, 2, 8, 1).flags = true;
    // The taken SUBS owns NZCV. Its narrow result still reaches the
    // same full-width X2 join as the other arm, without becoming pure.
    {
      const auto flagged = state_plan();
      const auto& b = flagged.bindings;
      CHECK(b.size() == g.size());
      CHECK(b[1].destination == 2 && b[3].destination == 2 && b[4].left == 2);
      CHECK(b[1].write_state && b[3].write_state && !b[3].dead && !b[3].inline_next);
    }
    g[3].operation->flags = false;
    // Keep both definitions intact, inserting an unknown-width store.
    g.insert(g.begin() + 2, native::Point{});
    g[0].target = 4;
    g[3].target = 5;
    g[2].operation.emplace(Op::kStore, 64, 0, 1);
    no_shared_read();
  }

  // Overwrite X9 after the join so only the masked use of its Phi can
  // demand bits of the shifted input. The other arm supplies both low bits.
  auto masked = diamond;
  auto& m = masked.graph;
  m.resize(7);
  constexpr auto zero = arm64::kRegisters.zero;
  auto& shift = m[1].operation.emplace(Op::kOr, 64, 9, zero, 0);
  shift.shift = native::Shift::kLeft;
  shift.distance = 32;
  m[3].operation.emplace(Op::kConstant, 64, 9).value = 3;
  auto& mask = m[4].operation.emplace(Op::kAnd, 64, 0, 9);
  mask.immediate = true;
  mask.value = 1;
  auto& publish = m[5].operation.emplace(Op::kAdd, 32, 9, 0);
  publish.immediate = true;
  publish.value = 1;
  m[6].operation.emplace(Op::kReturn, 64);
  auto demand = [&](unsigned inputs, unsigned wide, unsigned ignored, unsigned outputs) {
    const auto plan = analyze(masked);
    CHECK(!plan.interface_facts.result_bits && plan.extra_outputs == outputs);
    CHECK(plan.computation.result_register == 0 && plan.computation.result_bits == 64);
    CHECK(plan.computation.inputs == inputs && plan.computation.wide_inputs == wide);
    CHECK(plan.ignored_inputs == ignored);
  };
  constexpr unsigned x9 = 1u << 9;
  demand(4, 0, 1, x9);  // Bit zero of X0 << 32 is independent of X0.
  shift.shift = native::Shift::kRight;
  for (unsigned bits : {1u, 8u, 16u, 32u}) {
    shift.distance = bits - 1;
    const auto projection = analyze(masked);
    CHECK(projection.computation.inputs == 5);
    CHECK(projection.computation.RequiredWidth(0) == bits);
    CHECK(projection.computation.RequiredWidth(2) == 32);
  }
  shift.distance = 31;
  demand(5, 0, 0, x9);  // Bit 31 still fits in W0.
  mask.value = 2;
  demand(5, 1, 0, x9);  // The adjacent bit requires X0[32].

  // Feed X9 back through the shift. A single pass needs only X0[1],
  // but after 32 iterations the same low-bit observation needs X0[32].
  masked.leaders = 3;
  m[0].operation.emplace(Op::kOr, 64, 9, zero, 0);
  m[0].target = 0;
  shift.right = 9;
  shift.distance = 1;
  auto& count = m[2].operation.emplace(Op::kSub, 32, 2, 2);
  count.immediate = true;
  count.value = 1;
  m[2].target = 0;
  m[3].leader = 0;
  m[3].operation.emplace(Op::kNonzero, 32, 0, 2);
  m[3].target = 1;
  m[4].leader = 2;
  mask.value = 1;
  demand(5, 1, 0, x9 | 4);
  shift.bits = 32;  // No iteration can observe the original high half.
  demand(5, 0, 0, x9 | 4);

  // The join selects W3 + 1 or the incoming X1. Updating W1 after the
  // join cuts off the entry high bits before the full-width add and export.
  auto joined = diamond;
  auto& r = joined.graph;
  r.resize(7);
  auto& update = r[4].operation.emplace(Op::kAdd, 32, 1, 1);
  update.immediate = true;
  update.value = 1;
  r[5].operation.emplace(Op::kAdd, 64, 0, 1, 4);
  r[6].operation.emplace(Op::kReturn, 64);
  check(joined, 64, 0x1e, 0x10, 0x02);
  update.bits = 64;
  check(joined, 64, 0x1e, 0x12, 0x02);
  // Without the update, even a narrow consumer cannot hide the bypass
  // path's obligation to publish the original X1.
  r[4].operation.emplace(Op::kNop, 64);
  r[5].operation.emplace(Op::kAdd, 64, 0, 4, 1).right_extension.width = 32;
  check(joined, 64, 0x1e, 0x12, 0x02);

  // Bit 63 of the incoming X0 requires wide storage. Both arms replace
  // it with a W0 definition before the join and the observable X1 write.
  auto returns = diamond;
  auto& arms = returns.graph;
  arms[0].operation.emplace(Op::kBitSet, 64, 0, 0).value = 63;
  arms[1].operation.emplace(Op::kConstant, 32, 0).value = 7;
  arms[3].operation.emplace(Op::kConstant, 32, 0).value = 11;
  arms[4].operation.emplace(Op::kAdd, 64, 1, 0, 2);
  check(returns, 32, 0x05, 0x05, 0x02);
  // A wide definition or the untouched entry value can reach this same Phi.
  arms[3].operation.emplace(Op::kConstant, 64, 0).value = std::uint64_t{1} << 40;
  check(returns, 64, 0x05, 0x05, 0x02);
  arms[3].operation.emplace(Op::kNop, 64);
  check(returns, 64, 0x05, 0x05, 0x02);

  // Start from the valid partial X1 case so each effect alone blocks export.
  p[1].operation->flags = true;
  reject();
  p[1].operation->flags = false;
  p[3].operation.emplace(Op::kCall, 64).value = 64;
  diamond.calls = {3};
  reject();

  // A zero-trip loop returns the original X0 and X1. Each backedge
  // supplies both updated values to the next iteration.
  native::Flow loop;
  loop.leaders = 3;
  loop.graph.resize(5);
  auto& q = loop.graph;
  q[0].operation.emplace(Op::kZero, 64, 0, 1);
  q[0].target = 4;
  q[1].leader = 1;
  q[1].operation.emplace(Op::kAdd, 64, 0, 0, 1);
  auto& decrement = q[2].operation.emplace(Op::kSub, 64, 1, 1);
  decrement.immediate = true;
  decrement.value = 1;
  q[3].operation.emplace(Op::kNonzero, 64, 0, 1);
  q[3].target = 1;
  q[4].leader = 2;
  q[4].operation.emplace(Op::kReturn, 64);
  check(loop, 64, 0x03, 0x03, 0x02);

  // Enter the loop unconditionally. Only SUB W1,W1,#1 consumes the
  // entry value through the header Phi. CBNZ X1 sees the new definition.
  q[0].operation.emplace(Op::kBranch, 64);
  q[0].target = 1;
  q[1].operation->right = 3;
  decrement.bits = 32;
  check(loop, 64, 0x0b, 0x09, 0x02);
  decrement.bits = 64;
  check(loop, 64, 0x0b, 0x0b, 0x02);
  // Restore a zero-trip path without introducing a wide read of X1.
  decrement.bits = 32;
  q[0].operation.emplace(Op::kZero, 32, 0, 2);
  q[0].target = 4;
  check(loop, 64, 0x0f, 0x0b, 0x02);

  // X1 accumulates all 64 bits of X0 on the first iteration. Only the
  // decremented W0 can reach RET unless the entry bypass is enabled.
  q[0].operation.emplace(Op::kBranch, 64);
  q[0].target = 1;
  q[1].operation.emplace(Op::kAdd, 64, 1, 1, 0);
  auto& next = q[2].operation.emplace(Op::kSub, 32, 0, 0);
  next.immediate = true;
  next.value = 1;
  q[3].operation.emplace(Op::kNonzero, 32, 0, 0);
  check(loop, 32, 0x03, 0x03, 0x02);
  q[0].operation.emplace(Op::kZero, 32, 0, 2);
  q[0].target = 4;
  check(loop, 64, 0x07, 0x03, 0x02);
}

void TestScalarTailContract() {
  native::Flow flow;
  flow.graph.resize(4);
  flow.leaders = 3;
  flow.calls = {1, 3};
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 32, 0, 1);
  p[0].target = 2;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kTailCall, 64);
  p[2].leader = 2;
  p[2].operation.emplace(Op::kConstant, 32, 0);
  auto& last = p[3].operation.emplace(Op::kTailCall, 64);
  std::vector<native::ScalarCall> tails{{1, {1, 0, 0, 32}}, {3, {5, 5, 0, 64}}};
  auto project = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar, tails);
  };
  const auto facts = project().interface_facts;
  CHECK(facts.inputs == 7 && facts.wide_inputs == 4 && facts.result_bits == 64);
  auto mixed = [&](unsigned inputs, unsigned wide, unsigned outputs) {
    const auto plan = project();
    CHECK(!plan.interface_facts.result_bits);
    CHECK(plan.computation.result_register == 0 && plan.computation.result_bits == 64);
    CHECK(plan.computation.inputs == inputs && plan.computation.wide_inputs == wide);
    CHECK(plan.extra_outputs == outputs);
  };
  auto reject = [&] {
    const auto plan = project();
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
    CHECK(!plan.extra_outputs);
  };

  // Only W1 is tested, but the second tail must preserve the entire X1
  // when the first tail publishes it. X2 is already a wide input.
  tails[0].extra_outputs = 2;
  mixed(7, 6, 2);
  tails[1].extra_outputs = 4;
  mixed(7, 6, 6);
  tails[0].extra_outputs = 0;
  mixed(7, 4, 4);
  // Neither tail reads X3. It becomes an input only when one exit omits it.
  tails[1].extra_outputs = 8;
  mixed(15, 12, 8);
  tails[0].extra_outputs = 8;
  mixed(7, 4, 8);

  last.register_target = true;
  reject();
  last.register_target = false;
  last.relocated_call = true;
  reject();
  last.relocated_call = false;
  for (auto invalid : {1u, 1u << arm64::kRegisters.zero}) {
    // Neither the primary result nor the zero register is an extra output.
    tails[0].extra_outputs = tails[1].extra_outputs = invalid;
    reject();
  }
  tails[0].extra_outputs = 0;
  tails[1].extra_outputs = 1u << 9;
  reject();  // Preserving X9 on the other exit would require a non-ABI input.
  tails[1].extra_outputs = 0;
  last.register_target = true;
  reject();
  last.register_target = false;
  last.relocated_call = true;
  reject();
  last.relocated_call = false;
  std::swap(tails[0], tails[1]);
  reject();
  std::swap(tails[0], tails[1]);
  tails[1].scalar.wide_inputs |= 2;
  reject();
  tails[1].scalar.wide_inputs = 5;
  tails[1].scalar.result_register = 1;
  reject();
  tails.pop_back();
  reject();

  // A full-width X2 preparation only needs low input bits when both
  // tails replace X2 and its sole consumer reads W2.
  auto& prepare = p[2].operation.emplace(Op::kAdd, 64, 2, 3);
  prepare.immediate = true;
  prepare.value = 1;
  tails[0].extra_outputs = 4;
  tails.push_back({3, {5, 1, 0, 64}, 4});
  mixed(11, 1, 4);
  tails[1].scalar.wide_inputs = 5;
  mixed(11, 9, 4);
  tails[1].scalar.wide_inputs = 1;
  tails[1].extra_outputs = 0;
  mixed(11, 9, 4);  // The second tail now publishes the prepared X2.

  // The second callee reads all of X0 but neither tail returns its old
  // value. Only their return contracts determine the wrapper's result.
  tails[1].scalar.result_bits = 32;
  const auto forwarded = project();
  CHECK(forwarded.computation.result_bits == 32 && !forwarded.result_storage_bits);
  CHECK(forwarded.local_outputs == 4 && forwarded.wide_local_outputs == 4);
  CHECK(forwarded.computation.wide_inputs == 9 && forwarded.extra_outputs == 4);
  tails[0].scalar.result_bits = 64;
  mixed(11, 9, 4);

  // One path returns X0 unchanged after updating W1. The other forwards
  // X0 to a worker that replaces X1. Neither path needs mutable X0 storage.
  flow.calls = {1};
  tails.resize(1);
  tails[0].scalar = {1, 1, 0, 64};
  tails[0].extra_outputs = 2;
  p[0].operation.emplace(Op::kZero, 32, 0, 2);
  auto& write = p[2].operation.emplace(Op::kAdd, 32, 1, 3);
  write.immediate = true;
  write.value = 1;
  p[3].operation.emplace(Op::kReturn, 64);
  auto passthrough = [&](unsigned inputs, unsigned wide, unsigned local_widths) {
    const auto plan = project();
    CHECK(!plan.interface_facts.result_bits && !plan.result_storage_bits);
    CHECK(plan.computation.result_register == 0 && plan.computation.result_bits == 64);
    CHECK(plan.computation.inputs == inputs && plan.computation.wide_inputs == wide);
    CHECK(plan.extra_outputs == 2 && plan.local_outputs == 2);
    CHECK(plan.wide_local_outputs == local_widths);
  };
  passthrough(0x0d, 0x01, 0);
  write.bits = 64;
  passthrough(0x0d, 0x09, 2);
  // A worker that leaves X1 untouched exposes its full entry value,
  // even though the ordinary return only publishes a W1 write.
  write.bits = 32;
  tails[0].extra_outputs = 0;
  passthrough(0x0f, 0x03, 2);

  // Both exits read an unchanged argument. A narrow leaf cannot hide
  // the high bits observed by the other exit.
  std::array<native::Point, 2> leaf{};
  auto& select = leaf[0].operation.emplace(Op::kAnd, 64, 0, 7);
  select.immediate = true;
  select.value = 1;
  leaf[1].operation.emplace(Op::kReturn, 64);
  const auto contract = [&] {
    return native::PlanScalarLocals(leaf, arm64::kRegisters, abi::Aapcs64::scalar).interface_facts;
  };
  flow.calls = {1, 3};
  p[2].operation.emplace(Op::kNop, 64);
  p[3].operation.emplace(Op::kTailCall, 64);
  tails = {{1, contract()}, {3, contract()}};
  CHECK(project().interface_facts.RequiredWidth(7) == 1);
  select.value = 0xffff;
  tails[1].scalar = contract();
  CHECK(project().interface_facts.RequiredWidth(7) == 16);
  tails[1].scalar = {128, 128, 0, 64};
  CHECK(project().interface_facts.RequiredWidth(7) == 64);

  // Keep the final X1 write in a multi-output wrapper. Only the X0
  // consumed by its terminal helper can use the reduced demand.
  flow.calls = {2};
  flow.leaders = 1;
  p.clear();
  p.resize(3);
  p[0].operation.emplace(Op::kConstant, 64, 1).value = 42;
  auto& shift = p[1].operation.emplace(Op::kOr, 64, 0, arm64::kRegisters.zero, 2);
  shift.shift = native::Shift::kRight;
  shift.distance = 31;
  p[2].operation.emplace(Op::kTailCall, 64);
  select.left = 0;
  select.value = 1;
  tails = {{2, contract()}};
  mixed(4, 0, 2);
  shift.distance = 7;
  CHECK(project().computation.RequiredWidth(2) == 8);
  shift.distance = 32;
  mixed(4, 4, 2);
}

void TestFrameSlots() {
  std::array<native::Point, 4> graph{};
  const auto& roles = arm64::kRegisters;
  for (unsigned bits : {8u, 16u, 32u, 64u}) {
    for (unsigned i = 0; i < graph.size(); ++i) {
      auto& op = graph[i].operation.emplace(i % 2 ? Op::kLoad : Op::kStore,
                                            bits == 64 ? 64 : 32, i, roles.zero);
      op.memory.stack = true;
      op.memory.bits = bits;
    }
    const ir::MemoryRange range{-16, -16 + static_cast<int>(bits / 8)};
    const auto plan = native::PlanFrameSlots(
        graph, roles, {{3, range}, {1, range}, {2, range}, {0, range}});
    CHECK(plan.slots.size() == 1 && plan.accesses.size() == graph.size());
    const auto& slot = plan.slots.front();
    CHECK(slot.offset == -16 && slot.bits == bits && slot.loads == 2 && slot.stores == 2);
    for (unsigned i = 0; i < graph.size(); ++i) CHECK(plan.accesses[i].site == i);
  }

  // Two complete 64-bit slots are adjacent. A partial overlap invalidates both.
  const ir::MemoryRange first{-16, -8}, second{-8, 0}, overlap{-12, -4};
  auto pair = [&](ir::MemoryRange other) {
    return native::PlanFrameSlots(graph, roles, {{0, first}, {1, first}, {2, other}, {3, other}});
  };
  CHECK(pair(second).slots.size() == 2);
  // Even an envelope exactly one slot wide is not a definite store.
  // Its other alternative must not authorize ignoring the whole site.
  native::FrameAccess possible{0, first};
  possible.possible_store = true;
  const auto uncertain = native::PlanFrameSlots(
      graph, roles, {possible, {1, first}, {2, second}, {3, second}});
  CHECK(uncertain.slots.size() == 1 && uncertain.slots.front().offset == second.begin);
  CHECK(uncertain.isolated_stores.empty());
  const auto both = native::PlanFrameSlots(
      graph, roles, {possible, {1, first}, {.site = 0, .range = second, .possible_store = true},
                     {2, second}, {3, second}});
  CHECK(both.slots.empty() && both.isolated_stores.empty());
  // Address order is the reverse of site order. A write-only frame has
  // no retained origins and therefore no exclusion index to query.
  const auto stores = native::PlanFrameSlots(graph, roles, {{0, second}, {2, first}});
  CHECK(stores.slots.empty() && stores.accesses.empty() && stores.isolated_stores.empty());
  const auto local = native::PlanFrameSlots(graph, roles, {{0, second}, {2, first}, {3, first}});
  CHECK(local.slots.size() == 1 && local.isolated_stores.size() == 1 &&
        local.isolated_stores.front() == 0);
  const auto aliased = pair(overlap);
  CHECK(aliased.slots.empty() && aliased.accesses.empty());

  // A preserved-register save or link spill must not hide the adjacent local.
  for (auto reg : {roles.first_preserved, roles.last_preserved, roles.link}) {
    graph[0].operation->dst = graph[1].operation->dst = reg;
    const auto plan = pair(second);
    CHECK(plan.slots.size() == 1 && plan.slots.front().offset == -8);
    CHECK(plan.accesses.size() == 2 && plan.accesses[0].site == 2 && plan.accesses[1].site == 3);
    CHECK(plan.isolated_stores.size() == 1 && plan.isolated_stores.front() == 0);
  }

  // A pair needs both lanes. A range describing only the first cannot
  // establish disjointness, even when the adjacent local is well formed.
  graph[0].operation->memory.pair = true;
  graph[0].operation->dst = 0;
  auto paired = [&](ir::MemoryRange write) {
    return native::PlanFrameSlots(graph, roles, {{0, write}, {2, second}, {3, second}});
  };
  CHECK(paired({-24, -8}).isolated_stores.size() == 1);
  CHECK(paired(first).isolated_stores.empty());
  CHECK(paired({-20, -4}).slots.empty());
  graph[0].operation->memory.pair = false;
  // One rejected store before a three-access component forces overlapping
  // source and destination spans during in-place partitioning.
  graph[1].operation->dst = 1;
  const auto packed = native::PlanFrameSlots(
      graph, roles, {{2, first}, {1, second}, {0, second}, {3, second}});
  CHECK(packed.isolated_stores.size() == 1 && packed.isolated_stores.front() == 2);
  CHECK(packed.accesses.size() == 3 && packed.At(0) && packed.At(1) && packed.At(3) && !packed.At(2));
  CHECK(!packed.At(SIZE_MAX) && !local.At(0) && !stores.At(0));

  // Equal footprints alone cannot prove the transfer width.
  graph[0].operation->dst = 0;
  graph[1].operation->dst = 1;
  const auto short_range =
      native::PlanFrameSlots(graph, roles, {{0, {-16, -12}}, {1, {-16, -12}}});
  CHECK(short_range.slots.empty() && short_range.accesses.empty());
  graph[1].operation->bits = 32;
  graph[1].operation->memory.bits = 32;
  const auto mismatched = native::PlanFrameSlots(graph, roles, {{0, first}, {1, first}});
  CHECK(mismatched.slots.empty() && mismatched.accesses.empty());
}

void TestIndexedBaseIdentity() {
  native::Flow flow;
  flow.address_bases = flow.address_definitions = 1u << 8;
  auto& points = flow.graph;
  points.resize(6);
  auto select = [&](unsigned site) {
    points[site].operation.emplace(Op::kAdd, 64, 8, 0, 1).distance = 4;
  };
  select(0);
  for (unsigned i = 1; i < 4; ++i) points[i].operation.emplace(Op::kNop, 64);
  points[4].operation.emplace(Op::kLoad, 64, 0, 8).memory.bits = 64;
  points[5].operation.emplace(Op::kReturn, 64);
  auto definition = [&] {
    const auto facts = native::ProveRegisterReads(flow, arm64::kRegisters);
    CHECK(facts.address_uses.size() == 1);
    const auto& use = facts.address_uses.front();
    CHECK(use.site == 4 && use.input == 0 && use.index.input == 1 && use.index.Stride() == 16);
    return use.base_definition;
  };
  CHECK(definition() == 1);
  select(2);
  CHECK(definition() == 3);
  // The same affine expression on both incoming edges survives the join,
  // but neither physical ADD is the unique producer of this read.
  points[0].operation.emplace(Op::kZero, 64, 0, 2);
  points[0].target = 3;
  select(1);
  points[2].operation.emplace(Op::kBranch, 64);
  points[2].target = 4;
  select(3);
  points[1].leader = 1;
  points[3].leader = 2;
  points[4].leader = 3;
  flow.leaders = 4;
  CHECK(definition() == 0);
  // Split after a single ADD. The same definition reaches both arms,
  // even when one arm has its own fallthrough Phi.
  select(0);
  points[1].operation.emplace(Op::kZero, 64, 0, 2);
  points[1].target = 3;
  points[1].leader = 0;
  points[2].leader = 1;
  points[3].operation.emplace(Op::kNop, 64);
  CHECK(definition() == 1);
  // A self-edge is neutral only while the external definition agrees.
  points[1].leader = 1;
  points[1].target = 1;
  points[2].leader = 2;
  points[2].operation.emplace(Op::kNop, 64);
  points[3].leader = points[4].leader = 0;
  flow.leaders = 3;
  CHECK(definition() == 1);
}

void TestSpilledAddressInputs() {
  native::Flow flow;
  flow.address_bases = flow.address_definitions = 1u << 8;
  auto& points = flow.graph;
  points.resize(5);
  auto access = [&](unsigned i, Op kind, unsigned bits, unsigned reg, int offset) {
    auto& op = points[i].operation.emplace(kind, bits, reg);
    op.memory.bits = bits;
    op.memory.stack = true;
    op.displacement = offset;
  };
  access(0, Op::kStore, 64, 2, 8);
  access(2, Op::kLoad, 64, 8, 8);
  points[3].operation.emplace(Op::kLoad, 32, 0, 8).memory.bits = 32;
  points[4].operation.emplace(Op::kReturn, 64);
  auto origin = [&](native::FrameCallProofs calls = {}) -> int {
    auto facts = native::ProveRegisterReads(flow, arm64::kRegisters, {}, 0, calls);
    for (const auto& use : facts.address_uses)
      if (use.site == 3) return use.input;
    return -1;
  };
  points[1].operation.emplace(Op::kConstant, 64, 2);
  CHECK(origin() == 2);  // The stored version predates the overwrite.
  access(1, Op::kStore, 64, 3, 8);
  CHECK(origin() == 3);
  for (int offset : {0, 4, 8, 12, 16}) {
    access(1, Op::kStore, 32, 3, offset);
    CHECK(origin() == (offset == 8 || offset == 12 ? -1 : 2));
  }
  access(1, Op::kStore, 64, 3, 4);
  CHECK(origin() == -1);
  access(1, Op::kStore, 64, 3, 16);
  points[1].operation->memory.stack = false;
  CHECK(origin() == -1);  // A different physical base may still alias.
  // A fallthrough split preserves the exact reaching store. A missing
  // normal edge, barrier or partial overwrite must still block it.
  for (unsigned split : {0u, 1u}) {
    points[2].leader = split;
    flow.leaders = 1 + split;
    points[1].operation.emplace(Op::kNop, 64);
    CHECK(origin() == 2);
    access(1, Op::kStore, 32, 3, 12);
    CHECK(origin() == -1);
    for (auto op : {Op::kCall, Op::kAdjustStack, Op::kSupervisorCall}) {
      points[1].operation.emplace(op, 64);
      CHECK(origin() == -1);
    }
    // A callable shape alone is not a memory proof. A proof for a different
    // site or a guarded transfer cannot authorize the same slot either.
    auto& call = points[1].operation.emplace(Op::kCall, 64);
    native::StateCall readers[] = {{1, {1}, 0}};
    const native::FrameCallProofs frames{{}, readers};
    CHECK(origin(frames) == -1);
    readers[0].preserves_caller_frame = true;
    CHECK(origin(frames) == 2);
    readers[0].site = 0;
    CHECK(origin(frames) == -1);
    readers[0].site = 1;
    call.register_target = true;
    CHECK(origin(frames) == -1);
    call.register_target = false;
    call.relocated_call = true;
    CHECK(origin(frames) == -1);
    call.relocated_call = false;
    for (int offset : {-8, -4, 0, 8}) {
      points[0].operation->displacement = points[2].operation->displacement = offset;
      CHECK(origin(frames) == (offset < 0 ? -1 : 2));
    }
    // A fresh solve with no callee proof restores the full barrier.
    CHECK(origin() == -1);
  }
  points[1].operation.emplace(Op::kReturn, 64);
  CHECK(origin() == -1);
  points[1].operation.emplace(Op::kNop, 64);
  points[2].leader = 0;
  flow.leaders = 1;
  access(0, Op::kStore, 32, 2, 8);
  CHECK(origin() == -1);  // Partial store cannot prove a full pointer.
  access(2, Op::kLoad, 32, 8, 8);
  CHECK(origin() == -1);  // A low word alone can only prove a subscript.
  access(0, Op::kStore, 64, 2, 8);
  access(2, Op::kLoad, 64, 8, 8);
  points[2].operation->memory.exclusive = true;
  CHECK(origin() == -1);
  points[2].operation->memory.exclusive = false;
  points[3].operation.emplace(Op::kCall, 64);
  const auto forwarded = native::ProveRegisterReads(flow, arm64::kRegisters, {}, 1u << 8 | 1u << 1);
  CHECK(forwarded.At(3, native::RegisterFacts::Purpose::kForwardedAddress, 1) == 1);
  CHECK(forwarded.At(3, native::RegisterFacts::Purpose::kForwardedAddress, 8) == 2);
  CHECK(!forwarded.At(3, native::RegisterFacts::Purpose::kForwardedAddress, 0));
  CHECK(forwarded.At(0, native::RegisterFacts::Purpose::kStoredInput) == 2);
}

void TestScalarLoadBindings() {
  std::array<native::Point, 4> p{};
  auto& load = p[0].operation.emplace(Op::kLoad, 64, 2, 3);
  load.memory.bits = 64;
  p[1].operation.emplace(Op::kAdd, 64, 1, 2, 4);
  auto& use = p[2].operation.emplace(Op::kSub, 64, 0, 5, 2);
  p[3].operation.emplace(Op::kReturn, 64);
  auto analyze = [&] {
    auto plan = native::PlanScalarLocals(p, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
    CHECK(!plan.extra_outputs);
    return plan;
  };
  {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    CHECK(b[0].local && b[0].write_state && !b[0].dead && !b[0].inline_next);
    CHECK(b[1].left == 1 && b[2].right == 1);
  }

  // An overwrite kills the loaded value, but not the faulting access.
  p[1].operation.emplace(Op::kAdd, 64, 2, 1, 4);
  {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size() && !b[0].dead && !b[0].local);
    CHECK(b[0].discard_result);
    CHECK(b[1].local && b[1].write_state && b[2].right == 2);
  }

  auto unbound = [&] {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    if (b.empty()) return;
    CHECK(b.size() == p.size() && !b[0].dead && !b[0].local && !b[0].write_state);
    CHECK(!b[2].right);
  };
  p[1].operation.emplace(Op::kStore, 64, 1, 4).memory.bits = 64;
  const auto retained = analyze();
  CHECK(retained.bindings.size() == p.size() && retained.bindings[0].write_state);
  CHECK(retained.bindings[2].right == 1);
  p[1].operation.emplace(Op::kNop, 64);
  load.memory.pair = true;
  load.memory.second = 6;
  unbound();
  // Both load destinations expire on success. The old base is still
  // available to the access and survives only without writeback.
  std::array<native::Point, 4> pair_flow{};
  pair_flow[0].operation.emplace(Op::kAdd, 64, 3, 4, 5);
  auto& pair = pair_flow[1].operation.emplace(Op::kLoad, 64, 1, 3);
  pair.memory.bits = 64;
  pair.memory.pair = true;
  pair.memory.second = 2;
  pair_flow[2].operation.emplace(Op::kSub, 64, 0, 3, 2);
  pair_flow[3].operation.emplace(Op::kReturn, 64);
  for (auto mode : {native::AddressMode::kOffset, native::AddressMode::kPreIndex,
                    native::AddressMode::kPostIndex}) {
    pair.memory.mode = mode;
    pair.displacement = 16;
    const auto plan = native::PlanScalarLocals(pair_flow, arm64::kRegisters, abi::Aapcs64::scalar);
    const auto& b = plan.bindings;
    CHECK(b.size() == pair_flow.size() && b[0].write_state && b[1].right == 1);
    CHECK(!b[2].right && b[2].left == (pair.memory.Writeback() ? 0u : 1u));
    CHECK(!plan.read_transform_bits);
  }
  load.memory.pair = false;
  load.memory.mode = native::AddressMode::kPostIndex;
  load.displacement = 8;
  {
    const auto indexed = analyze();
    const auto& b = indexed.bindings;
    CHECK(b.size() == p.size() && b[0].write_state && b[0].local && !b[0].dead);
    CHECK(b[2].right == 1 && !indexed.read_transform_bits);
  }
  load.left = load.dst;  // Overlapping writeback is never a scalar definition.
  unbound();
  load.left = 3;
  load.memory.mode = native::AddressMode::kOffset;
  load.displacement = 0;
  load.dst = use.right = arm64::kRegisters.zero;
  unbound();
}

void TestLoadResultDemand() {
  native::Flow flow;
  flow.graph.resize(4);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kAdd, 64, 3, 0, 1);
  p[1].operation.emplace(Op::kLoad, 32, 2, 3).memory.bits = 32;
  p[2].operation.emplace(Op::kAdd, 64, 2, 2, 4);
  p[3].operation.emplace(Op::kReturn, 64);
  auto check = [&](const native::ScalarPlan& plan, bool used) {
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    // The computed address is a live use even if the load's data dies.
    CHECK(b[0].write_state && b[1].right == 1);
    CHECK(!b[1].dead && !b[1].write_state && b[1].discard_result == !used);
    CHECK((b[1].local || b[1].destination == 2) == used);
    CHECK(b[2].left == (used ? 2u : 0u));
  };
  for (bool used : {true, false}) {
    p[2].operation->left = used ? 2 : 5;
    check(native::PlanScalarLocals(p, arm64::kRegisters, abi::Aapcs64::scalar), used);
    flow.leaders = 2;
    p[2].leader = 1;
    check(native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar), used);
    p[2].leader = 0;
  }

  // W2 on entry and the X2 update on the backedge share a full-width
  // loop variable. Only the version reaching the exit is observable.
  p.resize(5);
  flow.leaders = 3;
  p[2].leader = 1;
  p[2].operation->left = 2;
  p[3].operation.emplace(Op::kNonzero, 64, 0, 2);
  p[3].target = 2;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kReturn, 64);
  auto joined = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
  };
  const auto loop = joined();
  CHECK(loop.bindings.size() == p.size());
  CHECK(loop.bindings[1].destination == 3 && loop.bindings[2].left == 3);
  CHECK(!loop.bindings[1].write_state);
  CHECK(loop.bindings[2].write_state && loop.bindings[3].left == 3);

  // An overwrite on every exit makes the whole loop web private.
  p[4].operation.emplace(Op::kConstant, 64, 2).value = 7;
  p.emplace_back().operation.emplace(Op::kReturn, 64);
  const auto private_loop = joined();
  CHECK(private_loop.bindings.size() == p.size());
  for (auto site : {1u, 2u}) {
    const auto& binding = private_loop.bindings[site];
    CHECK(binding.destination == 3 && !binding.write_state && !binding.dead);
  }
  CHECK(private_loop.bindings[3].left == 3);
}

void TestScalarStoreBindings() {
  std::array<native::Point, 4> p{};
  p[1].operation.emplace(Op::kAdd, 64, 3, 4, 5);
  auto& store = p[2].operation.emplace(Op::kStore, 64, 2, 3);
  store.memory.bits = 64;
  p[3].operation.emplace(Op::kReturn, 64);
  auto analyze = [&] {
    auto plan = native::PlanScalarLocals(p, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
    CHECK(!plan.extra_outputs);
    return plan;
  };
  // The payload is definition 1. Definition 2 supplies only the address.
  for (bool loaded : {false, true}) {
    if (loaded)
      p[0].operation.emplace(Op::kLoad, 64, 2, 6).memory.bits = 64;
    else
      p[0].operation.emplace(Op::kSub, 64, 2, 0, 1);
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    CHECK(b[0].local && b[0].write_state && !b[0].dead && !b[0].inline_next);
    CHECK(b[2].left == 1 && !b[2].dead);
    CHECK(b[1].local && b[1].write_state && b[2].right == 2);
  }
  auto unbound = [&] {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    if (b.empty()) return;
    CHECK(b.size() == p.size() && !b[0].dead && !b[2].dead && !b[2].left);
  };
  store.memory.pair = true;
  for (auto second : {7u, 2u, 3u}) {
    store.memory.second = second;
    const auto paired = analyze();
    const auto& b = paired.bindings;
    CHECK(!paired.computed_store && b.size() == p.size());
    CHECK(b[0].local && b[0].write_state && !b[0].dead && !b[2].dead);
    CHECK(b[2].left == 1 && b[2].accumulator == (second == 7 ? 0u : second - 1));
  }
  store.memory.non_temporal = true;
  unbound();
  store.memory.non_temporal = false;
  store.memory.mode = native::AddressMode::kPostIndex;
  // A writeback overlapping the second operand invalidates both bindings.
  unbound();
  store.memory.pair = false;
  store.displacement = 8;
  {
    const auto indexed = analyze();
    const auto& b = indexed.bindings;
    CHECK(b.size() == p.size() && b[0].write_state && b[1].write_state);
    CHECK(!indexed.computed_store && b[2].left == 1 && b[2].right == 2 && !b[2].dead);
  }
  store.left = store.dst;
  unbound();
  store.left = 3;
  store.memory.mode = native::AddressMode::kOffset;
  store.displacement = 0;
  store.dst = arm64::kRegisters.zero;
  unbound();
  store.dst = 2;
  p[1].operation.emplace(Op::kStore, 64, 1, 4).memory.bits = 64;
  const auto retained = analyze();
  CHECK(retained.bindings.size() == p.size() && retained.bindings[0].write_state);
  CHECK(retained.bindings[2].left == 1 && !retained.bindings[2].right);
}

void TestScalarMemoryAddresses() {
  for (bool joined : {false, true}) {
    native::Flow flow;
    flow.leaders = joined ? 3 : 1;
    flow.graph.resize(joined ? 8 : 6);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kAdd, 64, 3, 0, 1);
    p[1].operation.emplace(Op::kSub, 32, 4, 5, 6);
    p[2].operation.emplace(Op::kNop, 64);
    p[4].operation.emplace(Op::kAdd, 64, 7, 3, 4);
    p[5].operation.emplace(Op::kReturn, 64);
    if (joined) {
      p[5].operation.emplace(Op::kZero, 64, 0, 7);
      p[5].target = 7;
      p[6].leader = 1;
      p[6].operation.emplace(Op::kReturn, 64);
      p[7].leader = 2;
      p[7].operation.emplace(Op::kReturn, 64);
    }
    auto analyze = [&](std::uint32_t word) {
      p[3].operation = std::get<native::Operation>(arm64::Baseline(word, 12));
      return joined ? native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
                    : native::PlanScalarLocals(p, arm64::kRegisters, abi::Aapcs64::scalar);
    };
    auto indexed = [&](std::uint32_t word, unsigned payload) {
      const auto plan = analyze(word);
      const auto& b = plan.bindings;
      CHECK(b.size() == p.size());
      for (unsigned site : {0u, 1u}) {
        CHECK(b[site].write_state && !b[site].dead && !b[site].inline_next);
        CHECK(joined ? b[site].destination == site + 1 : b[site].local);
      }
      CHECK(b[3].left == payload && b[3].right == 1 && b[3].accumulator == 2);
      // LDR X3 consumes the old base and only then defines a new X3.
      CHECK(b[4].left == (payload ? 1u : 4u) && b[4].right == 2);
      if (!payload) CHECK(b[3].write_state);
    };
    indexed(0xf864d863u, 0);  // LDR X3,[X3,W4,SXTW #3]
    indexed(0xf824d863u, 1);  // STR X3,[X3,W4,SXTW #3]
    indexed(0xf824d864u, 2);  // STR X4,[X3,W4,SXTW #3]

    auto unbound = [&](std::uint32_t word) {
      const auto plan = analyze(word);
      const auto& b = plan.bindings;
      if (b.empty()) return;
      CHECK(b.size() == p.size() && !b[3].dead);
      CHECK(!b[3].right && !b[3].accumulator);
    };
    {
      const auto post = analyze(0xf8008461u);  // STR X1,[X3],#8
      const auto& b = post.bindings;
      CHECK(b.size() == p.size() && b[0].write_state && b[1].write_state);
      CHECK(!b[3].dead && b[3].right == 1 && !b[3].accumulator);
      CHECK(!b[4].left && b[4].right == 2);  // Only X3 was replaced.
    }
    {
      const auto pair = analyze(0xa9400861u);  // LDP X1,X2,[X3]
      const auto& b = pair.bindings;
      CHECK(b.size() == p.size() && b[0].write_state && b[1].write_state);
      CHECK(b[3].right == 1 && !b[3].accumulator && !b[3].dead);
      CHECK(b[4].left == 1 && b[4].right == 2);
    }
    unbound(0xf94007e1u);  // LDR X1,[SP,#8]
    p[2].operation.emplace(Op::kStore, 64, 1, 5).memory.bits = 64;
    indexed(0xf864d863u, 0);  // Both address definitions survive the store.
  }
}

void TestJoinedScalarLoads() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(7);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kLoad, 64, 6, 3).memory.bits = 64;
  p[1].operation.emplace(Op::kZero, 64, 0, 6);
  p[1].target = 4;
  p[2].leader = 1;
  p[2].operation.emplace(Op::kAdd, 32, 2, 6, 1);
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 5;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kSub, 64, 2, 6, 4);
  p[5].leader = 3;
  p[5].operation.emplace(Op::kAdd, 64, 0, 2, 5);
  p[6].operation.emplace(Op::kReturn, 64);
  auto analyze = [&] {
    auto plan = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits && !plan.extra_outputs);
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    CHECK(b[0].destination == 1 && b[0].write_state && !b[0].dead);
    CHECK(b[1].left == 1);  // CBZ consumes the completed load even as its sole user.
    return plan;
  };
  {
    const auto plan = analyze();
    CHECK(plan.bindings[2].left == 1 && plan.bindings[4].left == 1);
  }

  // A wide load owns the joined name whether the other arm computes W2
  // or loads it. Both definitions remain visible in architectural state.
  p[4].operation.emplace(Op::kLoad, 64, 2, 4).memory.bits = 64;
  auto check_phi = [&] {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    for (unsigned site : {2u, 4u})
      CHECK(b[site].destination == 5 && b[site].write_state && !b[site].dead);
    CHECK(b[5].left == 5);
  };
  check_phi();
  p[2].operation.emplace(Op::kLoad, 32, 2, 1).memory.bits = 32;
  check_phi();

  // A store alone consumes the mixed-width Phi. Reversing the operands
  // leaves X2 as an address only, so it cannot supply the payload binding.
  p[5].operation.emplace(Op::kStore, 64, 2, 5).memory.bits = 64;
  check_phi();
  p[5].operation->memory.pair = true;
  p[5].operation->memory.second = 7;
  check_phi();
  p[5].operation->dst = 7;
  p[5].operation->memory.second = 2;
  const auto paired = analyze();
  CHECK(!paired.bindings[5].left && paired.bindings[5].accumulator == 5);
  CHECK(paired.bindings[2].write_state && paired.bindings[4].write_state);
  p[5].operation.emplace(Op::kStore, 64, 2, 5).memory.bits = 64;
  p[5].operation->memory.mode = native::AddressMode::kPreIndex;
  p[5].operation->displacement = 8;
  check_phi();
  p[5].operation->memory.register_post_index = true;
  CHECK(!analyze().bindings[5].left);
  p[5].operation.emplace(Op::kStore, 64, arm64::kRegisters.zero, 5).memory.bits = 64;
  CHECK(!analyze().bindings[5].left);
  p[5].operation.emplace(Op::kStore, 64, 5, 2).memory.bits = 64;
  const auto base = analyze();
  CHECK(!base.bindings[5].left && base.bindings[5].right == 5);
  CHECK(base.bindings[2].write_state && base.bindings[4].write_state);
  // STR X5,[X3,W2,SXTW #3] reads the low word of the same Phi as an index.
  p[5].operation = std::get<native::Operation>(arm64::Baseline(0xf822d865u, 20));
  const auto offset = analyze();
  CHECK(!offset.bindings[5].left && !offset.bindings[5].right);
  CHECK(offset.bindings[5].accumulator == 5);
  CHECK(offset.bindings[2].destination == 5 && offset.bindings[4].destination == 5);
  p[5].operation.emplace(Op::kAdd, 64, 0, 2, 5);

  // The bypass supplies entry X2 without a local definition.
  p[2].operation.emplace(Op::kNop, 64);
  {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(!b[4].dead && !b[4].destination && !b[4].write_state && !b[5].left);
  }

  // A store preserves the Phi. Overwriting X2 instead makes both loaded
  // values unused, but either access can fault and must still execute.
  p[2].operation.emplace(Op::kLoad, 32, 2, 1).memory.bits = 32;
  p.insert(p.begin() + 6, native::Point{});
  p[6].operation.emplace(Op::kAdd, 64, 0, 2, 5);
  for (bool overwrite : {false, true}) {
    if (overwrite)
      p[5].operation.emplace(Op::kSub, 64, 2, 1, 4);
    else
      p[5].operation.emplace(Op::kStore, 64, 1, 4).memory.bits = 64;
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(!b[2].dead && !b[4].dead);
    CHECK(b[2].discard_result == overwrite && b[4].discard_result == overwrite);
    CHECK(b[6].left == (overwrite ? 6u : 5u));
    if (!overwrite) CHECK(b[2].write_state && b[4].write_state && !b[5].dead);
    p[6].operation.emplace(Op::kStore, 64, 2, 5).memory.bits = 64;
    const auto stored = analyze();
    CHECK(stored.bindings[6].left == (overwrite ? 6u : 5u));
    if (overwrite) CHECK(stored.bindings[5].write_state);
    p[6].operation.emplace(Op::kAdd, 64, 0, 2, 5);
  }
}

void TestScalarMemoryContinuity() {
  native::Flow flow;
  flow.leaders = 3;
  flow.graph.resize(9);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kAdd, 64, 2, 0, 1);
  p[1].operation.emplace(Op::kSub, 64, 5, 0, 1);
  p[2].operation.emplace(Op::kStore, 64, 2, 3).memory.bits = 64;
  p[3].operation.emplace(Op::kLoad, 64, 2, 3).memory.bits = 64;
  p[4].operation.emplace(Op::kAdd, 64, 4, 2, 2);
  p[5].operation.emplace(Op::kXor, 64, 5, 6, 7);
  p[6].operation.emplace(Op::kZero, 64, 0, 4);
  p[6].target = 8;
  p[7].leader = 1;
  p[7].operation.emplace(Op::kReturn, 64);
  p[8].leader = 2;
  p[8].operation.emplace(Op::kReturn, 64);

  // Use the same prefix for both planners, ending the linear view at RET.
  auto check = [&](unsigned source) {
    auto linear = p;
    linear.resize(7);
    linear.back().operation.emplace(Op::kReturn, 64);
    linear.back().target = 0;
    for (bool joined : {false, true}) {
      const auto plan = joined
          ? native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar)
          : native::PlanScalarLocals(linear, arm64::kRegisters, abi::Aapcs64::scalar);
      CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits && !plan.extra_outputs);
      const auto& b = plan.bindings;
      CHECK(b.size() == (joined ? p.size() : linear.size()));
      CHECK(b[0].write_state && !b[0].inline_next && !b[0].publish && b[2].left == 1);
      // The later X5 overwrite cannot erase or privatize the pre-fault X5.
      CHECK(!b[1].dead && !b[1].inline_next);
      CHECK(!(b[1].local || b[1].destination) || b[1].write_state);
      CHECK(!b[2].dead && !b[3].dead);
      CHECK(b[4].left == source && b[4].right == source);
      if (source == 4) CHECK(b[3].write_state && !b[3].inline_next);
    }
  };

  // Reloading the exact store address still creates a new definition.
  check(4);
  p[3].operation->dst = arm64::kRegisters.zero;
  check(1);
  p[3].operation->dst = 2;
  p[3].operation->memory.discard_result = true;
  check(1);

  p[3].operation = std::get<native::Operation>(arm64::Baseline(0xf8008461u, 12));  // STR X1,[X3],#8
  check(1);  // The writeback only replaces X3.
  p[3].operation = std::get<native::Operation>(arm64::Baseline(0xa9401061u, 12));  // LDP X1,X4,[X3]
  check(1);
  // A barrier or a write to X2 must clear the surviving identity.
  for (auto word : {0xd5033bbfu, 0xf8008441u, 0xa9401062u, 0xa9400861u}) {  // DMB, STR post, LDP X2,X4 or X1,X2
    p[3].operation = std::get<native::Operation>(arm64::Baseline(word, 12));
    check(0);
  }
}

void TestScalarRunsAcrossEffects() {
  for (auto barrier : {Op::kCall, Op::kLoad, Op::kStore}) {
    native::Flow flow;
    flow.leaders = 1;
    flow.graph.resize(6);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kAdd, 64, 2, 0, 3);
    p[1].operation.emplace(Op::kSub, 64, 1, 2, 4);
    if (barrier == Op::kCall) {
      flow.calls = {2};
      p[2].operation.emplace(Op::kCall, 64).value = 64;
    } else {
      p[2].operation.emplace(barrier, 64, 6, 7).memory.bits = 64;
    }
    // Only the opaque call loses X2. Its replacement has a fresh identity.
    p[3].operation.emplace(Op::kAdd, 64, 2, 2, 5);
    p[4].operation.emplace(Op::kXor, 64, 0, 2, 3);
    p[5].operation.emplace(Op::kReturn, 64);

    auto check = [&](const native::ScalarPlan& plan, bool joined) {
      CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits);
      CHECK(!plan.extra_outputs && plan.call_arguments.empty() && plan.call_outputs.empty());
      const auto& b = plan.bindings;
      CHECK(b.size() == p.size());
      for (unsigned site : {0u, 3u}) {
        CHECK(b[site].write_state && !b[site].dead && !b[site].publish);
        if (joined)
          CHECK(b[site].destination == site + 1);
        else
          CHECK(b[site].local);
        CHECK(b[site + 1].left == site + 1);
      }
      CHECK(!b[2].dead && b[3].left == (barrier == Op::kCall ? 0u : 1u));
      CHECK(!b[0].inline_next);
    };
    check(native::PlanScalarLocals(p, arm64::kRegisters, abi::Aapcs64::scalar), false);

    // A call-free flow needs multiple blocks for the join planner.
    if (flow.calls.empty()) {
      flow.leaders = 3;
      p.resize(8);
      p[5].operation.emplace(Op::kZero, 64, 0, 0);
      p[5].target = 7;
      p[6].leader = 1;
      p[6].operation.emplace(Op::kReturn, 64);
      p[7].leader = 2;
      p[7].operation.emplace(Op::kReturn, 64);
    }
    check(native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar), true);
    if (barrier == Op::kCall) {
      // With a proven read-only X1 argument the same definition is also
      // available to the ADD after BL. X1 still reaches RET in state.
      p[3].operation->left = 1;
      const native::ScalarCall calls[] = {{2, {2, 2, 0, 64}}};
      const auto plan = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar, calls);
      const auto args = plan.ArgumentsAt(2);
      CHECK(args.size() == 1 && args[0].reg == 1 && args[0].definition == 2);
      const auto& b = plan.bindings;
      CHECK(b.size() == p.size() && b[1].destination == 2 && b[1].write_state);
      CHECK(b[3].left == args[0].definition);
    }
  }
}

void TestStackAddressBindings() {
  auto decode = [](std::uint32_t word) {
    return std::get<native::Operation>(arm64::Baseline(word, 0));
  };
  const auto address = decode(0x910023e3);  // ADD X3,SP,#8
  CHECK(address.op == Op::kStackAddress && address.bits == 64);
  auto no_helper = [](const native::ScalarPlan& plan) {
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits && !plan.extra_outputs);
  };

  // SP is an implicit state input even in an otherwise scalar leaf.
  std::array<native::Point, 3> leaf{};
  leaf[0].operation = address;
  leaf[1].operation.emplace(Op::kAdd, 64, 0, 3, 1);
  leaf[2].operation.emplace(Op::kReturn, 64);
  const auto straight = native::PlanScalarLocals(leaf, arm64::kRegisters, abi::Aapcs64::scalar);
  no_helper(straight);
  CHECK(straight.bindings.size() == leaf.size() && straight.bindings[1].left == 1);
  CHECK(straight.bindings[0].local && straight.bindings[0].write_state);

  // The same expression samples two different stack pointers. Neither
  // address may be deferred to its consumer or reused across the adjustment.
  std::array<native::Point, 7> code{};
  code[0].operation = address;
  code[1].operation.emplace(Op::kAdd, 64, 1, 3, 4);
  code[2].operation = decode(0xd10043ff);  // SUB SP,SP,#16
  code[3].operation = address;
  code[4].operation.emplace(Op::kSub, 64, 0, 5, 3);
  code[5].operation = decode(0x910043ff);  // ADD SP,SP,#16
  code[6].operation.emplace(Op::kReturn, 64);
  auto locals = [&] {
    return native::PlanScalarLocals(code, arm64::kRegisters, abi::Aapcs64::scalar);
  };
  {
    const auto plan = locals();
    no_helper(plan);
    const auto& b = plan.bindings;
    CHECK(b.size() == code.size() && b[1].left == 1 && b[4].right == 4);
    for (unsigned site : {0u, 3u})
      CHECK(b[site].local && b[site].write_state && !b[site].inline_next);
    for (unsigned site : {2u, 5u})
      CHECK(!b[site].local && !b[site].write_state && !b[site].dead);
  }
  code[0].operation = decode(0xb10023e3);  // ADDS X3,SP,#8
  const auto flags = locals();
  no_helper(flags);
  CHECK(flags.bindings.empty() || (!flags.bindings[0].local && !flags.bindings[1].left));

  native::Flow flow;
  flow.leaders = 4;
  flow.calls = {4};
  flow.graph.resize(6);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 2);
  p[0].target = 3;
  p[1].leader = 1;
  p[1].operation = address;
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  p[3].operation = address;
  p[4].leader = 3;
  p[4].operation.emplace(Op::kCall, 64).value = 64;
  p[5].operation.emplace(Op::kReturn, 64);
  constexpr unsigned x3 = 1u << 3;
  native::StateCall calls[] = {{4, {x3, 0, 0}, 0}};
  auto joins = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar, {}, calls);
  };
  auto check_argument = [&] {
    const auto plan = joins();
    no_helper(plan);
    const auto args = plan.ArgumentsAt(4);
    CHECK(args.size() == 1 && args[0].reg == 3 && args[0].definition == 2);
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    for (unsigned site : {1u, 3u})
      CHECK(b[site].destination == args[0].definition && b[site].write_state && !b[site].dead);
  };
  check_argument();
  calls[0].inputs = {0, x3, 0};
  calls[0].load_result.reset();
  calls[0].store_input = 1;
  calls[0].store_bits = 64;
  calls[0].frame_store = true;
  check_argument();
}

void TestAddressCallArguments() {
  constexpr unsigned base = 1u << 5;
  for (bool tail : {false, true}) {
    native::Flow flow;
    flow.leaders = 1;
    flow.calls = {3};
    flow.graph.resize(tail ? 4 : 6);
    auto& p = flow.graph;
    // Define the base before the lower-numbered index. Neither is an
    // unchanged entry argument, and the reader can observe both on fault.
    p[0].operation.emplace(Op::kAdd, 64, 5, 0, 1);
    p[1].operation.emplace(Op::kSub, 32, 2, 6, 4);
    p[2].operation.emplace(Op::kNop, 64);
    auto& call = p[3].operation.emplace(tail ? Op::kTailCall : Op::kCall, 64);
    call.value = 64;
    if (!tail) {
      p[4].operation.emplace(Op::kAdd, 64, 7, 5, 2);
      p[5].operation.emplace(Op::kReturn, 64);
    }
    std::vector<native::StateCall> readers{{3, {base, 0, base}, 0}};
    auto& reader = readers.front();
    reader.observed = true;
    reader.index_input = 2;
    auto analyze = [&](std::span<const native::ScalarCall> scalars = {}) {
      return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar,
                                     scalars, readers);
    };
    for (unsigned bits : {32u, 64u}) {
      p[1].operation->bits = bits;
      reader.index_width = static_cast<std::uint8_t>(bits);
      reader.signed_index = bits == 32;
      const auto plan = analyze();
      const auto args = plan.ArgumentsAt(3);
      CHECK(args.size() == 2);
      CHECK(args[0].site == 3 && args[0].reg == 2 && args[0].definition == 2);
      CHECK(args[1].site == 3 && args[1].reg == 5 && args[1].definition == 1);
      const auto& b = plan.bindings;
      CHECK(b.size() == p.size());
      for (unsigned site : {0u, 1u})
        CHECK(b[site].destination == site + 1 && b[site].write_state && !b[site].dead);
      CHECK(!b[3].dead && plan.OutputsAt(3).empty());
      if (tail)
        CHECK(!b[3].destination);
      else
        CHECK(!b[4].left && !b[4].right);
    }

    // The computed X1 is only consumed by the post-load expression. Sharing
    // the base and index with that expression must not duplicate either slot.
    p[2].operation.emplace(Op::kAdd, 64, 1, 6, 7);
    reader.scalar_inputs = base | (1u << 2) | (1u << 1);
    reader.wide_inputs = base | (1u << 1);
    const auto combined = analyze();
    const auto operands = combined.ArgumentsAt(3);
    CHECK(operands.size() == 3);
    CHECK(operands[0].reg == 1 && operands[0].definition == 3);
    CHECK(operands[1].reg == 2 && operands[1].definition == 2);
    CHECK(operands[2].reg == 5 && operands[2].definition == 1);
    CHECK(combined.bindings[2].write_state && !combined.bindings[2].dead);
    reader.wide_inputs |= 1u << 6;  // Width without a corresponding input.
    CHECK(analyze().ArgumentsAt(3).empty());
    reader.wide_inputs = 0;
    reader.scalar_inputs = 1;  // X0 is replaced by the load.
    CHECK(analyze().ArgumentsAt(3).empty());
    reader.scalar_inputs = 0;
    p[2].operation.emplace(Op::kNop, 64);

    reader.index_width = 16;
    CHECK(analyze().ArgumentsAt(3).empty());
    reader.index_width = 64;
    reader.index_input = 32;
    CHECK(analyze().ArgumentsAt(3).empty());
    reader.index_input = 5;  // Both operand positions share one reaching value.
    const auto shared = analyze();
    CHECK(shared.ArgumentsAt(3).size() == 1 && shared.ArgumentsAt(3)[0].reg == 5);
    reader.inputs.indexed = 0;
    reader.index_input = reader.index_width = 0;
    const auto plain = analyze();
    const auto args = plain.ArgumentsAt(3);
    CHECK(args.size() == 1 && args[0].reg == 5 && args[0].definition == 1);
    CHECK(plain.bindings.size() == p.size() && plain.bindings[0].write_state);

    call.relocated_call = true;
    CHECK(analyze().ArgumentsAt(3).empty());
    call.relocated_call = false;
    reader.inputs.reads |= 1u << 2;
    CHECK(analyze().ArgumentsAt(3).empty());
    reader.inputs.reads = base;
    reader.inputs.writes = base;
    CHECK(analyze().ArgumentsAt(3).empty());
    reader.inputs.writes = 0;
    const native::ScalarCall conflict[] = {{3, {base, base, 0, 64}}};
    CHECK(analyze(conflict).ArgumentsAt(3).empty());

    // A valid reader summary cannot revive definitions across an opaque BL.
    p[2].operation.emplace(Op::kCall, 64).value = 128;
    flow.calls = {2, 3};
    CHECK(analyze().ArgumentsAt(3).empty());
  }
}

void TestAddressCallResult() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {2};
  flow.graph.resize(5);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kAdd, 64, 1, 5, 6);
  p[1].operation.emplace(Op::kSub, 64, 7, 1, 2);
  p[2].operation.emplace(Op::kCall, 64).value = 64;
  p[3].operation.emplace(Op::kAdd, 64, 2, 0, 1);
  p[4].operation.emplace(Op::kReturn, 64);

  constexpr unsigned x3 = 1u << 3;
  std::vector<native::StateCall> reads{{2, {x3, 0, 0}, 0}};
  reads[0].retained = x3;
  reads[0].observed = true;
  auto analyze = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar, {}, reads);
  };
  auto check = [&](unsigned bits) {
    const auto plan = analyze();
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits && !plan.extra_outputs);
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    // X1 has a local before the call, but only the returned X0 can cross it.
    CHECK(b[0].destination == 1 && b[0].write_state && b[1].left == 1);
    CHECK(b[2].destination == 3 && b[2].write_state && !b[2].dead);
    CHECK(b[2].call_result_bits == bits && b[3].left == 3 && !b[3].right);
  };
  check(64);
  reads[0].load_bits = 32;
  check(32);
  p[3].operation.emplace(Op::kStore, 64, 0, 5).memory.bits = 64;
  check(32);
  p.resize(6);
  flow.leaders = 3;
  p[3].operation.emplace(Op::kZero, 64, 0, 0);
  p[3].target = 5;
  p[4].leader = 1;
  p[5].leader = 2;
  p[5].operation.emplace(Op::kReturn, 64);
  check(32);

  auto unbound = [&] {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    if (b.empty()) return;
    CHECK(b.size() == p.size() && !b[2].dead && !b[2].destination);
    CHECK(!b[2].write_state && !b[3].left);
  };
  auto& call = *p[2].operation;
  call.register_target = true;
  call.left = 6;
  unbound();
  call.register_target = false;
  call.left = 0;
  call.relocated_call = true;
  unbound();
  call.relocated_call = false;
  reads.push_back(reads.front());
  unbound();
  reads.resize(1);
  reads[0].load_result.reset();
  unbound();
  reads.clear();
  unbound();
}

void TestObservableScalarCallResult() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {0};
  flow.graph.resize(3);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kCall, 64).value = 64;
  p[1].operation.emplace(Op::kAdd, 64, 2, 0, 1);
  p[2].operation.emplace(Op::kReturn, 64);
  std::vector<native::ScalarCall> calls{{0, {3, 0, 0, 32}}};
  auto analyze = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar, calls);
  };
  auto check = [&] {
    const auto plan = analyze();
    CHECK(!plan.interface_facts.result_bits && !plan.computation.result_bits && !plan.extra_outputs);
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size());
    CHECK(b[0].destination == 1 && b[0].write_state && !b[0].dead);
    CHECK(b[0].call_result_bits == calls[0].scalar.result_bits);
    CHECK(b[1].left == 1 && !b[1].right);
  };
  check();
  calls[0].scalar.result_bits = 64;
  check();
  // No scalar assignment precedes the call or follows it in these cases.
  p[1].operation.emplace(Op::kStore, 64, 0, 3).memory.bits = 64;
  check();
  p.resize(4);
  flow.leaders = 3;
  p[1].operation.emplace(Op::kZero, 64, 0, 0);
  p[1].target = 3;
  p[2].leader = 1;
  p[3].leader = 2;
  p[3].operation.emplace(Op::kReturn, 64);
  check();

  auto unbound = [&] {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    if (b.empty()) return;
    CHECK(b.size() == p.size() && !b[0].dead && !b[0].destination);
    CHECK(!b[0].write_state && !b[1].left);
  };
  calls[0].site = 1;  // Stale summary now points at the predicate.
  unbound();
  calls.clear();
  unbound();
}

void TestScalarCallArguments() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {2};
  flow.graph.resize(5);
  auto& p = flow.graph;
  // Define X1 before X0 so argument order differs from definition order.
  p[0].operation.emplace(Op::kAdd, 64, 1, 2, 3);
  p[1].operation.emplace(Op::kXor, 32, 0, 4, 5);
  auto& call = p[2].operation.emplace(Op::kCall, 64);
  call.value = 64;
  p[3].operation.emplace(Op::kAdd, 64, 0, 0, 1);
  p[4].operation.emplace(Op::kReturn, 64);

  std::vector<native::ScalarCall> calls{{2, {3, 2, 0, 64}, 2}};
  auto analyze = [&] {
    return native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar, calls);
  };
  auto check = [&](unsigned arguments, unsigned dead, unsigned result_bits = 0,
                   bool read_only_x1 = false) {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(b.empty() || b.size() == p.size());
    unsigned seen = 0;
    for (const auto& row : plan.call_arguments) {
      CHECK(row.site == 2 && row.reg < 2);
      const auto bit = 1u << row.reg;
      CHECK(!(seen & bit));
      seen |= bit;
      CHECK(row.definition == 2u - row.reg);
    }
    CHECK(seen == arguments);
    if (arguments || dead || result_bits) CHECK(!b.empty());
    if (b.empty()) return;  // No bindings means both writes stay in state.
    for (unsigned reg : {0u, 1u}) {
      const auto& write = b[1 - reg];
      CHECK(write.dead == bool(dead & (1u << reg)));
      CHECK(write.destination == ((arguments & (1u << reg)) ? 2u - reg : 0u));
    }
    // A reference output replaces X1. A read-only argument keeps its name.
    CHECK(!b[2].dead && !b[3].dead && b[3].right == (read_only_x1 ? 1u : 0u));
    CHECK(b[0].write_state == read_only_x1);
    CHECK(b[2].destination == (result_bits ? 3u : 0u));
    CHECK(b[3].left == b[2].destination);
    if (result_bits) CHECK(b[2].call_result_bits == result_bits);
  };
  check(3, 0, 64);
  calls[0].scalar.result_bits = 32;
  check(3, 0, 32);
  calls[0].scalar.inputs = 2;
  check(2, 1, 32);  // The worker replaces X0 without reading it.
  calls[0].scalar.inputs = 1;
  calls[0].scalar.wide_inputs = 0;
  check(1, 2, 32);  // The same rule applies to the extra output.
  calls[0].scalar.inputs = 0;
  check(0, 3, 32);  // Both writes die even though the add reads both outputs.
  calls[0].scalar.inputs = 3;
  calls[0].extra_outputs = 0;
  check(3, 0, 32, true);  // X1 is read but not replaced, so its write remains observable.

  // Writing the sum to X2 leaves the call's X0 observable at RET.
  p[3].operation->dst = 2;
  check(3, 0, 32, true);
  CHECK(analyze().bindings[2].write_state);
  // Discarding the primary result cannot discard the call itself.
  p[3].operation.emplace(Op::kConstant, 64, 0).value = 9;
  const auto discarded = analyze();
  CHECK(discarded.bindings.size() == p.size() && !discarded.bindings[2].dead);
  p[3].operation.emplace(Op::kAdd, 64, 0, 0, 1);

  calls[0].extra_outputs = 2;
  call.register_target = true;
  call.left = 6;
  check(0, 0);
  call.register_target = false;
  call.left = 0;
  call.relocated_call = true;
  check(0, 0);
  call.relocated_call = false;
  calls[0].scalar.inputs = 1;
  calls[0].scalar.wide_inputs = 2;  // Invalid summary cannot justify killing X1.
  check(0, 0);
  calls.clear();
  check(0, 0);

  // A second call consumes the first call's result, not the original
  // pre-call definitions. Repeat across a sealed successor as well.
  p[3].operation = p[2].operation;
  flow.calls = {2, 3};
  calls = {{2, {3, 3, 0, 64}, 2}, {3, {3, 3, 0, 64}, 2}};
  for (unsigned leader : {0u, 1u}) {
    p[3].leader = leader;
    flow.leaders = leader + 1;
    const auto plan = analyze();
    CHECK(plan.ArgumentsAt(2).size() == 2);
    CHECK(plan.ArgumentsAt(2)[0].reg == 0 && plan.ArgumentsAt(2)[1].reg == 1);
    CHECK(plan.ArgumentsAt(2)[0].definition == 2);
    const auto forwarded = plan.ArgumentsAt(3);
    CHECK(forwarded.size() == 2 && forwarded[0].reg == 0 && forwarded[0].definition == 3);
    const auto outputs = plan.OutputsAt(2);
    CHECK(outputs.size() == 1 && outputs[0].reg == 1 && outputs[0].definition == p.size() + 1);
    CHECK(forwarded[1].reg == 1 && forwarded[1].definition == outputs[0].definition);
    CHECK(plan.OutputsAt(3).empty());  // The second X1 reaches RET.
    CHECK(plan.bindings.size() == p.size());
    CHECK(plan.bindings[2].destination == 3 && plan.bindings[2].call_result_bits == 64);
    CHECK(!plan.bindings[2].dead && !plan.bindings[3].dead);
    CHECK(!plan.bindings[3].destination);  // The second result reaches RET.
  }
  // An unsummarized call remains a state barrier even if the next call
  // has a complete contract.
  calls.erase(calls.begin());
  CHECK(analyze().call_arguments.empty());

  // A missing or guarded second call observes the first result in state.
  calls = {{2, {3, 3, 0, 64}, 2}};
  auto barrier = [&] {
    const auto plan = analyze();
    CHECK(plan.ArgumentsAt(2).size() == 2 && plan.ArgumentsAt(3).empty());
    CHECK(plan.bindings.size() == p.size());
    CHECK(!plan.bindings[2].dead && !plan.bindings[2].destination);
  };
  barrier();
  calls.push_back({3, {3, 3, 0, 64}, 2});
  p[3].operation->relocated_call = true;
  barrier();

  // A W0 call result and an X0 constant share the wider definition's
  // name at the join. The call still produces only 32 bits.
  p.clear();
  p.resize(6);
  flow.leaders = 4;
  flow.calls = {1};
  p[0].operation.emplace(Op::kZero, 32, 0, 2);
  p[0].target = 3;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kCall, 64).value = 64;
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  p[3].operation.emplace(Op::kConstant, 64, 0).value = std::uint64_t{1} << 40;
  p[4].leader = 3;
  p[4].operation.emplace(Op::kAdd, 64, 0, 0, 1);
  p[5].operation.emplace(Op::kReturn, 64);
  calls = {{1, {0, 0, 0, 32}}};
  const auto joined = analyze();
  const auto& phi = joined.bindings;
  CHECK(phi.size() == p.size());
  CHECK(!phi[1].dead && phi[1].call_result_bits == 32);
  CHECK(phi[1].destination == 4 && phi[3].destination == 4 && phi[4].left == 4);

  // Both paths commit the shared result before its use and preserve it at RET.
  p[4].operation->dst = 2;
  auto check_visible = [&](unsigned name) {
    const auto plan = analyze();
    const auto& b = plan.bindings;
    CHECK(b.size() == p.size() && b[4].left == name);
    CHECK(b[1].call_result_bits == calls[0].scalar.result_bits);
    for (unsigned site : {1u, 3u})
      CHECK(b[site].destination == name && b[site].write_state && !b[site].dead);
  };
  check_visible(4);
  p[3].operation.emplace(Op::kSub, 64, 0, 3, 4);
  check_visible(4);
  p[3].operation->bits = 32;
  calls[0].scalar.result_bits = 64;
  check_visible(2);

  // Both arms produce X1. Its joined use precedes an unconditional
  // overwrite, while the primary result remains visible at RET.
  p[3].operation.emplace(Op::kCall, 64).value = 128;
  p[4].operation.emplace(Op::kAdd, 64, 1, 1, 0);
  flow.calls = {1, 3};
  calls = {{1, {0, 0, 0, 64}, 2}, {3, {0, 0, 0, 64}, 2}};
  const auto merged = analyze();
  CHECK(merged.bindings.size() == p.size());
  for (unsigned site : {1u, 3u}) {
    const auto rows = merged.OutputsAt(site);
    CHECK(rows.size() == 1 && rows[0].site == site && rows[0].reg == 1);
    CHECK(rows[0].definition == p.size() + 1);
    CHECK(merged.bindings[4].left == rows[0].definition);
  }
  CHECK(merged.bindings[4].right == 2);
  CHECK(merged.bindings[1].write_state && merged.bindings[3].write_state);
  p[4].operation->dst = 2;
  const auto visible_outputs = analyze();
  CHECK(visible_outputs.call_outputs.empty());
  CHECK(visible_outputs.bindings.size() == p.size());
  CHECK(!visible_outputs.bindings[4].left && visible_outputs.bindings[4].right == 2);

  // X1 is both an argument and a new output. X5 has no earlier definition.
  p.clear();
  p.resize(7);
  flow.leaders = 1;
  flow.calls = {1};
  p[0].operation.emplace(Op::kConstant, 64, 1).value = 17;
  p[1].operation.emplace(Op::kCall, 64).value = 64;
  p[2].operation.emplace(Op::kAdd, 64, 0, 1, 5);
  p[3].operation.emplace(Op::kConstant, 64, 5).value = 23;
  p[4].operation.emplace(Op::kNop, 64);
  p[5].operation.emplace(Op::kConstant, 64, 1).value = 31;
  p[6].operation.emplace(Op::kReturn, 64);
  calls = {{1, {2, 2, 0, 64}, (1u << 1) | (1u << 5)}};
  const auto multiple = analyze();
  const auto input = multiple.ArgumentsAt(1);
  CHECK(input.size() == 1 && input[0].reg == 1 && input[0].definition == 1);
  const auto outputs = multiple.OutputsAt(1);
  CHECK(outputs.size() == 2 && multiple.bindings.size() == p.size());
  CHECK(outputs[0].site == 1 && outputs[0].reg == 1 && outputs[0].definition == p.size() + 1);
  CHECK(outputs[1].site == 1 && outputs[1].reg == 5 && outputs[1].definition == p.size() + 2);
  CHECK(multiple.bindings[2].left == outputs[0].definition);
  CHECK(multiple.bindings[2].right == outputs[1].definition);
  CHECK(!multiple.bindings[1].dead);

  // Bypassing the final X1 write exposes that output on one path. X5
  // is still overwritten on every path and remains a local.
  flow.leaders = 3;
  p[4].operation.emplace(Op::kZero, 64, 0, 2);
  p[4].target = 6;
  p[5].leader = 1;
  p[6].leader = 2;
  const auto bypass = analyze();
  const auto remaining = bypass.OutputsAt(1);
  CHECK(remaining.size() == 1 && remaining[0].reg == 5 && remaining[0].definition);
  CHECK(bypass.bindings.size() == p.size() && !bypass.bindings[2].left);
  CHECK(bypass.bindings[2].right == remaining[0].definition);

  // The helper reads X1 and ignores X5. Both definitions survive until
  // their next writes, but BL replaces the link used by the multiply-add.
  p.clear();
  p.resize(10);
  flow.leaders = 1;
  flow.calls = {3};
  constexpr auto link = arm64::kRegisters.link;
  p[0].operation.emplace(Op::kConstant, 64, 1).value = 17;
  p[1].operation.emplace(Op::kConstant, 64, 5).value = 23;
  p[2].operation.emplace(Op::kConstant, 64, link).value = 32;
  p[3].operation.emplace(Op::kCall, 64).value = 64;
  p[4].operation.emplace(Op::kMultiplyAdd, 64, 0, 1, 5, link);
  p[5].operation.emplace(Op::kConstant, 64, 5).value = 29;
  p[6].operation.emplace(Op::kConstant, 64, link).value = 96;
  p[7].operation.emplace(Op::kNop, 64);
  p[8].operation.emplace(Op::kConstant, 64, 1).value = 31;
  p[9].operation.emplace(Op::kReturn, 64);
  calls = {{3, {2, 2, 0, 64}}};
  const auto kept = analyze();
  const auto read_only = kept.ArgumentsAt(3);
  CHECK(read_only.size() == 1 && read_only[0].reg == 1 && read_only[0].definition == 1);
  CHECK(kept.bindings.size() == p.size());
  CHECK(kept.bindings[0].destination == 1 && kept.bindings[4].left == read_only[0].definition);
  CHECK(kept.bindings[1].destination == 2 && kept.bindings[4].right == 2);
  CHECK(!kept.bindings[4].accumulator);

  p[3].operation->relocated_call = true;
  const auto guarded = analyze();
  CHECK(guarded.ArgumentsAt(3).empty());
  if (!guarded.bindings.empty()) {
    const auto& b = guarded.bindings;
    CHECK(b.size() == p.size());
    CHECK(!b[0].dead && !b[0].destination && !b[4].left);
    CHECK(!b[1].dead && !b[1].destination && !b[4].right);
  }

  // Only X1 can reach RET without another write.
  p[3].operation->relocated_call = false;
  flow.leaders = 3;
  p[7].operation.emplace(Op::kZero, 64, 0, 2);
  p[7].target = 9;
  p[8].leader = 1;
  p[9].leader = 2;
  const auto exposed = analyze();
  const auto visible_argument = exposed.ArgumentsAt(3);
  CHECK(visible_argument.size() == 1 && visible_argument[0].reg == 1);
  CHECK(visible_argument[0].definition == 1 && exposed.bindings.size() == p.size());
  CHECK(!exposed.bindings[0].dead && exposed.bindings[0].destination == 1);
  CHECK(exposed.bindings[0].write_state && exposed.bindings[4].left == 1);
  CHECK(exposed.bindings[4].right == 2);

  // An unsummarized BL keeps the caller stateful. The tail helper reads
  // X0-X2 and replaces X0, X1 and X3. Only X2 must retain its old value.
  p.clear();
  p.resize(6);
  flow.leaders = 1;
  flow.calls = {0, 5};
  p[0].operation.emplace(Op::kCall, 64).value = 64;
  for (unsigned reg = 0; reg < 4; ++reg)
    p[reg + 1].operation.emplace(Op::kConstant, 64, reg).value = reg + 1;
  auto& tail = p[5].operation.emplace(Op::kTailCall, 64);
  tail.value = 128;
  calls = {{5, {7, 7, 0, 64}, (1u << 1) | (1u << 3)}};
  const auto stateful = analyze();
  const auto tail_args = stateful.ArgumentsAt(5);
  CHECK(tail_args.size() == 2 && stateful.bindings.size() == p.size());
  for (unsigned reg : {0u, 1u}) {
    CHECK(tail_args[reg].reg == reg && tail_args[reg].definition == reg + 2);
    CHECK(stateful.bindings[reg + 1].destination == tail_args[reg].definition);
  }
  CHECK(!stateful.bindings[3].destination && !stateful.bindings[3].dead);
  CHECK(stateful.bindings[4].dead);
  CHECK(!stateful.bindings[5].destination && !stateful.bindings[5].dead);
  CHECK(stateful.OutputsAt(5).empty());

  auto tail_barrier = [&] {
    const auto plan = analyze();
    CHECK(plan.ArgumentsAt(5).empty() && plan.OutputsAt(5).empty());
    if (plan.bindings.empty()) return;
    CHECK(plan.bindings.size() == p.size());
    for (unsigned i = 1; i <= 5; ++i)
      CHECK(!plan.bindings[i].destination && !plan.bindings[i].dead);
  };
  tail.relocated_call = true;
  tail_barrier();
  tail.relocated_call = false;
  tail.register_target = true;
  tail.left = 6;
  tail_barrier();
  tail.register_target = false;
  tail.link_modifier = native::LinkModifier::kProgramCounter;
  tail_barrier();
  tail.link_modifier = native::LinkModifier::kNone;
  calls.clear();
  tail_barrier();

  // A tail can consume the preceding BL result without an explicit X0 write.
  p.clear();
  p.resize(2);
  flow.calls = {0, 1};
  p[0].operation.emplace(Op::kCall, 64).value = 64;
  p[1].operation.emplace(Op::kTailCall, 64).value = 128;
  calls = {{0, {0, 0, 0, 32}}, {1, {1, 1, 0, 64}}};
  const auto chain = analyze();
  const auto forwarded_result = chain.ArgumentsAt(1);
  CHECK(chain.bindings.size() == p.size() && chain.bindings[0].destination == 1);
  CHECK(!chain.bindings[0].dead && chain.bindings[0].call_result_bits == 32);
  CHECK(forwarded_result.size() == 1 && forwarded_result[0].reg == 0);
  CHECK(forwarded_result[0].definition == chain.bindings[0].destination);
  CHECK(!chain.bindings[1].destination && !chain.bindings[1].dead);
  CHECK(chain.OutputsAt(1).empty());

  // Call uses are not limited to the three operands of an instruction.
  // Prepare the full integer argument bank in reverse order.
  p.clear();
  p.resize(10);
  flow.leaders = 1;
  flow.calls = {8};
  for (unsigned reg = 0; reg < 8; ++reg)
    p[7 - reg].operation.emplace(Op::kConstant, 64, reg).value = reg + 1;
  p[8].operation.emplace(Op::kCall, 64).value = 64;
  p[9].operation.emplace(Op::kReturn, 64);
  calls = {{8, {0xff, 0x55, 0, 64}, 0xfe}};
  native::ControlLayout layout;
  layout.scalars = analyze();
  native::PlanLocalDeclarations(layout);
  const auto arguments = layout.scalars.ArgumentsAt(8);
  CHECK(arguments.size() == 8);
  for (unsigned reg = 0; reg < 8; ++reg) {
    CHECK(arguments[reg].reg == reg && arguments[reg].definition == 8 - reg);
    CHECK(layout.scalars.bindings[7 - reg].initialize);
  }
  calls.push_back(calls.front());
  CHECK(analyze().call_arguments.empty());  // Duplicate summaries cannot justify replacement.
}

void TestStateScalarInlining() {
  for (unsigned bits : {32u, 64u}) {
    native::Flow flow;
    flow.leaders = 3;
    flow.graph.resize(7);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kAdd, bits, 0, 0, 1);
    p[1].operation.emplace(Op::kSub, bits, 0, 0, 2);
    p[2].operation.emplace(Op::kAdd, bits, 5, 0, 4);
    p[3].operation.emplace(Op::kStore, bits, 5, 3).memory.bits = bits;
    p[4].operation.emplace(Op::kZero, 64, 0, 6);
    p[4].target = 6;
    p[5].leader = 1;
    p[5].operation.emplace(Op::kReturn, 64);
    p[6].leader = 2;
    p[6].operation.emplace(Op::kReturn, 64);

    auto check = [&](bool fold) {
      auto linear = p;
      linear.resize(5);
      linear[4].operation.emplace(Op::kReturn, 64);
      linear[4].target = 0;
      const auto local = native::PlanScalarLocals(linear, arm64::kRegisters, abi::Aapcs64::scalar);
      auto layout = native::PlanControl(p);
      layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
      native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
      const native::ScalarPlan* plans[] = {&local, &layout.scalars};
      for (const auto* plan : plans) {
        CHECK(!plan->BodyInterface().result_bits && !plan->extra_outputs);
        const auto& b = plan->bindings;
        if (!fold) {
          for (const auto& binding : b) CHECK(!binding.inline_next);
          continue;
        }
        CHECK(b.size() >= 4 && b[0].inline_next && b[1].left == 1);
        CHECK(!b[0].write_state && !b[0].publish && !b[0].dead);
        // SUB feeds just one adjacent ADD, but X0 must be committed before STR.
        CHECK(b[1].write_state && !b[1].inline_next && b[2].left == 2);
        CHECK(b[2].write_state && !b[2].inline_next && b[3].left == 3);
      }
    };
    check(true);
    p[1].operation->right = 0;
    check(false);  // Both operands consume the sum.
    p[1].operation->right = 2;
    p[0].operation->bits = bits == 32 ? 64 : 32;
    check(false);
    p[0].operation->bits = bits;
    p[0].operation->flags = true;
    check(false);
    p[0].operation->flags = false;
    p[1].operation->flags = true;
    check(false);
    p[1].operation->flags = false;

    // Even an unrelated faulting access observes X0 before its replacement.
    p[2].operation = p[1].operation;
    p[1].operation.emplace(Op::kStore, bits, 4, 3).memory.bits = bits;
    p[3].operation->dst = 0;
    check(false);
  }
}

void TestJoinedScalarInlining() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(7);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 32, 0, 1);
  p[0].target = 4;
  p[1].leader = 1;
  auto& add = p[1].operation.emplace(Op::kAdd, 64, 0, 2, 3);
  auto& sub = p[2].operation.emplace(Op::kSub, 64, 0, 0, 4);
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 5;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kAdd, 64, 0, 5, 6);
  p[5].leader = 3;
  p[5].operation.emplace(Op::kSub, 64, 0, 0, 7);
  p[6].operation.emplace(Op::kReturn, 64);

  auto check = [&](bool adjacent) {
    native::ControlLayout layout;
    layout.points.resize(p.size());
    layout.points[0].transfer = native::Transfer::kGuard;
    layout.points[3].transfer = native::Transfer::kElse;
    layout.points[5].closes = 1;
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(layout.scalars.BodyInterface().result_bits == 64);
    native::PlanLocalDeclarations(layout, flow.graph, arm64::kRegisters);
    const auto& b = layout.scalars.bindings;
    CHECK(b.size() == p.size() && b[1].destination == 2 && b[2].left == 2);
    CHECK(b[2].right == (sub.right == 0 ? 2u : 0u));
    CHECK(b[1].inline_next == adjacent);
    // The other ADD is adjacent to the joined SUB but shares a Phi name.
    CHECK(b[4].destination && b[2].destination == b[4].destination);
    CHECK(b[5].left == b[4].destination && !b[4].inline_next && !b[2].inline_next);
    if (!adjacent) return;

    // A second consumer, even outside the binary operands, invalidates
    // substitution. Removing it and replanning must restore the decision.
    layout.scalars.call_arguments.push_back({3, 0, 2});
    native::PlanLocalDeclarations(layout, flow.graph, arm64::kRegisters);
    CHECK(!b[1].inline_next);
    layout.scalars.call_arguments.clear();
    native::PlanLocalDeclarations(layout, flow.graph, arm64::kRegisters);
    CHECK(b[1].inline_next);
    layout.points[5].label = true;
    native::PlanLocalDeclarations(layout, flow.graph, arm64::kRegisters);
    CHECK(!b[1].inline_next && !b[1].initialize);
    // Declaration placement cannot change the unique writer of the ADD,
    // or turn either arm of the Phi into its only writer.
    CHECK(b[1].OwnsDefinition(2) && !b[1].OwnsDefinition(3));
    CHECK(!b[2].OwnsDefinition(3) && !b[4].OwnsDefinition(5));
  };
  check(true);
  sub.right = 0;
  check(false);
  sub.right = 4;
  add.bits = 32;
  check(false);
  add.bits = 64;

  // The same diamond in a stateful body can inline the private arm
  // prefix, but neither definition of the shared Phi can move to its use.
  {
    auto state = flow;
    auto& g = state.graph;
    g[6].operation.emplace(Op::kStore, 64, 0, 3).memory.bits = 64;
    g.emplace_back().operation.emplace(Op::kReturn, 64);
    auto layout = native::PlanControl(g);
    layout.scalars = native::PlanScalarJoins(state, arm64::kRegisters, abi::Aapcs64::scalar);
    native::PlanLocalDeclarations(layout, g, arm64::kRegisters);
    CHECK(!layout.scalars.BodyInterface().result_bits);
    const auto& b = layout.scalars.bindings;
    CHECK(b.size() == g.size() && b[1].inline_next && b[2].left == 2);
    CHECK(b[2].destination && b[2].destination == b[4].destination);
    CHECK(!b[2].inline_next && !b[4].inline_next && b[5].left == b[4].destination);
    CHECK(b[5].write_state && !b[5].inline_next && b[6].left == 6);
    // The joined SUB replaces X0. Both arms feed a private Phi,
    // and only the SUB result is published before the store.
    CHECK(layout.local_selections.size() == 1);
    const auto& select = layout.local_selections.front();
    CHECK(select.guard == 0 && select.join == 5 && select.name == b[2].destination);
    CHECK(b[select.name - 1].selected && !b[select.name - 1].write_state);
    CHECK(!b[2].write_state && !b[4].write_state);
  }

  // Split the fallthrough arm without changing its operands or lexical scope.
  flow.leaders = 5;
  p[2].leader = 2;
  p[4].leader = 3;
  p[5].leader = 4;
  check(false);
}

void TestConditionalScalarResult() {
  for (unsigned bits : {32u, 64u}) {
    native::Flow flow;
    flow.leaders = 4;
    flow.graph.resize(5);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kZero, 64, 0, 1);
    p[0].target = 3;
    p[1].leader = 1;
    p[1].operation.emplace(Op::kAdd, bits, 0, 0, 1);
    p[2].operation.emplace(Op::kBranch, 64);
    p[2].target = 4;
    p[3].leader = 2;
    p[3].operation.emplace(Op::kSub, bits, 0, 0, 1);
    p[4].leader = 3;
    p[4].operation.emplace(Op::kReturn, 64);

    auto plan = [&] {
      auto layout = native::PlanControl(p);
      layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
      native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
      return layout;
    };
    auto layout = plan();
    CHECK(layout.scalars.BodyInterface().result_bits == bits);
    CHECK(layout.scalars.selection.predicate_count == 1 && layout.points.size() == p.size());

    // Replanning must revoke and restore the decision on the same layout.
    layout.points[3].label = true;
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.scalars.selection.predicate_count == 0);
    layout.points[3].label = false;
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.scalars.selection.predicate_count == 1);

    p[4].operation->link_modifier = native::LinkModifier::kStack;
    p[4].operation->pointer_action = native::PointerAction::kAuthenticateCodeA;
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.scalars.selection.predicate_count == 0);
    p[4].operation.emplace(Op::kReturn, 64);
    p[3].operation->bits = bits == 32 ? 64 : 32;
    auto direct = plan();
    CHECK(direct.scalars.BodyInterface().result_bits == 64);
    CHECK(direct.scalars.selection.predicate_count == 1);
    direct.scalars.interface_facts.result_bits = 32;
    native::PlanLocalDeclarations(direct, p, arm64::kRegisters);
    CHECK(direct.scalars.selection.predicate_count == 0);
    p[3].operation->bits = bits;

    // The taken arm now publishes X2 and leaves the incoming X0 intact.
    p[3].operation->dst = 2;
    const auto multiple = plan();
    CHECK(multiple.scalars.extra_outputs == (1u << 2));
    CHECK(multiple.scalars.selection.predicate_count == 0);

    // Even with a single output, the taken arm needs two source operations.
    p[3].operation->dst = 0;
    p.insert(p.begin() + 4, native::Point{});
    p[4].operation.emplace(Op::kXor, bits, 0, 0, 2);
    p[2].target = 5;
    const auto extended = plan();
    CHECK(extended.scalars.BodyInterface().result_bits == bits);
    CHECK(extended.scalars.selection.predicate_count == 1);
    // Both ADD operands read the same SUB result. Evaluate it once in
    // the taken arm and keep its local declaration inside that scope.
    p[4].operation.emplace(Op::kAdd, bits, 0, 0, 0);
    auto repeated = plan();
    const auto& selection = repeated.scalars.selection;
    CHECK(selection.predicate_count == 1 && selection.scoped);
    auto& arm = repeated.scalars.bindings;
    CHECK(arm.size() == p.size() && arm[3].destination == 4);
    CHECK(arm[3].initialize && !arm[3].inline_next);
    CHECK(arm[4].left == 4 && arm[4].right == 4);

    arm[4].right = 0;  // A stale binding would read the incoming X0.
    native::PlanLocalDeclarations(repeated, p, arm64::kRegisters);
    CHECK(selection.predicate_count == 0);
    arm[4].right = 4;
    native::PlanLocalDeclarations(repeated, p, arm64::kRegisters);
    CHECK(selection.predicate_count == 1 && selection.scoped);

    // An escaping use after the join prevents initialization in the arm.
    arm[5].left = 4;
    native::PlanLocalDeclarations(repeated, p, arm64::kRegisters);
    CHECK(!arm[3].initialize && selection.predicate_count == 0);

    // Move the join before the last operation. MUL consumes the shared Phi,
    // so both arms must define the same private name.
    p[2].target = 4;
    p[4].leader = 3;
    p[5].leader = 0;
    p[4].operation.emplace(Op::kMultiplyAdd, bits, 0, 0, 1, arm64::kRegisters.zero);
    auto suffix = plan();
    CHECK(suffix.scalars.BodyInterface().result_bits == bits);
    CHECK(suffix.scalars.selection.predicate_count == 1);
    auto& b = suffix.scalars.bindings;
    CHECK(b.size() == p.size());
    const auto phi = b[1].destination;
    CHECK(phi && b[3].destination == phi && b[4].left == phi);
    auto replan = [&] {
      native::PlanLocalDeclarations(suffix, p, arm64::kRegisters);
      return suffix.scalars.selection.predicate_count;
    };
    b[3].destination = phi == 2 ? 4 : 2;
    CHECK(replan() == 0);
    b[3].destination = phi;
    CHECK(replan() == 1);
    b[4].left = 0;
    CHECK(replan() == 0);

    // A common suffix can read the merged name twice without duplicating
    // either arm or evaluating the predicate twice.
    p[4].operation.emplace(Op::kAdd, bits, 0, 0, 0);
    const auto doubled = plan();
    CHECK(doubled.scalars.selection.predicate_count == 1);
    const auto& uses = doubled.scalars.bindings;
    CHECK(uses.size() == p.size() && uses[4].left && uses[4].left == uses[4].right);
    CHECK(uses[4].left == uses[1].destination && uses[4].right == uses[3].destination);

    // The widest arm owns the Phi even when the suffix reads only W0.
    p[3].operation->bits = bits == 32 ? 64 : 32;
    auto mixed = plan();
    CHECK(mixed.scalars.BodyInterface().result_bits == bits);
    CHECK(mixed.scalars.selection.predicate_count == 1);
    auto& merged = mixed.scalars.bindings;
    const unsigned wide = bits == 64 ? 2 : 4;
    CHECK(merged.size() == p.size());
    CHECK(mixed.scalars.selection.phi == wide && mixed.scalars.selection.phi_bits == 64);
    CHECK(merged[1].destination == wide && merged[3].destination == wide);
    CHECK(merged[4].left == wide && merged[4].right == wide);

    // Consistent references cannot make the narrow definition a valid owner.
    const unsigned narrow = bits == 32 ? 2 : 4;
    merged[1].destination = merged[3].destination = narrow;
    merged[4].left = merged[4].right = narrow;
    native::PlanLocalDeclarations(mixed, p, arm64::kRegisters);
    CHECK(mixed.scalars.selection.predicate_count == 0);

    // A NOP at the physical join leaves no live consumer before RET.
    p[3].operation->bits = bits;
    p[4].operation.emplace(Op::kNop, 64);
    const auto empty_suffix = plan();
    const auto& terminal = empty_suffix.scalars.selection;
    CHECK(terminal.predicate_count == 1 && terminal.join == 4 && !terminal.phi);

    auto stale = empty_suffix;
    stale.scalars.bindings.resize(p.size());
    stale.scalars.bindings[4].left = 2;
    native::PlanLocalDeclarations(stale, p, arm64::kRegisters);
    CHECK(!stale.scalars.selection.predicate_count);

    auto effect = empty_suffix;
    p[4].operation.emplace(Op::kStore, bits, 0, 2);
    native::PlanLocalDeclarations(effect, p, arm64::kRegisters);
    CHECK(!effect.scalars.selection.predicate_count);
    p[4].operation.emplace(Op::kNop, 64);

    // An empty taken arm forwards the entire entry X0 past the join.
    p[3].operation.emplace(Op::kNop, 64);
    auto passthrough = plan();
    const auto& selected = passthrough.scalars.selection;
    CHECK(selected.predicate_count == 1 && selected.join == 4 && !selected.phi);
    CHECK(passthrough.scalars.interface_facts.result_bits == 64);
    passthrough.scalars.interface_facts.wide_inputs &= ~1u;
    native::PlanLocalDeclarations(passthrough, p, arm64::kRegisters);
    CHECK(!selected.predicate_count);

    // A second block inside the otherwise transparent suffix is a boundary.
    flow.leaders = 5;
    p.insert(p.begin() + 5, native::Point{});
    p[5].leader = 4;
    p[5].operation.emplace(Op::kNop, 64);
    CHECK(!plan().scalars.selection.predicate_count);
  }

  // CBZ skips the only update. Even when ADD reads X2 instead of X0,
  // the bypass still needs the full incoming X0 at RET.
  for (unsigned left : {0u, 2u}) {
    native::Flow flow;
    flow.leaders = 3;
    flow.graph.resize(3);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kZero, 64, 0, 1);
    p[0].target = 2;
    p[1].leader = 1;
    p[1].operation.emplace(Op::kAdd, 64, 0, left, 1);
    p[2].leader = 2;
    p[2].operation.emplace(Op::kReturn, 64);

    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    auto replan = [&] {
      native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
      return layout.scalars.selection.predicate_count;
    };
    auto& scalar = layout.scalars.interface_facts;
    CHECK(scalar.result_bits == 64 && (scalar.inputs & 1) && (scalar.wide_inputs & 1));
    CHECK(replan() == 1);
    CHECK(layout.scalars.selection.target == 2 && layout.scalars.selection.join == 2 &&
          layout.scalars.selection.fallthrough_end == 2);
    const auto original = scalar;
    scalar.wide_inputs &= ~1u;
    CHECK(replan() == 0);
    scalar = original;
    scalar.inputs &= ~1u;
    scalar.wide_inputs &= ~1u;
    CHECK(replan() == 0);
    scalar = original;
    CHECK(replan() == 1);

    CHECK(layout.points.size() == p.size() && layout.points[2].closes == 1);
    layout.points[2].closes = 0;
    CHECK(replan() == 0);
    layout.points[2].closes = 1;
    CHECK(replan() == 1);

    // A stale scalar signature cannot justify discarding a memory write.
    p[1].operation.emplace(Op::kStore, 64, 0, 2);
    CHECK(replan() == 0);

    // Both paths now reach MUL. Its X0 is either the incoming value or
    // the ADD result, while X1 must still read the original argument.
    p[1].operation.emplace(Op::kAdd, 64, 0, left, 1);
    p[2].operation.emplace(Op::kMultiplyAdd, 64, 0, 0, 1, arm64::kRegisters.zero);
    p.emplace_back().operation.emplace(Op::kReturn, 64);
    layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(replan() == 1);
    CHECK(layout.scalars.selection.target == 2 && layout.scalars.selection.join == 2 &&
          layout.scalars.selection.fallthrough_end == 2);
    const auto inputs = scalar;
    scalar.inputs &= ~1u;
    scalar.wide_inputs &= ~1u;
    CHECK(replan() == 0);
    scalar = inputs;
    CHECK(replan() == 1);

    auto& bindings = layout.scalars.bindings;
    if (bindings.empty()) bindings.resize(p.size());
    CHECK(bindings.size() == p.size() && !bindings[2].right);
    bindings[2].right = 2;  // The ADD cannot define X1 on either path.
    CHECK(replan() == 0);
    bindings[2].right = 0;
    CHECK(replan() == 1);
    p[2].operation.emplace(Op::kStore, 64, 0, 2);
    CHECK(replan() == 0);
  }

  // The first CBZ either shares the SUB target or short-circuits to ADD.
  for (unsigned first_target : {4u, 2u}) {
    native::Flow flow;
    flow.leaders = 5;
    flow.graph.resize(6);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kZero, 64, 0, 1);
    p[0].target = first_target;
    p[1].leader = 1;
    p[1].operation.emplace(Op::kZero, 64, 0, 0);
    p[1].target = 4;
    p[2].leader = 2;
    p[2].operation.emplace(Op::kAdd, 64, 0, 0, 1);
    p[3].operation.emplace(Op::kBranch, 64);
    p[3].target = 5;
    p[4].leader = 3;
    p[4].operation.emplace(Op::kSub, 64, 0, 0, 1);
    p[5].leader = 4;
    p[5].operation.emplace(Op::kReturn, 64);

    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(layout.scalars.BodyInterface().result_bits == 64 && layout.points.size() == p.size());
    auto replan = [&] {
      native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
      return layout.scalars.selection.predicate_count;
    };
    CHECK(replan() == 2);
    const auto first = layout.points[0];
    layout.points[0].after = native::PredicateJoin::kLeaf;
    CHECK(replan() == 0);
    layout.points[0] = first;
    CHECK(replan() == 2);
    ++layout.points[0].grouping;  // Unmatched opening parenthesis.
    CHECK(replan() == 0);
    layout.points[0] = first;
    CHECK(replan() == 2);
    p[0].target = 5;  // Bypasses both result definitions.
    CHECK(replan() == 0);
  }
}

void TestScalarShiftSelection() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(6);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 1);
  p[0].target = 3;
  p[1].leader = 1;
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  p[4].leader = 3;
  auto plan = [&] {
    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    return layout;
  };
  constexpr Op shifts[] = {Op::kLsr, Op::kLsl, Op::kAsr, Op::kRor};
  for (unsigned bits : {32u, 64u}) {
    for (unsigned i = 0; i < 4; ++i) {
      p.resize(5);
      auto& first = p[1].operation.emplace(shifts[i], bits, 0, 0, 1);
      p[3].operation.emplace(shifts[(i + 1) % 4], bits, 0, 0, 1);
      p[4].operation.emplace(Op::kReturn, 64);
      const auto direct = plan();
      CHECK(direct.scalars.BodyInterface().result_bits == bits);
      CHECK(direct.scalars.selection.predicate_count == 1 && !direct.scalars.selection.phi);

      // Recheck the operation even when the previous scalar proof is present.
      auto reject = [&] {
        auto stale = direct;
        native::PlanLocalDeclarations(stale, p, arm64::kRegisters);
        CHECK(!stale.scalars.selection.predicate_count);
      };
      first.flags = true;
      reject();
      first.flags = false;
      first.left_stack = true;
      reject();
      first.left_stack = false;
      first.right_extension.width = 16;
      reject();
      first.right_extension.width = 0;

      p[4].operation.emplace(shifts[(i + 2) % 4], bits, 0, 0, 2);
      p.emplace_back().operation.emplace(Op::kReturn, 64);
      const auto joined = plan();
      const auto& selection = joined.scalars.selection;
      CHECK(selection.predicate_count == 1 && selection.phi && selection.phi_bits == bits);
      CHECK(selection.phi_use == 4 && selection.left && !selection.right);
      const auto& b = joined.scalars.bindings;
      CHECK(b.size() == p.size() && b[4].left == selection.phi);
      CHECK(b[1].destination == selection.phi && b[3].destination == selection.phi);
    }
  }
}

void TestMultiPhiSelection() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(9);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 1);
  p[0].target = 4;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kAdd, 64, 2, 0, 1);
  p[2].operation.emplace(Op::kXor, 64, 3, 4, 5);
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 6;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kSub, 64, 2, 0, 1);
  p[5].operation.emplace(Op::kOr, 64, 3, 4, 5);
  p[6].leader = 3;
  p[6].operation.emplace(Op::kAdd, 64, 0, 2, 3);
  p[7].operation.emplace(Op::kStore, 64, 0, 6).memory.bits = 64;
  p[8].operation.emplace(Op::kReturn, 64);

  auto plan = [&] {
    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    return layout;
  };
  auto check = [&](bool reversed) {
    const auto layout = plan();
    CHECK(layout.local_selections.size() == 1 && layout.selection_values.size() == 2);
    const auto& select = layout.local_selections.front();
    CHECK(select.guard == 0 && select.last == 0 && select.target == 4 && select.join == 6);
    CHECK(!select.first_value && select.value_count == 2);
    CHECK(select.name == layout.selection_values.front().name);
    CHECK(select.name != layout.selection_values.back().name);
    const auto& b = layout.scalars.bindings;
    CHECK(b.size() == p.size() && b[6].left && b[6].right && b[6].left != b[6].right);
    const native::StructuredFunction function{p, layout, p.size(), artifact::ByteOrder::kLittle};
    const auto text = std::get<artifact::Source>(arm64::Render(function)).text;
    const auto guard = text.find("const bool take0 = ");
    CHECK(guard != std::string::npos && text.find("const bool take0", guard + 1) == std::string::npos);
    const auto suffix = text.find(" = value" + std::to_string(b[6].left) +
                                  " + value" + std::to_string(b[6].right));
    CHECK(suffix != std::string::npos);
    auto first_write = suffix;
    auto last_value = guard;
    for (const native::SelectionValue& value : layout.selection_values) {
      const auto fall = value.fallthrough_begin;
      CHECK((fall == 1 || fall == 2) && value.fallthrough_end == fall + 1);
      const auto taken = reversed ? 6 - fall : fall + 3;
      CHECK(value.taken_begin == taken && value.taken_end == taken + 1);
      CHECK(value.name == b[fall].destination && value.name == b[taken].destination);
      CHECK(value.name == (fall == 1 ? b[6].left : b[6].right));
      CHECK(b[fall].write_state && b[taken].write_state && b[value.name - 1].selected);
      CHECK(p[value.name - 1].operation->bits == 64);
      const auto name = "value" + std::to_string(value.name);
      const auto init = text.find("const u64 " + name + " = take0 ? ");
      const auto write = text.find("s.x" + std::to_string(fall + 1) + " = " + name + ";");
      CHECK(guard < init && init < write && write < suffix);
      const auto split = text.find(" : ", init);
      CHECK(text.find(fall == 1 ? " - " : " | ", init) < split);
      CHECK(text.find(fall == 1 ? " + " : " ^ ", split) < text.find(';', init));
      first_write = std::min(first_write, write);
      last_value = std::max(last_value, init);
    }
    CHECK(last_value < first_write);
  };
  check(false);
  // Reverse the taken arm and give each Phi one narrow contribution.
  p[1].operation->bits = 32;
  p[4].operation.emplace(Op::kOr, 32, 3, 4, 5);
  p[5].operation.emplace(Op::kSub, 64, 2, 0, 1);
  check(true);

  // Replan in place. Losing only the second result must cancel the entire
  // group, including the first result's selected declaration.
  {
    auto layout = plan();
    auto& bindings = layout.scalars.bindings;
    const auto right = bindings[6].right;
    bindings[6].right = 0;
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.local_selections.empty() && layout.selection_values.empty());
    CHECK(!bindings[right - 1].selected && !bindings[bindings[6].left - 1].selected);
    bindings[6].right = right;
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.local_selections.size() == 1 && layout.selection_values.size() == 2);
    CHECK(bindings[right - 1].selected && bindings[bindings[6].left - 1].selected);
  }
  auto reject = [&] {
    const auto layout = plan();
    CHECK(layout.local_selections.empty() && layout.selection_values.empty());
  };
  p[2].operation->left = 2;  // Reads the preceding W2 definition.
  reject();
  p[2].operation->left = 4;
  p[1].operation->left = 3;  // Reads entry X3 before its selected write.
  reject();
  p[1].operation->left = 0;
  p[1].operation->flags = true;
  reject();
  p[1].operation->flags = false;
  p[4].operation->dst = 7;
  reject();
}

void TestStatePhiSelection() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(7);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 1);
  p[0].target = 4;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kNop, 64);
  p[2].operation.emplace(Op::kAdd, 32, 2, 0, 1);
  p[3].operation.emplace(Op::kBranch, 64);
  p[3].target = 5;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kConstant, 64, 2).value = std::uint64_t{1} << 40;
  p[5].leader = 3;
  p[5].operation.emplace(Op::kStore, 64, 2, 3).memory.bits = 64;
  p[6].operation.emplace(Op::kReturn, 64);

  auto plan = [&] {
    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(!layout.scalars.BodyInterface().result_bits && !layout.scalars.extra_outputs);
    return layout;
  };
  auto published = [&](unsigned name) {
    auto layout = plan();
    CHECK(layout.local_selections.size() == 1);
    const auto& select = layout.local_selections.front();
    CHECK(select.guard == 0 && select.last == 0 && select.target == 4 && select.join == 5);
    CHECK(select.name == name);
    const auto& b = layout.scalars.bindings;
    CHECK(b.size() == p.size() && b[5].left == name);
    CHECK(b[2].destination == name && b[4].destination == name);
    CHECK(b[2].write_state && b[4].write_state);
    // One selected owner publishes X2. The W arm must widen to its X slot.
    const auto owner = select.name - 1;
    CHECK(b[owner].selected && b[owner].write_state && p[owner].operation->dst == 2);
    CHECK(p[owner].operation->bits == 64 && b[2].selected != b[4].selected);
    return layout;
  };
  published(5);
  p[2].operation->bits = 64;
  p[4].operation.emplace(Op::kSub, 32, 2, 0, 1);
  published(3);

  // The first ADD is private to the arm. Only its consumer publishes.
  p[1].operation.emplace(Op::kAdd, 64, 2, 0, 4);
  p[2].operation.emplace(Op::kSub, 64, 2, 2, 1);
  const auto chain = published(3);
  CHECK(chain.scalars.bindings[1].inline_next && !chain.scalars.bindings[1].write_state);
  CHECK(chain.scalars.bindings[2].left == 2);

  auto reject = [&](native::ControlLayout layout) {
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.local_selections.empty() && !layout.scalars.bindings[2].selected);
  };
  auto stale = chain;
  stale.scalars.bindings[4].write_state = false;
  reject(stale);
  stale = chain;
  stale.scalars.bindings[2].entry_value = true;
  reject(stale);
  stale = chain;
  stale.points[4].label = true;
  reject(stale);
  stale = chain;
  stale.points[1].loop = native::LoopKind::kUnconditional;
  reject(stale);
  p[4].operation->dst = 6;
  reject(chain);
  p[4].operation->dst = 2;
  p[1].operation.emplace(Op::kStore, 64, 0, 3).memory.bits = 64;
  p[2].operation->left = 0;
  CHECK(plan().local_selections.empty());
}

void TestLocalPhiSelection() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(7);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 1);
  p[0].target = 3;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kAdd, 64, 2, 0, 1);
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  p[3].operation.emplace(Op::kSub, 64, 2, 0, 1);
  p[4].leader = 3;
  p[4].operation.emplace(Op::kMultiplyAdd, 64, 0, 2, 2, arm64::kRegisters.zero);
  auto& update = p[5].operation.emplace(Op::kAdd, 64, 2, 1);
  update.immediate = true;
  update.value = 1;
  p[6].operation.emplace(Op::kReturn, 64);

  auto plan = [&] {
    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    return layout;
  };
  // MUL uses the selected X2 twice. Only the later ADD publishes X2.
  auto layout = plan();
  CHECK(layout.scalars.computation.result_bits == 64 && layout.scalars.extra_outputs == 4);
  auto& b = layout.scalars.bindings;
  CHECK(b.size() == p.size() && b[1].destination && b[1].destination == b[3].destination);
  const auto name = b[1].destination;
  CHECK(b[4].left == name && b[4].right == name && !b[5].destination);
  CHECK(layout.local_selections.size() == 1);
  const auto& selection = layout.local_selections.front();
  CHECK(selection.guard == 0 && selection.join == 4 && selection.name == name);

  b[3].destination = name == 2 ? 4 : 2;
  native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
  CHECK(layout.local_selections.empty());

  // Without the final overwrite, the same two arm writes must publish
  // X2 as well as supply both operands of MUL. No private Phi owns X2.
  {
    auto pinned = flow;
    auto& points = pinned.graph;
    points.erase(points.begin() + 5);
    auto published = native::PlanControl(points);
    published.scalars = native::PlanScalarJoins(pinned, arm64::kRegisters, abi::Aapcs64::scalar);
    constexpr unsigned x2 = 1u << 2;
    CHECK(published.scalars.computation.result_bits == 64);
    CHECK(published.scalars.extra_outputs == x2 && published.scalars.local_outputs == x2);
    CHECK(published.scalars.wide_local_outputs == x2 && !published.scalars.entry_constants);
    native::PlanLocalDeclarations(published, points, arm64::kRegisters);
    CHECK(published.local_selections.size() == 1);
    const auto& output = published.local_selections.front();
    CHECK(output.guard == 0 && output.last == 0 && output.join == 4);
    CHECK(output.name == 0 && output.output == 2);

    auto reject = [&](native::ControlLayout stale) {
      native::PlanLocalDeclarations(stale, points, arm64::kRegisters);
      CHECK(stale.local_selections.empty());
    };
    auto stale = published;
    stale.points[3].label = true;  // An extra entry can bypass the guard.
    reject(stale);
    stale = published;
    stale.scalars.entry_constants |= x2;
    reject(stale);
    stale = published;
    stale.scalars.extra_outputs = 0;
    reject(stale);
    stale = published;
    stale.scalars.local_outputs = 0;
    reject(stale);
    stale = published;
    stale.scalars.computation.inputs |= x2;
    reject(stale);
    points[4].operation->dst = 2;
    reject(published);
    points[4].operation->dst = 0;
    points[3].operation->dst = 3;
    reject(published);
    points[3].operation->dst = 2;
    points[2].target = 5;  // The fallthrough arm now skips MUL.
    reject(published);
  }

  // A new block inside the fallthrough arm breaks the single-block proof.
  p.insert(p.begin() + 1, native::Point{});
  p[0].target = 4;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kNop, 64);
  p[2].leader = 2;
  p[3].target = 5;
  p[4].leader = 3;
  p[5].leader = 4;
  flow.leaders = 5;
  CHECK(plan().local_selections.empty());

  // Both CBZ instructions select the same SUB arm. The merged X2 is
  // consumed by MUL before the final X2 write.
  p[1].operation.emplace(Op::kZero, 64, 0, 0);
  p[1].target = 4;
  auto check_guard = [&](const native::ControlLayout& result, unsigned guard) {
    CHECK(result.local_selections.size() == 1);
    const auto& local = result.local_selections.front();
    CHECK(local.guard == guard && local.last == 1 && local.join == 5);
    const auto& bindings = result.scalars.bindings;
    CHECK(bindings.size() == p.size() && local.name);
    CHECK(bindings[2].destination == local.name && bindings[4].destination == local.name);
    CHECK(bindings[5].left == local.name && bindings[5].right == local.name);
  };
  auto compound = plan();
  check_guard(compound, 0);
  auto replan = [&] {
    native::PlanLocalDeclarations(compound, p, arm64::kRegisters);
  };
  // Retargeting the first leaf to ADD reverses the short-circuit decision.
  p[0].target = 2;
  replan();
  CHECK(compound.local_selections.empty());
  p[0].target = 4;
  replan();
  check_guard(compound, 0);
  ++compound.points[0].grouping;
  replan();
  CHECK(compound.local_selections.empty());

  // The outer guard now skips MUL too. Only the inner guard owns the Phi.
  p[0].target = 6;
  p[6].leader = 5;
  flow.leaders = 6;
  check_guard(plan(), 1);
  p[0].target = 4;
  p[1].target = 0;
  p[6].leader = 0;

  // Remove the split and leave an observable store before the ADD.
  p[2].leader = 0;
  p[4].leader = 2;
  p[5].leader = 3;
  flow.leaders = 4;
  p[1].operation.emplace(Op::kStore, 64, 0, 1);
  CHECK(plan().local_selections.empty());

  // The live ADD overwrites X2 without reading it. Let the scalar analysis
  // prove the preceding write dead before selecting the two live definitions.
  for (auto kind : {Op::kConstant, Op::kXor}) {
    if (kind == Op::kConstant)
      p[1].operation.emplace(kind, 64, 2).value = 17;
    else
      p[1].operation.emplace(kind, 64, 2, 0, 1);
    const auto skipped = plan();
    const auto& bindings = skipped.scalars.bindings;
    CHECK(bindings.size() == p.size() && bindings[1].dead && !bindings[1].destination);
    CHECK(skipped.local_selections.size() == 1);
    const auto& local = skipped.local_selections.front();
    CHECK(local.guard == 0 && local.last == 0 && local.join == 5 && local.name);
    CHECK(bindings[2].destination == local.name && bindings[4].destination == local.name);
    CHECK(bindings[5].left == local.name && bindings[5].right == local.name);

    auto stale = skipped;
    stale.scalars.bindings[1].left = local.name;
    native::PlanLocalDeclarations(stale, p, arm64::kRegisters);
    CHECK(stale.local_selections.empty());

    // A stale dead flag must never authorize skipping an observable store.
    auto effect = skipped;
    p[1].operation.emplace(Op::kStore, 64, 2, 0);
    native::PlanLocalDeclarations(effect, p, arm64::kRegisters);
    CHECK(effect.local_selections.empty());
  }
}

void TestScalarSelectionGap() {
  native::Flow flow;
  flow.leaders = 4;
  flow.graph.resize(7);
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 1);
  p[0].target = 5;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kAdd, 64, 0, 0, 1);
  p[2].operation.emplace(Op::kNop, 64);
  auto& mul = p[3].operation.emplace(Op::kMultiplyAdd, 64, 0, 0, 1, arm64::kRegisters.zero);
  p[4].operation.emplace(Op::kBranch, 64);
  p[4].target = 6;
  p[5].leader = 2;
  p[5].operation.emplace(Op::kSub, 64, 0, 0, 1);
  p[6].leader = 3;
  p[6].operation.emplace(Op::kReturn, 64);

  auto plan = [&] {
    auto layout = native::PlanControl(p);
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(layout.scalars.BodyInterface().result_bits == 64);
    native::PlanLocalDeclarations(layout, p, arm64::kRegisters);
    CHECK(layout.points.size() == p.size() && layout.scalars.bindings.size() == p.size());
    return layout;
  };
  const auto flat = plan();
  const auto& b = flat.scalars.bindings;
  CHECK(b[1].destination == 2 && b[1].inline_next && !b[2].inline_next);
  CHECK(b[3].left == 2 && !b[3].right);
  CHECK(flat.scalars.selection.predicate_count == 1 && !flat.scalars.selection.scoped);

  // Replan each corruption independently from the valid selection.
  auto stale = flat;
  stale.scalars.bindings[3].left = 3;  // The NOP cannot define X0.
  native::PlanLocalDeclarations(stale, p, arm64::kRegisters);
  CHECK(!stale.scalars.bindings[1].inline_next && !stale.scalars.selection.predicate_count);
  for (bool label : {false, true}) {
    auto boundary = flat;
    boundary.points[2].label = label;
    boundary.points[2].closes = label ? 0 : 1;
    native::PlanLocalDeclarations(boundary, p, arm64::kRegisters);
    CHECK(!boundary.scalars.bindings[1].inline_next);
    CHECK(!boundary.scalars.selection.predicate_count);
  }

  // Squaring the sum needs a local even across a transparent NOP.
  mul.right = 0;
  const auto square = plan();
  CHECK(square.scalars.bindings[3].left == 2 && square.scalars.bindings[3].right == 2);
  CHECK(!square.scalars.bindings[1].inline_next && square.scalars.bindings[1].initialize);
  CHECK(square.scalars.selection.predicate_count == 1 && square.scalars.selection.scoped);
  mul.right = 1;

  flow.leaders = 5;
  p[2].leader = 2;
  p[5].leader = 3;
  p[6].leader = 4;
  const auto split = plan();
  CHECK(!split.scalars.bindings[1].inline_next && !split.scalars.selection.predicate_count);
}

void TestLocalDeclarations() {
  using native::Transfer;
  using Kind = native::LayoutRange::Kind;
  auto layout = [](std::size_t size) {
    native::ControlLayout plan;
    plan.points.resize(size);
    plan.scalars.bindings.resize(size);
    return plan;
  };
  // Plan a fresh copy so each variant starts with unmarked bindings.
  auto initializes = [](native::ControlLayout plan, std::size_t site) {
    native::PlanLocalDeclarations(plan);
    return plan.scalars.bindings[site].initialize;
  };

  auto linear = layout(4);
  auto& b = linear.scalars.bindings;
  b[1].destination = 2;
  b[2].left = 2;
  b[3].right = 2;
  CHECK(initializes(linear, 1));
  b[0].accumulator = 2;
  CHECK(!initializes(linear, 1));  // One earlier read defeats both later uses.
  b[0].accumulator = 0;
  b[2].destination = 2;
  CHECK(!initializes(linear, 1));  // Multiple writes even within one scope.
  b[2].destination = 0;
  linear.points[2].label = true;
  CHECK(!initializes(linear, 1));

  // The first W write initializes a mutable X local. The later wider
  // definition owns the name and width, but not the declaration site.
  {
    native::Flow flow;
    flow.graph.resize(5);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kAdd, 32, 8, 1, 2);
    p[1].operation.emplace(Op::kZero, 64, 0, 3);
    p[1].target = 3;
    p[2].operation.emplace(Op::kSub, 64, 8, 8, 4);
    p[3].operation.emplace(Op::kAdd, 64, 0, 8, 5);
    p[4].operation.emplace(Op::kReturn, 64);
    auto plan = layout(p.size());
    plan.points[1].transfer = Transfer::kGuard;
    plan.points[3].closes = 1;
    auto& values = plan.scalars.bindings;
    values[0].destination = values[2].destination = 3;
    values[2].left = values[3].left = 3;
    auto placed = [&] {
      native::PlanLocalDeclarations(plan, p, arm64::kRegisters);
      CHECK(!values[0].initialize && !values[2].initialize);
      CHECK(values[0].declares_mutable == values[2].declared_in_body);
      return values[0].declares_mutable;
    };
    CHECK(placed());
    const native::StructuredFunction function{p, plan, p.size(), artifact::ByteOrder::kLittle};
    const auto text = std::get<artifact::Source>(arm64::Render(function)).text;
    const auto first = text.find("u64 value3 = u32(");
    const auto guard = text.find("if (");
    const auto update = text.find("value3 = value3 - ");
    CHECK(first < guard && guard < update && update != std::string::npos);
    CHECK(text.find("u64 value3;") == std::string::npos && text.find("const u64 value3") == std::string::npos);
    values[0].right = 3;
    CHECK(!placed());  // Old value read before the first write.
    values[0].right = 0;
    values[2].entry_value = true;
    CHECK(!placed());
    values[2].entry_value = false;
    plan.points[3].label = true;
    CHECK(!placed());  // Fallback clears both marks.
    plan.points[3].label = false;
    CHECK(placed());
    plan.points[0].loop = native::LoopKind::kPostTest;
    plan.points[4].transfer = Transfer::kRepeat;
    CHECK(!placed());  // Do not reinitialize a loop-carried local.
    plan.points[0].loop = native::LoopKind::kNone;
    plan.points[4].transfer = Transfer::kOriginal;
    plan.points[0].transfer = Transfer::kGuard;
    CHECK(!placed());
  }

  // Even with a plain transfer in the layout, a conditional jump can
  // bypass the first physical write and enter the other arm.
  {
    native::Flow flow;
    flow.leaders = 4;
    flow.graph.resize(5);
    auto& p = flow.graph;
    p[0].operation.emplace(Op::kZero, 64, 0, 3);
    p[0].target = 3;
    p[1].leader = 1;
    p[1].operation.emplace(Op::kAdd, 64, 0, 1, 2).flags = true;
    p[2].operation.emplace(Op::kBranch, 64);
    p[2].target = 4;
    p[3].leader = 2;
    p[3].operation.emplace(Op::kSub, 64, 0, 1, 2);
    p[4].leader = 3;
    p[4].operation.emplace(Op::kReturn, 64);
    native::ControlLayout plan;
    plan.points.resize(p.size());
    plan.points[3].label = plan.points[4].label = true;
    const auto result = native::PlanStatefulInterface(flow, plan, arm64::kRegisters, abi::Aapcs64::scalar);
    CHECK(result.joined_result && result.joined_initializer == SIZE_MAX);
  }

  auto argument = layout(4);
  argument.points[0].transfer = Transfer::kGuard;
  argument.points[3].closes = 1;
  argument.scalars.bindings[1].destination = 2;
  argument.scalars.call_arguments = {{2, 5, 2}};
  CHECK(initializes(argument, 1));
  argument.scalars.call_arguments[0].site = 3;
  CHECK(!initializes(argument, 1));  // The call is outside the definition scope.
  argument.points.clear();
  CHECK(initializes(argument, 1));  // Straight-line layout has no scope table.

  auto branch = layout(6);
  branch.points[0].transfer = Transfer::kGuard;
  branch.points[3].transfer = Transfer::kElse;
  branch.points[5].closes = 1;
  auto& arms = branch.scalars.bindings;
  arms[1].destination = 2;
  arms[2].left = 2;
  CHECK(initializes(branch, 1));
  arms[4].right = 2;
  CHECK(!initializes(branch, 1));  // Same depth, sibling scope.
  arms[4].right = 0;
  arms[5].accumulator = 2;
  CHECK(!initializes(branch, 1));  // Outside the guard.
  arms[4].destination = 2;
  // Neither write may declare the shared Phi destination.
  CHECK(!initializes(branch, 1));
  CHECK(!initializes(branch, 4));

  auto repeat = layout(3);
  repeat.points[0].loop = native::LoopKind::kPostTest;
  repeat.points[2].transfer = Transfer::kRepeat;
  repeat.scalars.bindings[0].destination = 1;
  repeat.scalars.bindings[1].left = 1;
  CHECK(initializes(repeat, 0));
  repeat.scalars.bindings[2].left = 1;
  CHECK(!initializes(repeat, 0));  // The condition is outside the do block.

  repeat.points[0].loop = native::LoopKind::kUnconditional;
  repeat.points[2].transfer = Transfer::kExitTest;
  CHECK(initializes(repeat, 0));  // The break test is inside the loop.

  auto grouped = layout(6);
  grouped.points[0].transfer = Transfer::kGuard;
  grouped.scalars.bindings[1].destination = 2;
  grouped.points[2].closes = 1;
  grouped.points[2].transfer = Transfer::kGuard;
  grouped.points[2].after = native::PredicateJoin::kAnd;
  grouped.points[5].closes = 1;
  native::PlanLocalDeclarations(grouped);
  CHECK(grouped.scalars.bindings[1].initialize);
  // A use on the second short-circuit leaf invalidates the old plan.
  grouped.scalars.bindings[3].left = 2;
  native::PlanLocalDeclarations(grouped);
  CHECK(!grouped.scalars.bindings[1].initialize);

  auto scoped = layout(4);
  scoped.ranges = {{Kind::kBlock, 0, 1}, {Kind::kBeginScope}, {Kind::kBlock, 1, 3},
                   {Kind::kEndScope}, {Kind::kBlock, 3, 4}};
  scoped.scalars.bindings[0].destination = 1;
  scoped.scalars.bindings[1].destination = 2;
  scoped.scalars.bindings[2].left = 1;
  scoped.scalars.bindings[3].left = 2;
  CHECK(initializes(scoped, 0));
  CHECK(!initializes(scoped, 1));

  // Emit physical instruction 2 before 1, retaining the original binding IDs.
  auto reordered = layout(3);
  reordered.ranges = {{Kind::kBlock, 0, 1}, {Kind::kBlock, 2, 3}, {Kind::kBlock, 1, 2}};
  auto& order = reordered.scalars.bindings;
  order[2].destination = 3;
  order[1].left = 3;
  CHECK(initializes(reordered, 2));
  order[1] = {};
  order[2] = {};
  order[1].destination = 2;
  order[2].left = 2;
  CHECK(!initializes(reordered, 1));

  // The two inner arms share a name used after their join, still inside
  // the outer guard. Replanning must clear stale declarations on fallback.
  auto nested = layout(7);
  nested.points[0].transfer = Transfer::kGuard;
  nested.points[1].transfer = Transfer::kGuard;
  nested.points[3].transfer = Transfer::kElse;
  nested.points[5].closes = 1;
  nested.points[6].closes = 1;
  auto& shared = nested.scalars.bindings;
  shared[2].destination = shared[4].destination = 3;
  shared[5].left = 3;
  auto check_nested = [&] {
    native::PlanLocalDeclarations(nested);
    const auto& declarations = nested.local_declarations;
    CHECK(declarations.size() == 1);
    CHECK(declarations[0].scope == 1 && declarations[0].name == 3);
    CHECK(!shared[2].initialize && !shared[4].initialize);
  };
  check_nested();
  shared[6].right = 3;
  native::PlanLocalDeclarations(nested);
  CHECK(nested.local_declarations.empty());  // Only a prologue declaration remains.
  shared[6].right = 0;
  check_nested();
  nested.points[6].label = true;
  native::PlanLocalDeclarations(nested);
  CHECK(nested.local_declarations.empty());

  // Opening ordinals follow emission order: guard 1, loop 2, else 3,
  // lambda 4. Within the lambda, name 5 is emitted before name 2.
  auto ranges = layout(16);
  ranges.points[0].transfer = Transfer::kGuard;
  ranges.ranges = {{Kind::kBlock, 0, 1}, {Kind::kLoop}, {Kind::kBlock, 10, 13},
                   {Kind::kEnd}, {Kind::kElse}, {Kind::kBlock, 7, 10},
                   {Kind::kBeginScope}, {Kind::kBlock, 4, 7}, {Kind::kBlock, 1, 4},
                   {Kind::kEndScope}, {Kind::kEnd}, {Kind::kBlock, 13, 16}};
  auto& names = ranges.scalars.bindings;
  for (unsigned i : {1u, 4u, 7u, 10u, 13u}) {
    names[i].destination = names[i + 1].destination = i + 1;
    names[i + 1].right = i + 1;
    names[i + 2].left = i + 1;
  }
  native::PlanLocalDeclarations(ranges);
  const auto& declarations = ranges.local_declarations;
  CHECK(declarations.size() == 5);
  CHECK(declarations[0].scope == 0 && declarations[0].name == 14);
  // The mutable loop name lives in its enclosing guard, across iterations.
  CHECK(declarations[1].scope == 1 && declarations[1].name == 11);
  CHECK(declarations[2].scope == 3 && declarations[2].name == 8);
  CHECK(declarations[3].scope == 4 && declarations[3].name == 2);
  CHECK(declarations[4].scope == 4 && declarations[4].name == 5);
}

void TestJoinedBindings() {
  constexpr native::RegisterRoles roles{30, 18, 19, 29, 31, 32, 29};
  native::Flow flow;
  flow.graph.resize(7);
  flow.leaders = 4;
  auto& p = flow.graph;
  p[0].operation.emplace(Op::kZero, 64, 0, 1);
  p[0].target = 3;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kAdd, 32, 0, 0, 1);
  p[2].operation.emplace(Op::kBranch, 64);
  p[2].target = 4;
  p[3].leader = 2;
  p[3].operation.emplace(Op::kSub, 64, 0, 0, 1);
  p[4].leader = 3;
  p[4].operation.emplace(Op::kXor, 64, 0, 0, 0);
  p[5].operation.emplace(Op::kAdd, 64, 0, 0, 1);
  p[6].operation.emplace(Op::kReturn, 64);
  auto project = [&] {
    return native::PlanScalarJoins(flow, roles, abi::Aapcs64::scalar);
  };
  // XOR cancels the incoming web. Only the branch and final add read X1.
  const auto cancelled = project();
  CHECK(cancelled.interface_facts.inputs == 2);
  p[4].operation->op = Op::kAdd;  // Both uses of the Phi now contribute.
  auto joined = project();
  CHECK(joined.interface_facts.inputs == 3);
  CHECK(joined.interface_facts.wide_inputs == 3);
  CHECK(joined.result_storage_bits == 64);
  // A long transparent path discovers more Phi rows while sealing. The
  // earlier sealed rows must survive growth of the pending lookup queue.
  for (unsigned depth : {1u, 129u}) {
    auto delayed = flow;
    auto& points = delayed.graph;
    points.insert(points.begin() + 4, depth, native::Point{});
    delayed.leaders += depth;
    points[2].target += depth;
    for (unsigned i = 0; i < depth; ++i) {
      points[4 + i].leader = 3 + i;
      points[4 + i].operation.emplace(Op::kBranch, 64);
      points[4 + i].target = 5 + i;
    }
    points[4 + depth].leader = 3 + depth;
    const auto result = native::PlanScalarJoins(delayed, roles, abi::Aapcs64::scalar);
    const auto& bindings = result.bindings;
    CHECK(bindings.size() == points.size());
    CHECK(bindings[1].destination == 4 && bindings[3].destination == 4);
    CHECK(bindings[4 + depth].left == 4 && bindings[4 + depth].right == 4);
    CHECK(bindings[5 + depth].left == 5 + depth);
  }
  auto& plan = joined.bindings;
  CHECK(plan.size() == p.size());
  CHECK(plan[1].destination == 4 && plan[3].destination == 4);
  CHECK(plan[4].left == 4 && plan[4].right == 4 && plan[4].destination == 5);
  CHECK(plan[5].left == 5 && !plan[5].destination);
  // Project the same sites with three repeated occurrences, then no
  // register operands. A constant is still a local definition.
  {
    auto saved = p[4].operation;
    p[4].operation.emplace(Op::kMultiplyAdd, 64, 0, 0, 0, 0);
    const auto multiply = project();
    CHECK(multiply.bindings.size() == p.size());
    const auto& inputs = multiply.bindings[4];
    CHECK(inputs.left == 4 && inputs.right == 4 && inputs.accumulator == 4);
    p[4].operation.emplace(Op::kConstant, 64, 0);
    p[4].operation->value = 17;
    const auto constant = project();
    CHECK(constant.bindings.size() == p.size());
    CHECK(constant.bindings[4].destination && !constant.bindings[4].left &&
          !constant.bindings[4].right && !constant.bindings[4].accumulator);
    CHECK(constant.bindings[5].left == constant.bindings[4].destination);
    p[4].operation = saved;
  }
  for (auto kind : {Op::kSelect, Op::kSelectIncrement, Op::kSelectInvert,
                    Op::kSelectNegate, Op::kAddCarry, Op::kSubCarry}) {
    p[4].operation->op = kind;
    const auto conditional = project();
    CHECK(!conditional.interface_facts.result_bits && !conditional.result_storage_bits);
    const auto& bindings = conditional.bindings;
    CHECK(bindings.size() == p.size());
    CHECK(bindings[1].destination == 4 && bindings[3].destination == 4);
    CHECK(bindings[4].left == 4 && bindings[4].right == 4);
    CHECK(bindings[4].destination == 5 && bindings[5].left == 5);
    p[4].operation->flags = true;
    const auto flagged = project();
    CHECK(!flagged.interface_facts.result_bits && !flagged.computation.result_bits);
    if (kind == Op::kAddCarry || kind == Op::kSubCarry) {
      const auto& state = flagged.bindings;
      CHECK(state.size() == p.size());
      CHECK(!state[1].write_state && !state[3].write_state);
      CHECK(state[1].destination == 4 && state[3].destination == 4);
      CHECK(state[4].left == 4 && state[4].right == 4 && state[4].destination == 5);
      CHECK(!state[4].dead && !state[4].inline_next && state[5].left == 5);
    } else {
      CHECK(flagged.bindings.empty());
    }
    p[4].operation->flags = false;
  }
  // The branch is now the sole user of the mixed-width join. Its
  // second operand is a live-in. Swapping operands must swap the binding.
  p.resize(8);
  p[4].operation.emplace(Op::kCompareBranch, 8, 0, 0, 1);
  p[4].target = 7;
  p[5].leader = 4;
  p[5].operation.emplace(Op::kConstant, 32, 0);
  p[6].leader = 5;
  p[6].operation.emplace(Op::kConstant, 64, 0);
  p[7].leader = 6;
  p[7].operation.emplace(Op::kReturn, 64);
  flow.leaders = 7;
  // One edge returns the original value. Only the overwritten constant dies.
  const auto bypass = project();
  CHECK(bypass.bindings.size() == p.size() && bypass.bindings[5].dead);
  CHECK(!bypass.bindings[1].destination && !bypass.bindings[1].dead);
  CHECK(!bypass.bindings[3].destination && !bypass.bindings[3].dead);
  p[4].target = 6;
  auto predicate = project();
  CHECK(predicate.bindings.size() == p.size());
  CHECK(predicate.bindings[4].left == 4 && !predicate.bindings[4].right);
  p[4].operation.emplace(Op::kCompareBranch, 16, 0, 1, 0);
  predicate = project();
  CHECK(predicate.bindings.size() == p.size());
  CHECK(!predicate.bindings[4].left && predicate.bindings[4].right == 4);
  p[4].operation->immediate = true;
  const auto unused = project();
  CHECK(unused.bindings.size() == p.size());
  CHECK(unused.bindings[1].dead && unused.bindings[3].dead && unused.bindings[5].dead);
  CHECK(!unused.bindings[4].dead && !unused.bindings[6].dead);
  p[4].operation.emplace(Op::kAdd, 64, 0, 0, 0);
  p[4].target = 0;
  p[5].operation.emplace(Op::kAdd, 64, 0, 0, 1);
  p.resize(7);
  p[6].operation.emplace(Op::kReturn, 64);
  p[5].leader = p[6].leader = 0;
  flow.leaders = 4;
  // Reject just the web with an uncovered entry. The following unrelated
  // definition of the same register still has a closed lifetime.
  p[3].operation->op = Op::kNop;
  plan = project().bindings;
  CHECK(plan.size() == p.size());
  CHECK(!plan[1].destination && !plan[4].left && !plan[4].right);
  CHECK(plan[4].destination == 5 && plan[5].left == 5);
  // The effect on one arm pins the entire incoming web, but an
  // independent definition after the join still has a closed lifetime.
  for (auto effect : {Op::kLoad, Op::kStore, Op::kCall, Op::kCompareSub}) {
    p[3].operation->op = effect;
    if (effect == Op::kCall) flow.calls = {3};
    const auto mixed = project();
    CHECK(!mixed.interface_facts.result_bits);
    CHECK(mixed.bindings.size() == p.size());
    CHECK(!mixed.bindings[1].destination && !mixed.bindings[3].destination);
    CHECK(!mixed.bindings[4].left && !mixed.bindings[4].right);
    CHECK(mixed.bindings[4].destination == 5 && mixed.bindings[5].left == 5);
    flow.calls.clear();
  }
  p[3].operation->op = Op::kNop;
  p[0].operation->op = Op::kConditional;
  CHECK(!project().interface_facts.result_bits);
  p[0].operation->op = Op::kZero;
  p[0].operation->left = 8;
  CHECK(!project().interface_facts.result_bits);
}

void TestPermutationShape() {
  constexpr native::RegisterRoles roles{30, 18, 19, 29, 31, 32, 29};
  native::Flow flow;
  flow.graph.resize(4);
  flow.calls = {2};
  flow.graph[0].operation = native::Operation{Op::kConstant, 64, 1};
  auto& shuffle = flow.graph[1].operation.emplace(Op::kExtractBytes, 128);
  shuffle.data_view = shuffle.left_view = native::RegisterView::kVectorFull;
  CHECK(!native::PermutedWord(shuffle, 0));
  auto operation = shuffle;
  operation.left = 31;
  operation.right = 7;
  operation.element_bits = 8;
  for (unsigned offset = 0; offset <= 16; ++offset) {
    operation.distance = offset;
    for (unsigned half = 0; half <= 2; ++half) {
      const auto word = native::PermutedWord(operation, half);
      CHECK(bool(word) == (half < 2 && (offset == 0 || offset == 8)));
      if (word) {
        const auto index = half + offset / 8;
        CHECK(word->reg == (index < 2 ? 31u : 7u) && word->half == index % 2);
      }
    }
  }
  operation.distance = 0;
  for (auto kind : {Op::kZip, Op::kUnzip, Op::kTranspose}) {
    operation.op = kind;
    for (auto width : {8u, 16u, 32u, 64u}) {
      operation.element_bits = width;
      for (bool upper : {false, true}) {
        operation.upper_half = upper;
        for (unsigned half : {0u, 1u}) {
          const auto word = native::PermutedWord(operation, half);
          CHECK(bool(word) == (width == 64));
          if (word) CHECK(word->reg == (half ? 7u : 31u) && word->half == unsigned(upper));
        }
      }
    }
  }
  operation.op = Op::kScalablePredicateReverse;
  CHECK(!native::PermutedWord(operation, 0));
  auto& call = flow.graph[2].operation.emplace(Op::kCall, 64, 0, 1);
  call.register_target = true;
  flow.graph[3].operation = native::Operation{Op::kReturn, 64};
  auto proved = [&] {
    return !native::ProveRegisterReads(flow, roles, native::CallDomain{0, true})
                .reads.empty();
  };
  CHECK(!proved());
  shuffle.element_bits = 8;
  CHECK(proved());
  shuffle.distance = 16;
  CHECK(!proved());
  shuffle.distance = 15;
  shuffle.dst = 32;
  CHECK(!proved());
  shuffle.dst = 31;
  CHECK(proved());
  shuffle.bits = 256;
  CHECK(!proved());
  shuffle = std::get<native::Operation>(
      (*arm64::SelectDecoder("arm64+sha3"))(0xce027c20, 0));
  CHECK(shuffle.op == Op::kXorThree && shuffle.extra == 31 && proved());
  shuffle.extra = 32;
  CHECK(!proved());
  shuffle.extra = 0;
  shuffle.indexed_right = true;
  CHECK(!proved());
  shuffle.indexed_right = false;
  shuffle.op = Op::kAndNot;
  shuffle.immediate = true;
  shuffle.element_bits = 16;
  shuffle.value = 0xff00;
  shuffle.right = 32;  // No second register in the immediate form.
  CHECK(proved());
  shuffle.value = 0x10000;
  CHECK(!proved());
  shuffle.element_bits = 32;
  CHECK(proved());
  shuffle.element_bits = 64;
  CHECK(!proved());
}

void TestDataRanges() {
  const auto decoder = *arm64::SelectDecoder("arm64");
  // Both words encode RET. Data ownership must win over a valid encoding.
  const std::uint8_t code[]{0xc0, 3, 0x5f, 0xd6, 0xc0, 3, 0x5f, 0xd6};
  auto check = [&](std::initializer_list<artifact::DataRange> ranges,
                   std::string_view reason) {
    native::Flow flow;
    const auto failure =
        native::DecodeFlow(code, decoder, flow, {}, {}, ranges);
    CHECK(failure && failure->reason == reason && failure->offset == 0);
  };
  check({{3, 5}}, "control_enters_data");
  check({{4, 4}}, "invalid_data_range");
  check({{5, 4}}, "invalid_data_range");
  check({{4, 9}}, "invalid_data_range");
  check({{4, 7}, {6, 8}}, "invalid_data_range");
  native::Flow flow;
  const artifact::DirectCallFixup fixups[]{{4, {1, 0}}};
  const artifact::DataRange data[]{{7, 8}};
  const auto failure =
      native::DecodeFlow(code, decoder, flow, {}, fixups, data);
  CHECK(failure && failure->reason == "invalid_call_fixup");
}

void TestChecksums() {
  const auto enabled = *arm64::SelectDecoder("arm64+crc");
  CHECK(!arm64::SelectDecoder("arm64+crc+crc"));
  for (unsigned code = 0; code < 8; ++code) {
    for (unsigned sf = 0; sf < 2; ++sf) {
      const auto word = 0x1ac14020u | (code << 10) | (sf << 31);
      const auto width = 8u << (code & 3);
      const auto on = enabled(word, 8);
      const auto off = arm64::Baseline(word, 8);
      if ((width == 64) != (sf == 1)) {
        for (auto* result : {&on, &off}) {
          const auto* fail = std::get_if<native::Failure>(result);
          CHECK(fail && fail->reason == "reserved_crc_width" &&
                fail->offset == 8);
        }
        continue;
      }
      const auto* fail = std::get_if<native::Failure>(&off);
      CHECK(fail && fail->reason == "requires_crc");
      const auto* op = std::get_if<native::Operation>(&on);
      CHECK(op && op->op == (code < 4 ? Op::kCrc32 : Op::kCrc32Castagnoli));
      CHECK(arm64::MatchesStateStep(word, *op));
      for (unsigned bit = 0; bit < 32; ++bit)
        CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), *op));
      auto changed = *op;
      changed.source_bits = width == 8 ? 16 : 8;
      CHECK(!arm64::MatchesStateStep(word, changed));
      CHECK(op->bits == 32 && op->source_bits == width && !op->flags);
      CHECK(op->left == 1 && op->right == 1 && !op->dst);
    }
  }
}

void TestMatrixOperands() {
  using Vector = std::array<std::uint64_t, 2>;
  // One active byte in each operand isolates every input pairing and
  // distinguishes unsigned 255 times signed -2 from signed -1 times 254.
  for (unsigned a = 0; a < 16; ++a) {
    for (unsigned b = 0; b < 16; ++b) {
      Vector left{}, right{};
      left[a / 8] = 255ull << (8 * (a % 8));
      right[b / 8] = 254ull << (8 * (b % 8));
      Vector initial{1ull | (2ull << 32), 3ull | (4ull << 32)};
      const auto result =
          native::AccumulateByteProducts<128, true, false, true>(left, right,
                                                                 initial);
      for (unsigned i = 0; i < 4; ++i) {
        const bool match = i / 2 == a / 8 && i % 2 == b / 8 && a % 8 == b % 8;
        const auto expected = std::uint32_t(i + 1 - (match ? 510 : 0));
        CHECK(native::ReadLane<32>(result, i) == expected);
      }
    }
  }
  CHECK(!arm64::SelectDecoder("arm64+dotprod+dotprod"));
  CHECK(!arm64::SelectDecoder("arm64+i8mm+i8mm"));
  const auto dot = *arm64::SelectDecoder("arm64+dotprod");
  const auto matrix = *arm64::SelectDecoder("arm64+i8mm");
  for (const auto word : {0x4e829c20u, 0x4f02f020u, 0x4e82ac20u}) {
    CHECK(std::get<native::Failure>(dot(word, 0)).reason == "requires_i8mm");
    CHECK(std::holds_alternative<native::Operation>(matrix(word, 0)));
  }
  for (const auto word : {0x0e829420u, 0x0fbfe820u}) {
    CHECK(std::get<native::Failure>(matrix(word, 0)).reason ==
          "requires_dotprod");
    CHECK(std::holds_alternative<native::Operation>(dot(word, 0)));
  }
}

void TestWidenShifts() {
  for (unsigned size = 0; size < 4; ++size) {
    const unsigned input = 8u << size;
    for (unsigned upper : {0u, 1u}) {
      for (unsigned pair = 0; pair < 1024; ++pair) {
        const auto fields = (upper << 30) | pair;
        auto verify = [&](unsigned word, unsigned distance, bool zero_extend) {
          const auto decoded = arm64::Baseline(word | fields, 0);
          const auto* op = std::get_if<native::Operation>(&decoded);
          if (size == 3) {
            CHECK(!op);
            return;
          }
          CHECK(op && op->op == Op::kLsl && op->bits == 128);
          CHECK(op->lane_pattern == native::LanePattern::kWiden);
          CHECK(op->left == pair / 32 && op->dst == pair % 32);
          CHECK(op->input_element_bits == input &&
                op->element_bits == input * 2);
          CHECK(op->upper_half == bool(upper) && op->distance == distance);
          CHECK(op->unsigned_integer == zero_extend);
        };
        verify(0x2e213800u | (size << 22), input, true);
        for (unsigned distance = 0; distance < input; ++distance) {
          const auto immediate = (input + distance) << 16;
          verify(0x0f00a400u | immediate, distance, false);
          verify(0x2f00a400u | immediate, distance, true);
        }
      }
    }
  }
}

void TestIndexedRegisters() {
  // Assemble the encoded operand from the desired physical register and
  // lane. Include preserved registers as sources without writing to them.
  for (unsigned width : {16u, 32u, 64u}) {
    const unsigned registers = width == 16 ? 16 : 32;
    const unsigned half = 64 / width;
    const unsigned base = width == 16   ? 0x4f408020u
                          : width == 32 ? 0x4f808020u
                                        : 0x4fc09020u;
    for (unsigned reg = 0; reg < registers; ++reg) {
      for (unsigned index = 0; index < 2 * half; ++index) {
        unsigned field = reg + registers * (index % half);
        const auto word = base | (field << 16) | ((index / half) << 11);
        const auto decoded = arm64::Baseline(word, 0);
        const auto* op = std::get_if<native::Operation>(&decoded);
        CHECK(op && op->indexed_right && op->right == reg);
        CHECK(op->source_lane == index && op->element_bits == width);
        CHECK(op->left == 1 && op->dst == 0 && op->bits == 128);
        CHECK(op->op == (width == 64 ? Op::kFloatMultiply : Op::kMultiply));
      }
    }
  }
}

void TestPrefetch() {
  // Fixed PC address, with an unallocated hint next to a real request.
  constexpr std::uint8_t code[] = {24, 0, 0, 0xd8, 0xe1, 0xff, 0xff, 0xd8,
                                   0xc0, 3, 0x5f, 0xd6};
  const artifact::Function function{artifact::VirtualAddress{4096},
                                    artifact::Evidence::kDefinedFunction,
                                    {}, code, {}};
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters,
                              arm64::Render};
  const native::CallIndex index(std::span{&function, 1}, native::AddressModel::kFixed,
                                target, native::detail::Solve<abi::Aapcs64>);
  const auto text = std::get<artifact::Source>(index.Recover(0)).text;
  CHECK(text.find("s.prefetch(4096ull, 1);") != std::string::npos);
  CHECK(text.find("s.prefetch(") == text.rfind("s.prefetch("));
  const auto enabled = *arm64::SelectDecoder("arm64+rprfm+pcdphint");
  for (unsigned word : {0xd87fffe1u, 0xd8800001u}) {
    auto hint = std::get<native::Operation>(enabled(word, 0));
    hint.symbolic_pc = true;
    hint.value = 7;
    CHECK(arm64::MatchesStateStep(word, hint, 4096, 7));
    CHECK(!arm64::MatchesStateStep(word, hint, 4096, 8));
    CHECK(!arm64::MatchesStateStep(word, hint, 4096));
    ++hint.displacement;
    CHECK(!arm64::MatchesStateStep(word, hint, 4096, 7));
  }
  for (unsigned hint = 0; hint < 32; ++hint) {
    for (auto word : {0xf9800000u, 0xf8800000u, 0xd8000000u}) {
      auto plain = std::get<native::Operation>(arm64::Baseline(word | hint, 0));
      auto ext = std::get<native::Operation>(enabled(word | hint, 0));
      CHECK(plain.op == (hint < 24 ? Op::kPrefetch : Op::kNop));
      CHECK(ext.op == (hint < 24 || (word == 0xf9800000u && hint == 24)
                           ? Op::kPrefetch : Op::kNop));
      if (ext.Prefetch()) {
        CHECK(ext.memory.prefetch_code == hint);
        if (word == 0xd8000000u) ext.value = 4096;
        CHECK(arm64::MatchesStateStep(word | hint, ext, 4096));
        CHECK(!arm64::MatchesStateStep((word | hint) ^ 1, ext, 4096));
        CHECK(!arm64::MatchesStateStep((word | hint) ^ 1024, ext, 4096));
      }
    }
    for (unsigned option = 0; option < 8; ++option)
      for (unsigned scale = 0; scale < 2; ++scale) {
        const auto word = 0xf8a50800u | (option << 13) | (scale << 12) |
                          (31u << 5) | hint;
        const auto decoded = enabled(word, 0);
        if (!(option & 2)) {
          CHECK(std::holds_alternative<native::Failure>(decoded));
          continue;
        }
        const auto& op = std::get<native::Operation>(decoded);
        CHECK(op.memory.stack && !op.NeedsStackIndex(false));
        CHECK(op.right == 5 && !op.AccessesMemory() && !op.memory.Writeback());
        CHECK(arm64::MatchesStateStep(word, op));
        for (unsigned bit=0;bit<32;++bit)
          CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), op));
        if (hint < 24) {
          CHECK(op.op == Op::kPrefetch && op.memory.prefetch_code == hint);
          CHECK(op.distance == scale * 3 && op.memory.Indexed());
        } else {
          CHECK(std::get<native::Operation>(arm64::Baseline(word, 0)).op ==
                Op::kNop);
          CHECK(op.op == Op::kRangePrefetch && !op.memory.Indexed());
          const auto code = (option >= 4 ? 32 : 0) + (option % 2) * 16 +
                            scale * 8 + hint - 24;
          CHECK(op.memory.prefetch_code == code);
        }
      }
  }
  for (auto mode : {1u, 2u, 3u})
    CHECK(std::holds_alternative<native::Failure>(
        enabled(0xf8800000u | (mode << 10), 0)));
}

void TestMixedScalarConversions() {
  using native::Rounding;
  const auto decode = *arm64::SelectDecoder("arm64+fprcvt");
  const auto prior = *arm64::SelectDecoder("arm64+fp16+frintts+jscvt");
  CHECK(!arm64::SelectDecoder("arm64+fprcvt+fprcvt"));
  constexpr Rounding modes[]{Rounding::kNearestEven, Rounding::kPositive,
                             Rounding::kNegative, Rounding::kZero,
                             Rounding::kNearestAway, Rounding::kCurrent};
  constexpr unsigned bases[]{0x1e2a0000, 0x1e320000, 0x1e340000,
                             0x1e360000, 0x1e3a0000, 0x1e3c0000};
  for (unsigned i = 0; i < 6; ++i)
    for (unsigned type = 0; type < 4; ++type)
      for (unsigned wide : {0u, 1u})
        for (unsigned u : {0u, 1u})
          for (unsigned regs : {0u, 31u, 992u, 1023u}) {
            const unsigned word = bases[i] | (wide << 31) | (type << 22) |
                                  (u << 16) | regs;
            const auto decoded = decode(word, 0);
            const unsigned fp = type == 3 ? 16 : type ? 64 : 32;
            const unsigned integer = wide ? 64 : 32;
            if (type == 2 || fp == integer) {
              CHECK(std::holds_alternative<native::Failure>(decoded));
              continue;
            }
            CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_fprcvt");
            const auto& op = std::get<native::Operation>(decoded);
            const bool from = i == 5;
            CHECK(op.op == (from ? Op::kIntegerToFloat : Op::kFloatToInteger));
            CHECK(op.bits == (from ? fp : integer) &&
                  op.source_bits == (from ? integer : fp));
            CHECK(op.unsigned_integer == bool(u) && op.rounding == modes[i]);
            CHECK(op.left == (regs >> 5) && op.dst == (regs & 31));
            CHECK(op.left_view == native::RegisterView::kVectorLow &&
                  op.data_view == native::RegisterView::kVectorLow);
          }
}

void TestUnprivilegedTransfers() {
  const auto decode = *arm64::SelectDecoder("arm64+lsui");
  const auto prior = *arm64::SelectDecoder("arm64+lse");
  CHECK(!arm64::SelectDecoder("arm64+lsui+lsui"));
  const auto compare = [&](unsigned word, unsigned peer) {
    CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_lsui");
    const auto op = std::get<native::Operation>(decode(word, 0));
    const auto ref = std::get<native::Operation>(prior(peer, 0));
    CHECK(op.op == ref.op && op.bits == ref.bits && op.dst == ref.dst &&
          op.left == ref.left && op.right == ref.right);
    if (op.memory.pair) CHECK(op.extra == ref.extra);
    const auto& a = op.memory;
    const auto& b = ref.memory;
    CHECK(a.unprivileged_request && !b.unprivileged_request);
    CHECK(a.bits == b.bits && a.action == b.action && a.order == b.order &&
          a.exclusive == b.exclusive && a.status == b.status &&
          a.pair == b.pair && a.second == b.second && a.mode == b.mode &&
          a.non_temporal == b.non_temporal && op.displacement == ref.displacement);
    const auto view = native::ProjectEffects(op);
    const auto other = native::ProjectEffects(ref);
    CHECK(view.Normal().memory.unprivileged_request &&
          view.BeforeAbrupt().memory.unprivileged_request);
    CHECK(view.FaultAt(0) && other.FaultAt(0) &&
          view.FaultAt(0)->bytes == other.FaultAt(0)->bytes);
  };
  for (unsigned mode = 0; mode < 4; ++mode) {
    for (unsigned kind : {0u, 1u}) {
      for (unsigned load : {0u, 1u})
        for (unsigned imm = 0; imm < 128; ++imm) {
          const auto word = 0xe8000460u | (kind << 26) | (mode << 23) |
                            (load << 22) | (imm << 15);
          compare(word, word ^ (1u << 30));
        }
      const auto exclusive = 0x89007c60u | (kind << 30) | ((mode & 1) << 22) |
                             ((mode & 1 ? 31u : 2u) << 16) | ((mode >> 1) << 15);
      compare(exclusive, exclusive ^ (1u << 24));
      const auto cas = 0x49807c82u | (kind << 31) | ((mode >> 1) << 22) |
                       ((mode & 1) << 15);
      const auto peer = (kind ? 0xc8a07c82u : 0x48207c82u) |
                        ((mode >> 1) << 22) | ((mode & 1) << 15);
      compare(cas, peer);
      const unsigned last = kind ? 31 : 30;
      compare(cas | (last << 16), peer | (last << 16));
      // X30:XZR still acquires. Only a scalar result of XZR suppresses it.
      const auto op = std::get<native::Operation>(decode(cas | (last << 16), 0));
      using native::MemoryOrder;
      constexpr MemoryOrder orders[]{MemoryOrder::kPlain, MemoryOrder::kRelease,
                                     MemoryOrder::kAcquire, MemoryOrder::kAcquireRelease};
      CHECK(op.memory.order == orders[kind ? mode & 1 : mode]);
      for (unsigned action : {0u, 1u, 3u, 8u})
        for (unsigned dst : {0u, 31u}) {
          const auto operands = (kind << 30) | (mode << 22) | (action << 12) | dst;
          compare(0x19210460u | operands, 0xb8210060u | operands);
        }
    }
  }
  for (unsigned word : {0xe8400060u, 0xe8800400u, 0x89427c60u, 0x89007c60u,
                        0x49817c82u, 0x49807c83u, 0x19212460u, 0x19214460u})
    CHECK(std::holds_alternative<native::Failure>(decode(word, 0)));
}

void TestHalfMatrix() {
  const auto narrow = *arm64::SelectDecoder("arm64+f16mm");
  const auto wide = *arm64::SelectDecoder("arm64+f16f32mm");
  const auto both = *arm64::SelectDecoder("arm64+f16mm+f16f32mm");
  const auto prior = *arm64::SelectDecoder("arm64+f16f32dot+fp16+bf16");
  for (auto base : {0x4e40ec00u, 0x4ec0ec00u}) {
    const bool half = base & (1u << 23);
    for (auto fields : {0u, 0x1f03ffu, 0x1f0020u, 0x0003e1u}) {
      const auto word = base | fields;
      for (auto decode : {prior, half ? wide : narrow}) {
        const auto result = decode(word, 12);
        const auto& failure = std::get<native::Failure>(result);
        CHECK(failure.offset == 12);
        CHECK(failure.reason == (half ? "requires_f16mm" : "requires_f16f32mm"));
      }
      for (auto decode : {both, half ? narrow : wide}) {
        const auto result = decode(word, 0);
        const auto& op = std::get<native::Operation>(result);
        CHECK(op.op == native::Op::kHalfMatrixProduct && op.bits == 128);
        CHECK(op.input_element_bits == 16 && op.element_bits == (half ? 16u : 32u));
        CHECK(op.extra == op.dst && op.dst == (fields & 31));
        CHECK(op.left == ((fields >> 5) & 31) && op.right == (fields >> 16));
        CHECK(!op.indexed_right);
        CHECK(std::get<native::Failure>(decode(word & ~(1u << 30), 0)).reason ==
              "unknown_encoding");
      }
    }
  }
}

void TestHalfDot() {
  const auto decode = *arm64::SelectDecoder("arm64+f16f32dot");
  const auto prior = *arm64::SelectDecoder("arm64+fp16+bf16");
  CHECK(!arm64::SelectDecoder("arm64+f16f32dot+f16f32dot"));
  for (auto base : {0x0e9ffc20u, 0x4e9ffc20u, 0x0f5f9020u, 0x4f5f9020u}) {
    const bool indexed = base & (1u << 24);
    for (unsigned i = 0; i < (indexed ? 4u : 1u); ++i) {
      const auto word = base | ((i & 1) << 21) | ((i & 2) << 10);
      CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_f16f32dot");
      const auto decoded = decode(word, 0);
      const auto& op = std::get<native::Operation>(decoded);
      CHECK(op.op == native::Op::kHalfDotProduct);
      CHECK(op.bits == (word & (1u << 30) ? 128u : 64u));
      CHECK(op.input_element_bits == 16 && op.element_bits == 32);
      CHECK(op.extra == op.dst && op.right == 31 && op.left == 1);
      CHECK(op.indexed_right == indexed && op.source_lane == i);
    }
  }
}

void TestBFloatDot() {
  const auto decode = *arm64::SelectDecoder("arm64+bf16");
  const auto prior = *arm64::SelectDecoder("arm64+dotprod+i8mm");
  for (auto base : {0x2e5ffc20u, 0x6e5ffc20u, 0x6e5fec20u, 0x0f5ff020u, 0x4f5ff020u}) {
    const bool indexed = base & (1u << 24);
    for (unsigned i = 0; i < (indexed ? 4u : 1u); ++i) {
      const auto word = base | ((i & 1) << 21) | ((i & 2) << 10);
      CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_bf16");
      const auto decoded = decode(word, 0);
      const auto& op = std::get<native::Operation>(decoded);
      CHECK(op.op == (word == 0x6e5fec20u ? native::Op::kBFloatMatrixProduct
                                          : native::Op::kBFloatDotProduct));
      CHECK(op.bits == (word & (1u << 30) ? 128u : 64u));
      CHECK(op.input_element_bits == 16 && op.element_bits == 32);
      CHECK(op.extra == op.dst && op.right == 31 && op.left == 1);
      CHECK(op.indexed_right == indexed && op.source_lane == i);
    }
  }
  for (auto word : {0x2e42ec20u, 0x5f42f020u})
    CHECK(std::holds_alternative<native::Failure>(decode(word, 0)));
}

void TestBFloatProducts() {
  const auto decode = *arm64::SelectDecoder("arm64+bf16");
  const auto prior = *arm64::SelectDecoder("arm64+fp16fml+i8mm");
  for (unsigned odd : {0u, 1u}) {
    for (unsigned index = 0; index <= 8; ++index) {
      const bool indexed = index < 8;
      const auto word = (odd << 30) |
          (indexed ? 0x0fcff020u | ((index & 3) << 20) | ((index & 4) << 9)
                   : 0x2edffc20u);
      CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_bf16");
      const auto decoded = decode(word, 0);
      const auto& op = std::get<native::Operation>(decoded);
      CHECK(op.op == native::Op::kBFloatMultiplyAdd && op.extra == op.dst);
      CHECK(op.bits == 128 && op.element_bits == 32 && op.input_element_bits == 16);
      CHECK(op.lane_pattern == native::LanePattern::kWidenInterleaved && op.upper_half == odd);
      CHECK(op.indexed_right == indexed && op.right == (indexed ? 15u : 31u));
      CHECK(!indexed || op.source_lane == index);
    }
  }
  for (auto word : {0x5fc2f020u, 0x2fc2f020u})
    CHECK(std::holds_alternative<native::Failure>(decode(word, 0)));
}

void TestBFloatConversions() {
  const auto decode = *arm64::SelectDecoder("arm64+bf16");
  const auto prior = *arm64::SelectDecoder("arm64+fp16");
  CHECK(!arm64::SelectDecoder("arm64+bf16+bf16"));
  for (auto word : {0x1e634020u, 0x0ea16820u, 0x4ea16820u}) {
    CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_bf16");
    const auto decoded = decode(word, 0);
    const auto& op = std::get<native::Operation>(decoded);
    CHECK(op.op == native::Op::kBFloatConvert && op.dst == 0 && op.left == 1);
    CHECK(op.bits == (word == 0x1e634020u ? 16u : 64u));
    CHECK((op.data_view == native::RegisterView::kVectorHigh) == (word == 0x4ea16820u));
  }
  for (auto word : {0x1e234020u, 0x0ee16820u, 0x0ea17820u})
    CHECK(std::holds_alternative<native::Failure>(decode(word, 0)));
}

void TestFloat8Products() {
  const auto prior = *arm64::SelectDecoder("arm64+fp8+fp16+bf16");
  struct Product {
    const char* profile;
    native::Op kind;
    unsigned bits, encoding, indexed, last;
  };
  using enum native::Op;
  for (auto test : {
           Product{"arm64+fp8dot2", kFloat8DotProduct, 16, 0x0e42fc20, 0x0f720820, 7},
           Product{"arm64+fp8dot4", kFloat8DotProduct, 32, 0x0e02fc20, 0x0f220820, 3},
           Product{"arm64+fp8fma", kFloat8MultiplyAdd, 16, 0x0ec2fc20, 0x0ffa0820, 15},
           Product{"arm64+fp8fma", kFloat8MultiplyAdd, 32, 0x0e02c420, 0x2f3a8820, 15},
           Product{"arm64+f8f16mm", kFloat8MatrixProduct, 16, 0x6e02ec20, 0, 0},
           Product{"arm64+f8f32mm", kFloat8MatrixProduct, 32, 0x6e82ec20, 0, 0}}) {
    const auto decode = *arm64::SelectDecoder(test.profile);
    for (unsigned word : {test.encoding, test.indexed}) {
      if (!word) continue;
      CHECK(std::holds_alternative<native::Failure>(prior(word, 0)));
      const unsigned selectors = test.kind == kFloat8MultiplyAdd ? test.bits / 8
                                 : test.kind == kFloat8DotProduct ? 2 : 1;
      for (unsigned i = 0; i < selectors; ++i) {
        const unsigned select = selectors == 4 ? ((i >> 1) << 30) | ((i & 1) << 22)
                                                : i << 30;
        const auto op = std::get<native::Operation>(decode(word | select | 2, 0));
        CHECK(op.op == test.kind && op.element_bits == test.bits && op.input_element_bits == 8);
        CHECK(op.bits == (test.kind == kFloat8DotProduct ? 64u << i : 128u));
        CHECK(op.left == 1 && op.right == 2 && op.dst == 2 && op.extra == op.dst);
        CHECK(op.indexed_right == (word == test.indexed));
        CHECK(op.source_lane == (op.indexed_right ? test.last : 0));
        CHECK(op.product_byte == (test.kind == kFloat8MultiplyAdd ? i : 0));
        CHECK(!op.GeneralData() && !native::ProjectEffects(op).Normal().memory.Accesses());
      }
    }
  }
}

void TestFloat8() {
  const auto decode = *arm64::SelectDecoder("arm64+fp8");
  const auto prior = *arm64::SelectDecoder("arm64+fp16+bf16");
  CHECK(!arm64::SelectDecoder("arm64+fp8+fp8"));
  CHECK(std::holds_alternative<native::Failure>(decode(0x2ee2fc20, 0)));
  for (unsigned q : {0u, 1u}) {
    for (auto base : {0x2e217820u, 0x2e617820u, 0x2ea17820u, 0x2ee17820u,
                      0x0e42f420u, 0x0e02f420u, 0x2ec23c20u, 0x2ea2fc20u, 0x2ee2fc20u}) {
      if (!q && base == 0x2ee2fc20u) continue;
      const auto word = base | (q << 30);
      CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_fp8");
      const auto op = std::get<native::Operation>(decode(word, 0));
      CHECK(op.dst == 0 && op.left == 1 && !op.GeneralData());
      CHECK(!native::ProjectEffects(op).Normal().memory.Accesses());
      if ((base & 0xffffu) == 0x7820u) {
        CHECK(op.op == ((base & (1u << 23)) ? native::Op::kFloat8ToBFloat
                                             : native::Op::kFloat8ToHalf));
        CHECK(op.bits == 128 && op.input_element_bits == 8 && op.element_bits == 16);
        CHECK(op.upper_half == bool(q) && op.second_float8_format == bool(base & (1u << 22)));
      } else if (base < 0x10000000) {
        CHECK(op.op == native::Op::kFloatToFloat8 && op.right == 2 && op.element_bits == 8);
        CHECK(op.input_element_bits == (base == 0x0e42f420 ? 16 : 32));
        CHECK((op.data_view == native::RegisterView::kVectorHigh) ==
              (q && op.input_element_bits == 32));
      } else {
        CHECK(op.op == native::Op::kFloatScale && op.right == 2 && op.bits == (64u << q));
        CHECK(op.element_bits == (base == 0x2ec23c20 ? 16 : base == 0x2ea2fc20 ? 32 : 64));
      }
    }
  }
}

void TestAbsoluteExtrema() {
  const auto decode = *arm64::SelectDecoder("arm64+faminmax");
  const auto prior = *arm64::SelectDecoder("arm64+fp16");
  CHECK(!arm64::SelectDecoder("arm64+faminmax+faminmax"));
  for (unsigned bits : {16u, 32u, 64u})
    for (unsigned width : {64u, 128u})
      for (unsigned minimum : {0u, 1u}) {
        const auto word = (bits == 16 ? 0x0ec21c20u
                            : bits == 32 ? 0x0ea2dc20u : 0x0ee2dc20u) |
                          (width == 128 ? 1u << 30 : 0u) | (minimum << 29);
        const auto decoded = decode(word, 0);
        if (width == bits) {
          CHECK(std::holds_alternative<native::Failure>(decoded));
          continue;
        }
        CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_faminmax");
        const auto& op = std::get<native::Operation>(decoded);
        CHECK(op.op == (minimum ? native::Op::kFloatAbsoluteMin : native::Op::kFloatAbsoluteMax));
        CHECK(op.bits == width && op.element_bits == bits && !op.GeneralData());
        CHECK(op.dst == 0 && op.left == 1 && op.right == 2);
        CHECK(!native::ProjectEffects(op).Normal().memory.Accesses());
      }
}

void TestPackedLookup() {
  const auto decode = *arm64::SelectDecoder("arm64+lut");
  const auto prior = *arm64::SelectDecoder("arm64+i8mm+dotprod");
  CHECK(!arm64::SelectDecoder("arm64+lut+lut"));
  for (unsigned wide : {0u, 1u})
    for (unsigned field = 0; field < 8; ++field)
      for (unsigned first = 0; first < 32; ++first) {
        const auto word = 0x0e000000u | (wide << 30) | (first << 16) | (field << 12) |
                          (first << 5) | ((first + 1) % 32);
        auto op = std::get<native::Operation>(decode(word, 0));
        CHECK(op.op == (field & 1 ? Op::kTableExtend : Op::kTableLookup));
        CHECK(arm64::MatchesStateStep(word, op) && arm64::OpenStateChecks::NeedsVectorAccess(op));
        for (unsigned bit : {0u, 5u, 12u, 13u, 14u, 16u, 22u, 30u})
          CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), op));
        if (field & 1) {
          op.extra ^= 1;
          CHECK(!arm64::MatchesStateStep(word, op));
        }
      }
  for (unsigned encoding = 1; encoding <= 3; ++encoding)
    for (unsigned field = 0; field < 8; ++field) {
      const auto word = 0x4e1f03e0u | (encoding << 22) | (field << 12);
      CHECK(std::holds_alternative<native::Failure>(decode(word ^ (1u << 30), 0)));
      const auto decoded = decode(word, 0);
      if ((encoding == 1 && !(field & 3)) || (encoding == 2 && !(field & 1))) {
        CHECK(std::holds_alternative<native::Failure>(decoded));
        continue;
      }
      CHECK(std::get<native::Failure>(prior(word, 0)).reason == "requires_lut");
      const auto& op = std::get<native::Operation>(decoded);
      const bool pair = encoding == 1 && (field & 1);
      CHECK(op.op == Op::kTableLookup && op.bits == 128 && !op.GeneralData());
      CHECK(op.left == 31 && op.right == 31 && op.dst == 0);
      CHECK(op.register_count == (pair ? 2 : 1));
      CHECK(op.element_bits == (pair || encoding == 3 ? 16 : 8));
      CHECK(op.source_bits == (encoding == 1 ? 4 : 2));
      CHECK(op.source_lane == (encoding == 3 ? field : field >> (pair || encoding == 2 ? 1 : 2)));
      CHECK(arm64::MatchesStateStep(word, op));
      auto changed = op;
      changed.register_count ^= 1;
      CHECK(!arm64::MatchesStateStep(word, changed));
      changed = op;
      changed.source_lane ^= 1;
      CHECK(!arm64::MatchesStateStep(word, changed));
      changed = op;
      changed.source_bits = 0;
      CHECK(!arm64::MatchesStateStep(word, changed));
      const auto effect = native::ProjectEffects(op);
      CHECK(!effect.Normal().memory.Accesses() && !effect.FaultAt(0));
    }
}

void TestFloatingAtomics() {
  using enum native::AtomicAction;
  using native::MemoryOrder;
  const auto decode = *arm64::SelectDecoder("arm64+lsfe");
  const auto prior = *arm64::SelectDecoder("arm64+lse128+lsui+fp16");
  CHECK(!arm64::SelectDecoder("arm64+lsfe+lsfe"));
  constexpr MemoryOrder orders[]{MemoryOrder::kPlain, MemoryOrder::kRelease,
                                 MemoryOrder::kAcquire, MemoryOrder::kAcquireRelease};
  constexpr native::AtomicAction actions[][2]{
      {kFloatAdd, kBFloatAdd}, {kFloatMax, kBFloatMax}, {kFloatMin, kBFloatMin},
      {kFloatMaxNumber, kBFloatMaxNumber}, {kFloatMinNumber, kBFloatMinNumber}};
  for (unsigned size = 0; size < 4; ++size)
    for (unsigned mode = 0; mode < 4; ++mode)
      for (unsigned code = 0; code < 16; ++code)
        for (unsigned dst = 0; dst < 32; ++dst)
          for (unsigned base : {0u, 31u}) {
            const auto word = 0x3c3f0000u | (size << 30) | (mode << 22) |
                              (code << 12) | (base << 5) | dst;
            const bool discard = code >= 8;
            const unsigned action = code & 7;
            const auto decoded = decode(word, 12);
            if ((action && action < 4) || (discard && (mode >= 2 || dst != 31))) {
              CHECK(std::holds_alternative<native::Failure>(decoded));
              continue;
            }
            CHECK(std::get<native::Failure>(prior(word, 12)).reason == "requires_lsfe");
            const auto& op = std::get<native::Operation>(decoded);
            CHECK(op.op == Op::kAtomic && !op.GeneralData() && op.left == base);
            CHECK(op.right == 31 && op.dst == dst && op.NoDataResult() == discard);
            CHECK(op.bits == (size ? 8u << size : 16) && op.memory.bits == op.bits);
            CHECK(op.memory.stack == (base == 31) && op.memory.order == orders[mode]);
            CHECK(op.memory.action == actions[action ? action - 3 : 0][size == 0]);
            const auto effect = native::ProjectEffects(op);
            for (auto mem : {effect.Normal().memory, effect.BeforeAbrupt().memory})
              CHECK(mem.Reads() && mem.Writes() && mem.atomic_update &&
                    !mem.conditional && !mem.exclusive && mem.order == orders[mode]);
            CHECK(effect.FaultAt(0) && effect.FaultAt(0)->bytes == op.bits / 8 &&
                  !effect.FaultAt(1));
          }
}

void TestAtomicPairs() {
  using native::AtomicAction;
  using native::MemoryOrder;
  const auto decode = *arm64::SelectDecoder("arm64+lse128");
  const auto prior = *arm64::SelectDecoder("arm64+lse");
  CHECK(!arm64::SelectDecoder("arm64+lse128+lse"));
  CHECK(std::get<native::Operation>(decode(0xf8210060, 0)).memory.action ==
        AtomicAction::kAdd);
  constexpr MemoryOrder orders[]{MemoryOrder::kPlain, MemoryOrder::kRelease,
                                 MemoryOrder::kAcquire, MemoryOrder::kAcquireRelease};
  for (auto [action, expected] : {std::pair{1u, AtomicAction::kClear},
                                  std::pair{3u, AtomicAction::kSet},
                                  std::pair{8u, AtomicAction::kExchange}}) {
    for (unsigned mode = 0; mode < 4; ++mode) {
      const auto base = 0x19200000u | (action << 12) | (mode << 22);
      CHECK(std::get<native::Failure>(prior(base | (1u << 16), 0)).reason ==
            "requires_lse128");
      for (unsigned t = 0; t < 32; ++t)
        for (unsigned t2 = 0; t2 < 32; ++t2)
          for (unsigned n : {t, t2, 3u, 31u}) {
            const auto word = base | (t2 << 16) | (n << 5) | t;
            const auto decoded = decode(word, 0);
            if (t == t2 || t == 31 || t2 == 31) {
              CHECK(std::holds_alternative<native::Failure>(decoded));
              continue;
            }
            const auto& op = std::get<native::Operation>(decoded);
            CHECK(op.op == Op::kAtomic && op.bits == 64 && op.memory.bits == 64);
            CHECK(op.left == n && op.memory.stack == (n == 31));
            CHECK(op.memory.pair && op.memory.action == expected);
            CHECK(op.dst == t && op.right == t && op.extra == t2 &&
                  op.memory.second == t2);
            const auto effects = native::ProjectEffects(op);
            const auto memory = effects.Normal().memory;
            CHECK(memory.Reads() && memory.Writes() && memory.atomic_update &&
                  !memory.conditional && memory.order == orders[mode]);
            CHECK(effects.FaultAt(0) && effects.FaultAt(0)->bytes == 16 &&
                  !effects.FaultAt(1));
          }
    }
  }
  for (unsigned action = 0; action < 16; ++action) {
    if (action == 1 || action == 3 || action == 8) continue;
    const auto word = 0x19210060u | (action << 12);
    CHECK(std::holds_alternative<native::Failure>(decode(word, 0)));
  }
}

void TestTagSelection() {
  // Independent oracle: rank in a sorted list, including wrap and carry
  // past the tag field. No bit rotation or successive tag searches.
  for (unsigned mask = 0; mask <= 0xffff; ++mask) {
    std::array<unsigned, 16> allowed{};
    unsigned count = 0;
    for (unsigned i = 0; i < 16; ++i)
      if (mask & (1u << i)) allowed[count++] = i;
    for (unsigned tag = 0; tag < 16; ++tag) {
      const auto first = std::lower_bound(allowed.begin(), allowed.begin() + count, tag);
      const auto rank = static_cast<unsigned>(first - allowed.begin());
      const auto source = 0xe0fffffffffffff0ull | (std::uint64_t{tag} << 56);
      const auto high = tag == 15 ? 0xf000000000000000ull : 0xe000000000000000ull;
      for (unsigned step = 0; step < 16; ++step) {
        auto index = rank + step;
        if (step && !(mask & (1u << tag))) --index;
        const auto expected = count ? allowed[index % count] : 0u;
        const auto actual = arm64::TaggedOffset(
            source, 16, step, {true, static_cast<std::uint16_t>(~mask)});
        CHECK(actual == (high | (std::uint64_t{expected} << 56)));
      }
    }
  }
}

void TestTaggedOffset() {
  const auto decoder = arm64::SelectDecoder("arm64+mte");
  CHECK(decoder.has_value());
  for (const auto base : {0x91800000u, 0xd1800000u}) {
    for (unsigned units = 0; units < 64; ++units) {
      for (unsigned increment = 0; increment < 16; ++increment) {
        const auto word = base | (units << 16) | (increment << 10);
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
              "requires_mte");
        const auto op = std::get<native::Operation>((*decoder)(word, 0));
        CHECK(op.op == Op::kTaggedOffset && op.value == increment && !op.flags);
        CHECK(op.displacement == int(units) * (base == 0x91800000u ? 16 : -16));
        const auto effects = native::ProjectEffects(op);
        CHECK(effects.abrupt == ir::Completion::kImpossible && effects.Normal().other);
        CHECK(!effects.Normal().memory.Accesses() && !op.AdjustsStack());
        for (unsigned reserved : {1u << 14, 1u << 15, 1u << 29})
          CHECK(std::holds_alternative<native::Failure>((*decoder)(word | reserved, 0)));
      }
    }
    const auto sp = std::get<native::Operation>((*decoder)(base | 1023, 0));
    CHECK(sp.left_stack && sp.destination_stack && sp.AdjustsStack());
  }
  // Disabled tag access clears the tag, including when every tag is allowed.
  CHECK(arm64::TaggedOffset(0xab00000000000000ull, -16, 7, {false, 0}) ==
        0xa0fffffffffffff0ull);
  CHECK(arm64::TaggedOffset(0xafffffffffffffffull, 16, 1, {true, 0xffff}) ==
        0xb00000000000000full);
}

void TestTagMask() {
  const auto decoder = arm64::SelectDecoder("arm64+mte");
  CHECK(decoder.has_value());
  for (unsigned n : {0u, 31u}) {
    for (unsigned m : {1u, 31u}) {
      const auto word = 0x9ac01400u | (m << 16) | (n << 5);
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
            "requires_mte");
      const auto op = std::get<native::Operation>((*decoder)(word, 0));
      CHECK(op.op == Op::kSetIndexedBit && op.bits == 64 && !op.flags);
      CHECK(op.left_stack == (n == 31) && !op.right_stack && op.right == m);
      CHECK(op.field.source == 56 && op.field.width == 4);
      CHECK(std::holds_alternative<native::Failure>((*decoder)(word ^ (1u << 31), 0)));
      CHECK(std::holds_alternative<native::Failure>((*decoder)(word | (1u << 29), 0)));
    }
  }
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {3};
  auto& p = flow.graph;
  p.resize(5);
  p[0].operation.emplace(Op::kConstant, 64, 0);
  constexpr std::uint64_t mask = 0x8000000100000000ull;
  p[1].operation.emplace(Op::kConstant, 64, 1).value = mask;
  p[2].operation = std::get<native::Operation>((*decoder)(0x9ac11400, 0));
  p[3].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  p[4].operation.emplace(Op::kReturn, 64);
  for (std::uint64_t tag = 0; tag < 16; ++tag) {
    p[0].operation->value = 0xf0ffffffffffffffull | (tag << 56);
    auto facts = native::ProveRegisterReads(flow, arm64::kRegisters,
                                            native::CallDomain{0, true});
    CHECK(facts.At(3, native::RegisterFacts::Purpose::kCallTarget) ==
          (mask | (1ull << tag)));
  }
}

void TestPointerSlotWithReusedBase() {
  using Purpose = native::RegisterFacts::Purpose;
  const auto decoder = arm64::SelectDecoder("arm64");
  CHECK(decoder.has_value());
  native::Flow flow;
  flow.leaders = 2;
  flow.calls = {3};
  flow.derives_stack = true;
  flow.address_bases = 1u << 6;
  auto& p = flow.graph;
  p.resize(6);
  const auto decode = [&](unsigned word) {
    return std::get<native::Operation>((*decoder)(word, 0));
  };
  p[0].operation = decode(0xf90003e3);  // str x3, [sp]
  p[1].operation.emplace(Op::kConstant, 64, 6).value = 0x12000;
  p[2].leader = 1;
  p[2].operation = decode(0xf9400cc6);  // ldr x6, [x6, #24]
  p[3].operation = decode(0x94000000);
  p[4].operation = decode(0x910023e6);  // add x6, sp, #8
  p[5].operation = decode(0xd65f03c0);
  const auto observe = [&] {
    const auto facts = native::ProveRegisterReads(
        flow, arm64::kRegisters, native::CallDomain{0, true, true}, 1u << 6);
    CHECK(!facts.At(3, Purpose::kCodeArgument, 6));
    return facts.At(3, Purpose::kPointerSlot, 6);
  };
  CHECK(observe() == 0x12018);
  p[4].operation.emplace(Op::kNop, 64);
  CHECK(observe() == 0x12018);
  p[4].operation = decode(0x910023e6);
  p[1].operation = decode(0x910003e6);  // actual frame base
  CHECK(!observe());
  p[1].operation.emplace(Op::kNop, 64);  // unknown incoming address
  CHECK(!observe());
}

void TestConditionalFrameReplay() {
  using Purpose = native::RegisterFacts::Purpose;
  const auto decoder = arm64::SelectDecoder("arm64");
  CHECK(decoder.has_value());
  native::Flow flow;
  flow.calls = {1, 6};
  auto& p = flow.graph;
  p.resize(8);
  const auto decode = [&](unsigned word) {
    return std::get<native::Operation>((*decoder)(word, 0));
  };
  p[0].operation = decode(0xf90007e3);  // str x3, [sp, #8]
  p[1].operation = decode(0x94000000);
  p[5].operation = decode(0xf94007e9);  // ldr x9, [sp, #8]
  p[6].operation = decode(0xd63f0120);  // blr x9
  p[7].operation = decode(0xd65f03c0);
  const auto check = [&](std::optional<unsigned> expected) {
    native::CallDomain domain{0, true};
    const auto strict = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    domain.project_frame_candidate = true;
    const auto replay = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    domain.project_frame_candidate = false;
    domain.conditional_forwarding = true;
    const auto cold = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    CHECK(cold.At(6, Purpose::kFrameCallbackInput) == expected);
    CHECK(replay.At(6, Purpose::kFrameCallbackInput) == expected);
    CHECK(!strict.At(6, Purpose::kFrameCallbackInput));
    CHECK(!strict.At(6, Purpose::kIsolatedFrameCallbackInput));
    CHECK(!replay.At(6, Purpose::kIsolatedFrameCallbackInput));
    CHECK(!replay.At(6, Purpose::kCallTarget));
    CHECK(!replay.At(6, Purpose::kEntryTarget));
    CHECK(replay.reads.size() == strict.reads.size() + expected.has_value());
    for (const auto& read : strict.reads)
      CHECK(replay.At(read.instruction, read.purpose, read.argument) == read.value);
  };
  flow.leaders = 1;
  for (auto i : {2, 3, 4}) p[i].operation.emplace(Op::kNop, 64);
  check(3);
  p[3].operation = decode(0xb9000fff);  // str wzr, [sp, #12]
  check({});
  p[3].operation.emplace(Op::kNop, 64);
  flow.leaders = 3;
  p[2].operation.emplace(Op::kZero, 64, 0, 1);
  p[2].target = 5;
  p[3].leader = 1;
  p[5].leader = 2;
  check(3);
  p[3].operation = decode(0xf90007e4);  // competing definition
  check({});
  p[3].operation.emplace(Op::kNop, 64);
  p[4].operation.emplace(Op::kZero, 64, 0, 2);
  p[4].target = 3;
  check(3);
  p[3].operation = decode(0xf9000024);  // possible alias through x1
  check({});

  // Two slot reloads after an independently resolved entry input. Query
  // both with the same changed closure, even when only the latter survives.
  flow.leaders = 1;
  flow.calls = {2, 5, 7};
  p.clear();
  p.resize(9);
  p[0].operation = decode(0xf90007e3);  // str x3, [sp, #8]
  p[1].operation = decode(0xf9000be4);  // str x4, [sp, #16]
  p[2].operation = decode(0xd63f0040);  // blr x2
  p[4].operation = decode(0xf94007e9);  // ldr x9, [sp, #8]
  p[5].operation = decode(0xd63f0120);
  p[6].operation = decode(0xf9400be9);  // ldr x9, [sp, #16]
  p[7].operation = decode(0xd63f0120);
  p[8].operation = decode(0xd65f03c0);
  const auto compare = [&](unsigned word, std::optional<unsigned> a, std::optional<unsigned> b) {
    p[3].operation = decode(word);
    native::CallDomain domain{0, true};
    const auto strict = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    domain.project_frame_candidate = true;
    const auto replay = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    domain.conditional_forwarding = true;
    const auto cold = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    CHECK(replay.At(2, Purpose::kEntryTarget) == 2 && !replay.At(2, Purpose::kFrameCallbackInput));
    CHECK(replay.reads.size() == strict.reads.size() + a.has_value() + b.has_value());
    for (const auto& read : strict.reads)
      CHECK(replay.At(read.instruction, read.purpose, read.argument) == read.value);
    for (auto site : {5u, 7u}) {
      CHECK(cold.At(site, Purpose::kFrameCallbackInput) == (site == 5 ? a : b));
      CHECK(replay.At(site, Purpose::kFrameCallbackInput) == cold.At(site, Purpose::kFrameCallbackInput));
      CHECK(!replay.At(site, Purpose::kEntryTarget) && !replay.At(site, Purpose::kCallTarget));
      CHECK(!strict.At(site, Purpose::kFrameCallbackInput));
    }
  };
  compare(0xd503201f, 3, 4);   // nop
  compare(0xb9000fff, {}, 4);  // overwrite the high half of the first slot
  compare(0xb90013ff, 3, {});  // overwrite the low half of the second slot
  compare(0xb9001bff, 3, 4);   // adjacent write at 24
  compare(0xf9000024, {}, {});  // write through a possible alias

  // Interleave preserved-register reads with conditional slot candidates.
  // Physical order must survive compaction and the backwards merge.
  for (auto count : {200u, 201u, 400u, 800u}) {
    flow.calls.clear();
    p.clear();
    p.resize(4 + count * 3);
    p[0].operation = decode(0xf90007e3);
    p[1].operation = decode(0xf9000be4);
    p[2].operation = decode(0xaa0203f3);  // mov x19, x2
    for (unsigned i = 0; i < count; ++i) {
      const auto first = 3 + i * 3;
      p[first].operation = decode(0xd63f0260);  // blr x19
      p[first + 1].operation = decode(i % 2 ? 0xf9400be9 : 0xf94007e9);
      p[first + 2].operation = decode(0xd63f0120);
      flow.calls.push_back(first);
      flow.calls.push_back(first + 2);
    }
    p.back().operation = decode(0xd65f03c0);
    native::CallDomain domain{0, true};
    domain.project_frame_candidate = true;
    const auto batch = native::ProveRegisterReads(flow, arm64::kRegisters, domain);
    // The physical stack read and the conditional callback candidate
    // coexist at the same request. Only the former is unconditional.
    CHECK(batch.reads.size() == count * 3);
    for (unsigned i = 0; i < count; ++i) {
      const auto& strict = batch.reads[3 * i];
      const auto& loaded = batch.reads[3 * i + 1];
      const auto& candidate = batch.reads[3 * i + 2];
      CHECK(strict.instruction == 3 + i * 3 && strict.purpose == Purpose::kEntryTarget && strict.value == 2);
      CHECK(loaded.instruction == strict.instruction + 2 && loaded.purpose == Purpose::kTargetLoad &&
            loaded.value == strict.instruction + 1 && loaded.part == abcd::artifact::LoadPart::kSingle);
      CHECK(candidate.instruction == strict.instruction + 2 && candidate.purpose == Purpose::kFrameCallbackInput &&
            candidate.value == 3 + i % 2);
    }
  }
}

void TestAbsorbingOperands() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {2};
  auto& p = flow.graph;
  p.resize(4);
  auto& constant = p[0].operation.emplace(Op::kConstant, 64, 1);
  p[2].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  p[3].operation.emplace(Op::kReturn, 64);
  auto value = [&] {
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(2, native::RegisterFacts::Purpose::kCallTarget);
  };
  for (unsigned bits : {32u, 64u}) {
    const auto mask = UINT64_MAX >> (64 - bits);
    for (auto op : {Op::kMaxSigned, Op::kMinSigned, Op::kMaxUnsigned, Op::kMinUnsigned}) {
      const bool maximum = op == Op::kMaxUnsigned || op == Op::kMaxSigned;
      const auto endpoint = op == Op::kMaxUnsigned ? mask : op == Op::kMinUnsigned ? 0
                            : maximum ? mask >> 1 : (mask >> 1) + 1;
      for (bool swap : {false, true}) {
        p[1].operation.emplace(op, bits, 0, swap ? 2 : 1, swap ? 1 : 2);
        constant.value = endpoint | ~mask;
        CHECK(value() == endpoint);
        constant.value = maximum ? endpoint - 1 : endpoint + 1;
        CHECK(!value());
      }
    }
  }
  constant.value = 0;
  auto& product = p[1].operation.emplace(Op::kMultiplyAdd, 64, 0, 1, 2);
  product.extra = 3;
  CHECK(!value());
  product.extra = 1;
  CHECK(value() == 0);

  // The first iteration sees the upper endpoint. A conflicting backedge
  // must revoke that proof, including for a previously unknown left input.
  flow.leaders = 3;
  flow.calls = {4};
  p.resize(6);
  p[0].operation->value = UINT64_MAX;
  p[1].leader = 1;
  p[1].operation.emplace(Op::kMaxUnsigned, 64, 0, 2, 1);
  p[2].operation.emplace(Op::kConstant, 64, 1);
  p[3].operation.emplace(Op::kZero, 64, 0, 3);
  p[3].target = 1;
  p[4].leader = 2;
  p[4].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  p[5].operation.emplace(Op::kReturn, 64);
  for (bool conflict : {false, true}) {
    p[2].operation->value = UINT64_MAX - conflict;
    const auto facts = native::ProveRegisterReads(flow, arm64::kRegisters,
                                                  native::CallDomain{0, true});
    const auto target = facts.At(4, native::RegisterFacts::Purpose::kCallTarget);
    if (conflict) CHECK(!target);
    else CHECK(target == UINT64_MAX);
  }
}

void TestPartialRegisterProofs() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {7};
  auto& p = flow.graph;
  p.resize(9);
  auto& mask = p[0].operation.emplace(Op::kAnd, 64, 2, 1);
  mask.immediate = true;
  mask.value = 0xff;
  auto& force = p[1].operation.emplace(Op::kOr, 64, 3, 2);
  force.immediate = true;
  force.value = 0x100;
  auto& add = p[2].operation.emplace(Op::kAdd, 64, 4, 3);
  add.immediate = true;
  add.value = 0x100;
  p[3].operation.emplace(Op::kConstant, 64, 5).value = 64;
  p[4].operation.emplace(Op::kConstant, 64, 6).value = 128;
  auto& test = p[5].operation.emplace(Op::kAnd, 64, 7, 4);
  test.immediate = true;
  p[6].operation.emplace(Op::kNop, 64);
  auto& call = p[7].operation.emplace(Op::kCall, 64, 0, 7);
  call.register_target = true;
  p[8].operation.emplace(Op::kReturn, 64);
  auto target = [&] {
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(7, native::RegisterFacts::Purpose::kCallTarget);
  };

  // X4 ranges from 0x200 to 0x2ff. Only the final mask fixes the target.
  test.value = 0x300;
  CHECK(target() == 0x200);
  test.value = 0x380;
  CHECK(!target());  // Bit 7 still depends on X1.
  test.value = 0x300;
  add.value = 0x101;
  CHECK(!target());  // A low byte of 0xff now carries into bit 8.
  add.value = 0x100;

  // CSEL X8,X5,X6,EQ reads the flags from TST or its data-producing form.
  test.flags = true;
  auto& select = p[6].operation.emplace(Op::kSelect, 64, 8, 5, 6);
  select.condition = 0;
  call.left = 8;
  for (unsigned dst : {arm64::kRegisters.zero, 7u}) {
    test.dst = dst;
    test.value = 0x100;
    CHECK(target() == 64);
    test.value = 0x200;
    CHECK(target() == 128);
    test.value = 0x80;
    CHECK(!target());
  }

  // X3 contains a variable shift distance. The high bits cannot affect
  // the target. Varying a consumed bit must withdraw the target proof.
  mask.value = ~std::uint64_t{63};
  force.value = 2;
  p[2].operation.emplace(Op::kConstant, 64, 5).value = 64;
  p[3].operation.emplace(Op::kLsl, 64, 4, 5, 3);
  p[5].operation.emplace(Op::kNop, 64);
  p[6].operation.emplace(Op::kNop, 64);
  call.left = 4;
  CHECK(target() == 256);
  mask.value |= 1;
  CHECK(!target());
}

void TestPointerDifference() {
  const auto decoder = arm64::SelectDecoder("arm64+mte");
  CHECK(decoder && !arm64::SelectDecoder("arm64+mte+mte"));
  // Disagreeing tags must not reach either the value or flag fact.
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {4};
  auto& p = flow.graph;
  p.resize(6);
  p[0].operation.emplace(Op::kConstant, 64, 0).value = 0x1280000000000000ull;
  p[1].operation.emplace(Op::kConstant, 64, 1).value = 0xee80000000000000ull;
  p[2].operation = std::get<native::Operation>((*decoder)(0xbac10000, 0));
  p[3].operation.emplace(Op::kReadFlags, 64, 2);
  p[4].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  p[5].operation.emplace(Op::kReturn, 64);
  auto value = [&](unsigned reg) {
    p[4].operation->left = reg;
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(4, native::RegisterFacts::Purpose::kCallTarget);
  };
  CHECK(value(0) == 0);
  CHECK(value(2) == 0x60000000);
  p[1].operation->value = 0;
  CHECK(value(0) == 0xff80000000000000ull);
  CHECK(value(2) == 0xa0000000);
  p[2].operation = std::get<native::Operation>((*decoder)(0xbac103e0, 0));
  CHECK(!value(0) && !value(2));
  for (unsigned flags : {0u, 1u}) {
    for (unsigned n : {0u, 31u}) {
      for (unsigned m : {1u, 31u}) {
        const auto word = 0x9ac0001fu | (flags << 29) | (m << 16) | (n << 5);
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
              "requires_mte");
        const auto op = std::get<native::Operation>(
            arm64::Decode(word, 0, {.memory_tagging = true}));
        const auto lifted = std::get<native::Operation>((*decoder)(word, 0));
        CHECK(lifted.op == (flags ? Op::kSub : Op::kNop));
        CHECK(op.op == Op::kSub && op.flags == bool(flags) && op.bits == 64);
        CHECK(op.left == n && op.right == m && op.dst == 31);
        CHECK(op.left_stack == (n == 31) && op.right_stack == (m == 31));
        CHECK(op.left_extension.width == 56 && op.left_extension.sign &&
              op.right_extension.width == 56 && op.right_extension.sign);
        CHECK(std::holds_alternative<native::Failure>((*decoder)(word ^ (1u << 31), 0)));
        CHECK(std::holds_alternative<native::Failure>((*decoder)(word | 0x400, 0)));
      }
    }
  }
}

void TestScalarIdentityWrites() {
  const auto lift = *arm64::SelectDecoder("arm64+cssc");
  auto operation = [&](unsigned word) {
    return std::get<native::Operation>(lift(word, 0));
  };
  // The raw decoder retains the instruction. Only a full-width self-copy
  // can preserve an existing saved register or an address proof.
  for (unsigned word : {0xb3401e73u, 0xd340fe73u, 0x9340fe73u, 0xb340fe73u,
                        0x8b3f8e73u, 0x91c40273u, 0x9ad36273u}) {
    CHECK(std::get<native::Operation>(arm64::Decode(word, 0, {true})).op != Op::kNop);
    const auto op = operation(word);
    CHECK(op.op == Op::kNop && op.identity_write && op.dst == 19);
  }
  // A W write clears the high half, even for a same-position merge.
  for (unsigned word : {0x33001e73u, 0x0b3f8e73u, 0x11c40273u, 0x1ad36273u}) {
    const auto op = operation(word);
    CHECK(op.op == Op::kOr && op.bits == 32 && !op.identity_write);
  }
  CHECK(operation(0xb3412273).op == Op::kMergeField);
  CHECK(operation(0xcb33e273).op == Op::kConstant);
  CHECK(operation(0xeb33e273).op == Op::kSub && operation(0xeb33e273).flags);
  CHECK(operation(0xcb33c273).op == Op::kSub);
  CHECK(operation(0xcb336673).op == Op::kSub);
  CHECK(operation(0x9adf6273).op == Op::kMaxSigned);
  // An immediate sharing encoding bits with XZR is still nonzero.
  CHECK(operation(0x91cfe273).op == Op::kMinUnsigned);
  CHECK(operation(0x91c7e273).op == Op::kMaxUnsigned);
  // EXTR at bit zero reads Rm, even when Rd aliases the unused Rn.
  for (unsigned size : {0u, 1u}) {
    const auto extract = 0x13800000u | (size << 31) | (size << 22);
    const auto word = extract | (7u << 16) | (3u << 5) | 3u;
    CHECK(std::get<native::Operation>(arm64::Baseline(word, 0)).op == Op::kExtractPair);
    for (auto move : {word, (size << 31) | 0x110000e3u, (size << 31) | 0x514000e3u}) {
      const auto op = operation(move);
      CHECK(op.RegisterMove(31) && op.right == 7 && op.dst == 3 && op.bits == (size ? 64 : 32));
      CHECK(arm64::MatchesStateStep(move, op));
      CHECK(!arm64::MatchesStateStep(move | (1u << 10), op));
      CHECK(!arm64::MatchesStateStep(move ^ (1u << 29), op));
    }
    const auto self = operation(extract | (3u << 16) | 3u);
    CHECK(size ? self.op == Op::kNop && self.identity_write : self.RegisterMove(31) && self.bits == 32);
    CHECK(operation(word | (1u << 10)).op == Op::kExtractPair);
    CHECK(operation(word | (31u << 16)).op == Op::kConstant);
    CHECK(operation((size << 31) | 0x310000e3u).flags);
    CHECK(operation((size << 31) | 0x110003e3u).op == Op::kStackAddress);
    CHECK(operation((size << 31) | 0x110000ffu).op == Op::kSetStack);
  }
}

void TestDiscardedResults() {
  const auto decode = *arm64::SelectDecoder("arm64");
  for (unsigned width : {0u, 1u << 31}) {
    for (unsigned word : {0x0b01001fu, 0x1a01001fu, 0x1a81001fu, 0x1ac1081fu,
                          0x2a01001fu, 0x5280001fu}) {
      CHECK(std::get<native::Operation>(decode(width | word, 0)).op == Op::kNop);
      CHECK(std::get<native::Operation>(arm64::Baseline(width | word, 0)).op !=
            Op::kNop);
    }
    for (unsigned word : {0x2b01001fu, 0x3a01001fu, 0x7100001fu}) {
      const auto op = std::get<native::Operation>(decode(width | word, 0));
      CHECK(op.flags && op.op != Op::kNop);
    }
  }
  for (auto word : {0xd360ffe8u, 0x93403fe1u, 0x53001fe2u}) {
    const auto zero = std::get<native::Operation>(decode(word, 0));
    CHECK(zero.op == Op::kConstant && arm64::MatchesStateStep(word, zero));
    CHECK(!arm64::MatchesStateStep(word ^ 32, zero));
    CHECK(!arm64::MatchesStateStep(word ^ (1u << 22), zero));
    CHECK(!arm64::MatchesStateStep(word ^ (1u << 29), zero));
  }
  for (unsigned word : {0xaa1303f3u, 0x91000273u, 0xd1000273u}) {
    const auto op = std::get<native::Operation>(decode(word, 0));
    CHECK(op.op == Op::kNop && op.identity_write && op.dst == 19);
    CHECK(std::get<native::Operation>(decode(word ^ (1u << 31), 0)).op != Op::kNop);
    native::Point point{};
    point.operation = op;
    CHECK(arm64::MatchesControlStep(word, 0, point));
    for (auto mask : {1u, 32u, 1024u, 65536u, 1u << 29, 1u << 31})
      CHECK(!arm64::MatchesControlStep(word ^ mask, 0, point));
    CHECK(!arm64::MatchesControlStep(0xd503201fu, 0, point));
    point.operation->symbolic_pc = true;
    CHECK(!arm64::MatchesControlStep(word, 0, point));
    point.operation->symbolic_pc = false;
    point.operation->identity_write = false;
    CHECK(!arm64::MatchesControlStep(word, 0, point));
  }
  CHECK(std::get<native::Operation>(decode(0xd10043ff, 0)).AdjustsStack());
  CHECK(std::get<native::Operation>(decode(0xf940001f, 0)).ReadsMemory());
  CHECK(std::get<native::Operation>(decode(0xf900001f, 0)).WritesMemory());
  CHECK(std::holds_alternative<native::Failure>(decode(0x0b01801f, 0)));
}

void TestSystemAccess() {
  // Baseline scalar system data. Independent encodings exercise the whole
  // Rt domain, including the zero register and the preserved ABI registers.
  for (unsigned base : {0xd5380000u, 0xd53800a0u, 0xd53800c0u, 0xd53b0020u,
                        0xd53b00e0u, 0xd53b4400u, 0xd53b4420u, 0xd53bd040u,
                        0xd53bd060u, 0xd53be000u, 0xd53be020u, 0xd53be040u}) {
    const bool writable = base == 0xd53b4400 || base == 0xd53b4420 || base == 0xd53bd040 ||
                          base == 0xd53bd060 || base == 0xd53be000;
    for (unsigned rt = 0; rt < 32; ++rt) {
      const auto read = std::get<native::Operation>(arm64::Baseline(base | rt, 0));
      CHECK(read.op == Op::kSystemRead && read.dst == rt && read.bits == 64);
      CHECK(!read.NoDataResult() && !read.HasPairedResult() && !read.flags);
      CHECK(read.value == ((base >> 5) & 0xffff) && !read.AccessesMemory());
      const auto effect = native::ProjectEffects(read);
      CHECK(effect.Observable() && effect.normal.Describe().reads_execution_state);
      CHECK(effect.abrupt == ir::Completion::kMayFault);
      const auto result = arm64::Baseline((base ^ (1u << 21)) | rt, 0);
      if (!writable) {
        CHECK(std::get<native::Failure>(result).reason == "readonly_system_register");
        continue;
      }
      const auto& write = std::get<native::Operation>(result);
      CHECK(write.op == Op::kSystemWrite && write.left == rt && write.NoDataResult());
      CHECK(write.value == read.value && !write.AccessesMemory() && !write.flags);
      CHECK(native::ProjectEffects(write).Observable());
      CHECK(native::ProjectEffects(write).abrupt == ir::Completion::kMayFault);
    }
  }
  const auto decode = *arm64::SelectDecoder(
      "arm64+sysreg128+sysinstr128+uao+pan+nmi+ebep+dit+ssbs+mte");
  constexpr std::pair<unsigned, Op> forms[]{
      {0xd5700000, Op::kSystemReadPair}, {0xd5500000, Op::kSystemWritePair},
      {0xd5480000, Op::kSystemInstructionPair}, {0xd5080000, Op::kSystemInstruction},
      {0xd5280000, Op::kSystemInstructionResult}};
  for (const auto& [base, kind] : forms) {
    const bool registers = kind == Op::kSystemReadPair || kind == Op::kSystemWritePair;
    const bool pair = kind == Op::kSystemInstructionPair;
    const bool read = kind == Op::kSystemReadPair || kind == Op::kSystemInstructionResult;
    for (unsigned rt = 0; rt < 32; ++rt) {
      for (auto selector : {0u, 0x54320u, registers ? 0xfffe0u : 0x7ffe0u}) {
        const auto word = base | selector | rt;
        if (registers || pair)
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
                (registers ? "requires_sysreg128" : "requires_sysinstr128"));
        const auto result = decode(word, 0);
        if ((rt & 1) && (registers || (pair && rt != 31))) {
          CHECK(std::get<native::Failure>(result).reason == "reserved_system_pair");
          continue;
        }
        const auto& op = std::get<native::Operation>(result);
        CHECK(op.op == kind && op.SystemAccess() && op.NoDataResult() != read);
        CHECK(op.value == ((word >> 5) & 65535) && !op.AccessesMemory());
        CHECK((read ? op.dst : op.left) == rt);
        CHECK(op.HasPairedResult() == (kind == Op::kSystemReadPair));
        if (op.HasPairedResult()) CHECK(op.SecondResult() == rt + 1);
        if (!read && (pair || registers)) CHECK(op.right == (rt == 31 ? 31 : rt + 1));
      }
    }
  }
  for (unsigned field = 3; field < 64; ++field) {
    for (unsigned operand = 0; operand < 16; ++operand) {
      auto word = 0xd500401fu | ((field >> 3) << 16) | (operand << 8) | ((field & 7) << 5);
      const auto result = decode(word, 0);
      const bool supported = field == 3 || field == 4 || (field == 8 && operand < 4) ||
                             field == 25 || field == 26 || field == 28 || field == 30 || field == 31;
      if (supported) {
        const auto& op = std::get<native::Operation>(result);
        CHECK(op.op == Op::kWriteProcessorState && op.value == field * 16 + operand);
      } else {
        CHECK(std::holds_alternative<native::Failure>(result));
      }
    }
  }
}

void TestSystemExceptions() {
  constexpr std::pair<unsigned, Op> forms[] = {
      {0xd4000001, Op::kSupervisorCall}, {0xd4000002, Op::kHypervisorCall},
      {0xd4000003, Op::kMonitorCall}, {0xd4400000, Op::kDebugHalt},
      {0xd4a00001, Op::kDebugChangeState}, {0xd4a00002, Op::kDebugChangeState},
      {0xd4a00003, Op::kDebugChangeState}};
  for (const auto& [base, expected] : forms) {
    for (unsigned imm = 0; imm <= 0xffff; ++imm) {
      const auto word = base | (imm << 5);
      const auto decoded = arm64::Baseline(word, 4);
      const auto* op = std::get_if<native::Operation>(&decoded);
      CHECK(op && op->op == expected && op->value == imm);
      const bool debug = expected == Op::kDebugChangeState;
      CHECK(op->destination_level == (debug ? (base & 3) : 0));
      CHECK(op->EnvironmentTransfer() == !debug);
      CHECK(native::LocalPath(expected) == (debug ? ir::NormalPath::kTerminal
                                                 : ir::NormalPath::kFallthrough));
      CHECK(std::holds_alternative<native::Failure>(
          arm64::Baseline(word ^ 16, 4)));
    }
  }
  auto state = abi::Aapcs64::Entry(true);
  state.entry_inputs = 0xff;
  bool private_writes = true;
  const auto svc = std::get<native::Operation>(arm64::Baseline(0xd4000001, 0));
  CHECK(abi::Aapcs64::Transfer(svc, arm64::kRegisters, state, &private_writes).empty());
  CHECK(!private_writes && state.entry_inputs == 0);
  const auto profile = *arm64::SelectDecoder("arm64+chk+gcs");
  const auto check = std::get<native::Operation>(profile(0xd503251f, 0));
  CHECK(check.op == Op::kFeatureCheck && check.left == 16 && check.dst == 16);
  CHECK(std::get<native::Failure>(arm64::Baseline(0xd503251f, 0)).reason == "requires_chk");
  CHECK(std::get<native::Operation>((*arm64::SelectDecoder("arm64+chk"))(
            0xd503251f, 0)).op == Op::kNop);
  for (unsigned hint = 0; hint < 128; ++hint) {
    const auto decoded = arm64::Baseline(0xd503201f | (hint << 5), 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    const bool unassigned = hint == 9 || hint == 11 || hint == 13 || hint == 15 ||
                            hint == 21 || hint == 23 || hint == 33 || hint == 35 ||
                            hint == 37 || (hint > 40 && hint < 48) || hint > 52;
    CHECK(bool(op && op->op == Op::kNop) == (unassigned || hint == 0));
    if (unassigned) CHECK(!native::ProjectEffects(*op).Observable());
  }
}

void TestDecoder() {
  const auto system = *arm64::SelectDecoder(
      "arm64+wfxt+xs+bti+clrbhb+ras+spe+trf+cmh+pcdphint+gcs");
  for (auto word : {0xd50322dfu, 0xd503269fu, 0xd503265fu, 0xd503267fu,
                    0xd503261fu, 0xd503263fu}) {
    auto hint = std::get<native::Operation>(system(word, 0));
    CHECK(arm64::MatchesStateStep(word, hint));
    for (unsigned bit = 0; bit < 32; ++bit)
      CHECK(!arm64::MatchesStateStep(word ^ (1u << bit), hint));
    hint.value ^= 1;
    CHECK(!arm64::MatchesStateStep(word, hint));
  }
  CHECK(!arm64::SelectDecoder("arm64+cmh+wfxt+cmh"));
  CHECK(!arm64::SelectDecoder("arm64+ls64-accdata+ls64"));
  const auto matches_wait = [](std::uint32_t word, native::Operation op) {
    std::array<std::uint8_t, 4> code{};
    for (unsigned i = 0; i < 4; ++i) code[i] = word >> (8 * i);
    std::array<native::Point, 1> graph{};
    graph[0].operation = op;
    arm64::OpenStateChecks checks(code, graph, 64);
    const auto event = checks.Wait(0);
    return event && event->word == word && event->pc == 64 && !checks.Wait(0);
  };
  for (unsigned rt = 0; rt < 32; ++rt) {
    for (auto word : {0xd5031000u | rt, 0xd5031020u | rt}) {
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_wfxt");
      const auto wait = std::get<native::Operation>(system(word, 0));
      CHECK(wait.Waits() && wait.left == rt && wait.dst == 31 && !wait.left_stack);
      CHECK(!arm64::MatchesStateStep(word, wait));
      CHECK(matches_wait(word, wait) && !matches_wait(word ^ 32, wait));
      CHECK(!matches_wait(word ^ 1, wait) && !native::OpenStep{}.MatchesBoundary(wait));
      auto changed = wait;
      changed.left_stack = true;
      CHECK(!matches_wait(word, changed));
    }
  }
  for (auto word : {0xd69f03e0u, 0xd6bf03e0u}) {
    const auto transfer = std::get<native::Operation>(system(word, 0));
    CHECK(!transfer.right_stack && !transfer.PlainReturn());
    CHECK(native::LocalPath(transfer.op) == ir::NormalPath::kTerminal);
    for (unsigned bit = 0; bit < 10; ++bit)
      CHECK(std::holds_alternative<native::Failure>(system(word ^ (1u << bit), 0)));
  }
  for (unsigned option = 0; option < 4; ++option) {
    const auto barrier = std::get<native::Operation>(system(0xd503323fu | option << 10, 0));
    CHECK(barrier.op == Op::kDataSyncBarrierNonXS && barrier.value == option);
    CHECK(arm64::MatchesStateStep(0xd503323fu | option << 10, barrier));
    CHECK(!arm64::MatchesStateStep(0xd503323fu | (option ^ 1) << 10, barrier));
    const auto landing = std::get<native::Operation>(system(0xd503241fu | option << 6, 0));
    CHECK(landing.op == Op::kBranchTargetIdentification && landing.value == option);
    CHECK(!arm64::MatchesStateStep(0xd503241fu | option << 6, landing));
  }
  const auto barriers = *arm64::SelectDecoder("arm64+sb");
  for (auto word : {0xd503221fu, 0xd503223fu, 0xd503225fu, 0xd503227fu}) {
    const auto op = std::get<native::Operation>(system(word, 0));
    CHECK(op.Barrier() && !arm64::MatchesStateStep(word, op));
  }
  for (const auto decode : {*arm64::SelectDecoder("arm64"), barriers}) {
    for (auto [hint, expected] : {std::pair{0u, Op::kNop},
                                  std::pair{1u, Op::kYieldHint},
                                  std::pair{4u, Op::kSendEvent},
                                  std::pair{5u, Op::kSendLocalEvent}}) {
      const auto word = 0xd503201fu | (hint << 5);
      const auto op = std::get<native::Operation>(decode(word, 0));
      CHECK(op.op == expected && op.ExecutionHint() == (hint != 0));
      if (hint) {
        CHECK(arm64::MatchesStateStep(word, op));
        CHECK(!arm64::MatchesStateStep(word ^ 32, op));
        auto changed = op;
        changed.flags = true;
        CHECK(!arm64::MatchesStateStep(word, changed));
      }
      CHECK(op.PreservesRegisterFile() && !op.Barrier() && !op.AccessesMemory());
      CHECK(std::holds_alternative<native::Failure>(decode(word ^ 1, 0)));
    }
    // Waiting may block or trap. Never treat it as sending an event.
    for (auto word : {0xd503205fu, 0xd503207fu}) {
      const auto wait = std::get<native::Operation>(decode(word, 0));
      CHECK(wait.Waits() && !wait.ExecutionHint() && wait.PreservesRegisterFile());
      CHECK(!arm64::MatchesStateStep(word, wait));
      CHECK(matches_wait(word, wait) && !matches_wait(word ^ 32, wait));
      CHECK(!matches_wait(0xd50320bfu, wait));
      CHECK(std::holds_alternative<native::Failure>(decode(word ^ 1, 0)));
    }
    for (unsigned hint : {6u, 20u}) {
      const auto word = 0xd503201fu | (hint << 5);
      const auto op = std::get<native::Operation>(decode(word, 0));
      CHECK(op.op == (hint == 6 ? Op::kDataGatheringHint
                                : Op::kConsumptionOfSpeculativeDataBarrier));
      CHECK(op.Barrier() && !op.AccessesMemory());
      CHECK(arm64::MatchesStateStep(word, op) && !arm64::MatchesStateStep(word ^ 32, op));
      // The predecessor of DGH is SEVL, checked above.
      if (hint == 20)
        CHECK(std::holds_alternative<native::Failure>(decode(word - 32, 0)));
      if (hint == 20)
        CHECK(std::get<native::Operation>(decode(word + 32, 0)).op == Op::kNop);
      for (auto other : {word ^ 1, word ^ 2})
        CHECK(std::holds_alternative<native::Failure>(decode(other, 0)));
    }
  }
  for (unsigned option = 0; option < 16; ++option)
    for (unsigned kind = 0; kind < 4; ++kind) {
      const auto word = 0xd503309fu | (kind << 5) | (option << 8);
      const auto decoded = barriers(word, 0);
      const bool supported =
          kind == 3   ? option == 0
          : kind == 2 ? option == 15
                      : (option % 4 != 0 || (kind == 0 && option <= 4));
      CHECK(std::holds_alternative<native::Operation>(decoded) == supported);
      if (!supported) {
        // Even agreeing fields cannot authorize a reserved option.
        constexpr Op kinds[]{Op::kDataSyncBarrier, Op::kDataMemoryBarrier,
                             Op::kInstructionSyncBarrier, Op::kSpeculationBarrier};
        native::Operation invalid{kinds[kind], 0};
        invalid.value = option;
        CHECK(!arm64::MatchesStateStep(word, invalid));
        continue;
      }
      const auto op = std::get<native::Operation>(decoded);
      CHECK(op.Barrier() && op.value == option && !op.AccessesMemory());
      CHECK(arm64::MatchesStateStep(word, op) && !arm64::MatchesStateStep(word ^ 32, op));
      auto changed = op;
      changed.value ^= 1;
      CHECK(!arm64::MatchesStateStep(word, changed));
      CHECK(std::holds_alternative<native::Operation>(
                arm64::Baseline(word, 0)) == (kind != 3));
    }
  using native::MemoryOrder;
  const auto atomic = *arm64::SelectDecoder("arm64+lse");
  const auto check_update = [](const native::Operation& op, unsigned bytes,
                               bool conditional, MemoryOrder order, ir::Storage storage) {
    const auto effects = native::ProjectEffects(op);
    CHECK(effects.abrupt == ir::Completion::kMayFault);
    for (const auto& phase : {effects.Normal(), effects.BeforeAbrupt()}) {
      const auto& access = phase.memory;
      CHECK(access.reads == storage && access.writes == storage);
      CHECK(access.atomic_update && !access.exclusive && !access.atomic_transfer);
      CHECK(access.conditional == conditional && access.order == order);
      CHECK(access.sequence.Bytes() == bytes && !access.unprivileged_request);
      CHECK(access.write_check == ir::WriteCheck::kNone);
    }
  };
  for (unsigned size = 0; size < 4; ++size)
    for (unsigned mode = 0; mode < 4; ++mode)
      for (unsigned action = 0; action < 10; ++action)
        for (unsigned result : {0u, 3u, 31u}) {
          const bool cas = action == 9;
          const unsigned word =
              (size << 30) | (3u << 5) |
              (cas ? 0x08a07c01u | (result << 16) | ((mode & 2) << 21) |
                         ((mode & 1) << 15)
                   : 0x38210000u | (mode << 22) | (action << 12) | result);
          const auto op = std::get<native::Operation>(atomic(word, 0));
          CHECK(op.op == Op::kAtomic && op.dst == result && op.left == 3 &&
                op.right == 1);
          CHECK(op.memory.bits == (8u << size) &&
                unsigned(op.memory.action) == action);
          const bool acquire = (mode & 2) && result != 31;
          const auto order = acquire ? (mode & 1 ? MemoryOrder::kAcquireRelease
                                                 : MemoryOrder::kAcquire)
                                     : (mode & 1 ? MemoryOrder::kRelease
                                                 : MemoryOrder::kPlain);
          CHECK(op.memory.order == order);
          check_update(op, 1u << size, cas, order, ir::Storage::kAny);
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
                "requires_lse");
        }
  for (unsigned wide = 0; wide < 2; ++wide)
    for (unsigned mode = 0; mode < 4; ++mode)
      for (unsigned expected = 0; expected < 32; ++expected)
        for (unsigned replacement = 0; replacement < 32; ++replacement) {
          const unsigned word = 0x08207fe0u | (wide << 30) |
                                ((mode & 2) << 21) | ((mode & 1) << 15) |
                                (expected << 16) | replacement;
          const auto decoded = atomic(word, 0);
          if ((expected | replacement) & 1) {
            CHECK(std::get<native::Failure>(decoded).reason ==
                  "unaligned_atomic_register_pair");
            continue;
          }
          const auto op = std::get<native::Operation>(decoded);
          CHECK(op.op == Op::kAtomic && op.memory.pair && op.memory.stack);
          CHECK(op.memory.action == native::AtomicAction::kCompareExchange);
          CHECK(op.dst == expected && op.memory.second == expected + 1);
          CHECK(op.right == replacement && op.extra == replacement + 1);
          CHECK(op.bits == (wide ? 64u : 32u) && op.memory.bits == op.bits);
          constexpr MemoryOrder orders[]{MemoryOrder::kPlain, MemoryOrder::kRelease,
                                         MemoryOrder::kAcquire, MemoryOrder::kAcquireRelease};
          check_update(op, 8u << wide, true, orders[mode], ir::Storage::kStack);
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
                "requires_lse");
        }
  // Signed byte displacements, no base writeback. The SIMD/FP encoding
  // space does not define matching unprivileged transfers.
  for (unsigned size = 0; size < 4; ++size)
    for (unsigned kind = 0; kind < 4; ++kind)
      for (unsigned imm = 0; imm < 512; ++imm)
        for (unsigned base : {0u, 31u}) {
          const auto word = 0x38000800u | (size << 30) | (kind << 22) |
                            (imm << 12) | (base << 5);
          CHECK(std::holds_alternative<native::Failure>(
              arm64::Baseline(word | (1u << 26), 0)));
          const auto decoded = arm64::Baseline(word, 0);
          if ((size == 3 && kind >= 2) || (size == 2 && kind == 3)) {
            CHECK(std::holds_alternative<native::Failure>(decoded));
            continue;
          }
          const auto& op = std::get<native::Operation>(decoded);
          CHECK(op.op == (kind ? Op::kLoad : Op::kStore));
          CHECK(op.memory.unprivileged_request && !op.memory.Writeback());
          CHECK(op.memory.stack == (base == 31) && op.memory.sign == (kind >= 2));
          CHECK(op.memory.bits == (8u << size));
          CHECK(op.bits == (size == 3 || kind == 2 ? 64u : 32u));
          CHECK(op.displacement == (imm < 256 ? int(imm) : int(imm) - 512));
          const auto view = native::ProjectEffects(op);
          CHECK(view.Normal().memory.unprivileged_request &&
                view.BeforeAbrupt().memory.unprivileged_request &&
                view.FaultAt(0) && view.FaultAt(0)->bytes == (1u << size) &&
                !view.FaultAt(1));
          const auto ordinary = arm64::Baseline(word & ~(1u << 11), 0);
          CHECK(!std::get<native::Operation>(ordinary).memory.unprivileged_request);
        }
  const auto ordered = *arm64::SelectDecoder("arm64+lor+rcpc2");
  CHECK(!arm64::SelectDecoder("arm64+rcpc+rcpc2"));
  for (unsigned size = 0; size < 4; ++size) {
    for (unsigned operands = 0; operands < 1024; ++operands) {
      for (unsigned mode = 0; mode < 5; ++mode) {
        const unsigned encodings[] = {0x08dffc00u, 0x089ffc00u, 0x08df7c00u,
                                      0x089f7c00u, 0x38bfc000u};
        const MemoryOrder orders[] = {
            MemoryOrder::kAcquire, MemoryOrder::kRelease,
            MemoryOrder::kLimitedAcquire, MemoryOrder::kLimitedRelease,
            MemoryOrder::kAcquireRcpc};
        const auto word = (size << 30) | encodings[mode] | operands;
        const auto op = std::get<native::Operation>(ordered(word, 0));
        CHECK(op.memory.order == orders[mode] &&
              op.memory.bits == (8u << size));
        CHECK(op.bits == (size == 3 ? 64u : 32u) &&
              op.left == (operands >> 5) && op.dst == (operands & 31));
        CHECK(op.memory.stack == (op.left == 31) && !op.memory.Writeback());
        CheckScalarAccess(op, !(mode % 2), 1u << size, (operands >> 5) == 31, orders[mode]);
        if (operands == 32) RecordScalarAccess(word);
        if (mode < 2)
          CHECK(std::holds_alternative<native::Failure>(ordered(word ^ (1u << 16), 0)));
        else
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason ==
                (mode == 4 ? "requires_rcpc" : "requires_lor"));
        CHECK(std::holds_alternative<native::Operation>(
                  arm64::Baseline(word, 0)) == (mode < 2));
      }
    }
    for (unsigned kind = 0; kind < 4; ++kind)
      for (unsigned imm = 0; imm < 512; ++imm) {
        const auto word =
            (size << 30) | 0x19000000u | (kind << 22) | (imm << 12) | 0x20u;
        const auto decoded = ordered(word, 0);
        if ((size == 3 && kind >= 2) || (size == 2 && kind == 3)) {
          CHECK(std::holds_alternative<native::Failure>(decoded));
          continue;
        }
        const auto op = std::get<native::Operation>(decoded);
        CHECK(op.displacement == (imm < 256 ? int(imm) : int(imm) - 512));
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_rcpc2");
        if (!imm) RecordScalarAccess(word);
        CheckScalarAccess(op, kind != 0, 1u << size, false,
                          kind == 0 ? MemoryOrder::kRelease : MemoryOrder::kAcquireRcpc);
        CHECK(op.memory.sign == (kind >= 2) && op.memory.bits == (8u << size));
      }
  }
  for (unsigned size = 0; size < 4; ++size)
    for (unsigned mode = 0; mode < 4; ++mode)
      for (unsigned status = 0; status < 32; ++status)
        for (unsigned data = 0; data < 32; ++data) {
          const bool load = mode & 2;
          const unsigned word = 0x08007c20u | (size << 30) |
                                ((mode & 2) << 21) | ((mode & 1) << 15) |
                                (status << 16) | data;
          const auto decoded = arm64::Baseline(word, 0);
          if (load ? status != 31 : status == data || status == 1) {
            CHECK(std::holds_alternative<native::Failure>(decoded));
            continue;
          }
          const auto op = std::get<native::Operation>(decoded);
          CHECK(op.memory.exclusive && !op.memory.pair &&
                op.memory.bits == (8u << size));
          CHECK(op.dst == data && op.left == 1 &&
                op.ConditionalStore() == !load);
          CHECK(load || op.memory.status == status);
          CheckScalarAccess(op, load, 1u << size, false,
                            (mode & 1) ? (load ? MemoryOrder::kAcquire : MemoryOrder::kRelease)
                                       : MemoryOrder::kPlain, false, true);
          if (!data && status == (load ? 31u : 2u)) RecordScalarAccess(word);
        }
  for (unsigned option = 0; option < 16; ++option) {
    auto op = std::get<native::Operation>(
        arm64::Baseline(0xd503305fu | (option << 8), 0));
    CHECK(op.op == Op::kClearExclusive && op.value == option);
    CHECK(std::holds_alternative<native::Failure>(
        arm64::Baseline(0xd503305eu | (option << 8), 0)));
  }
  for (auto invalid :
       {"arm64+", "arm64++cssc", "arm64+flagm+flagm2", "arm64+cssc+cssc",
        "arm64+flagm2+flagm", "arm64+unknown"})
    CHECK(!arm64::SelectDecoder(invalid));
  const auto flags = *arm64::SelectDecoder("arm64+flagm");
  const auto full = *arm64::SelectDecoder("arm64+flagm2+cssc");
  for (unsigned reg = 0; reg < 32; ++reg) {
    for (unsigned rotate = 0; rotate < 64; ++rotate)
      for (unsigned mask = 0; mask < 16; ++mask) {
        const auto word = 0xba000400u | (rotate << 15) | (reg << 5) | mask;
        const auto op = std::get<native::Operation>(flags(word, 0));
        CHECK(op.op == Op::kRotateFlags && op.flags && op.dst == 31 &&
              op.left == reg);
        CHECK(op.distance == rotate && op.value == mask);
        CHECK(std::holds_alternative<native::Failure>(full(word | 16, 0)));
      }
    for (unsigned wide : {0u, 1u}) {
      const auto word = 0x3a00080du | (wide << 14) | (reg << 5);
      const auto op = std::get<native::Operation>(full(word, 0));
      CHECK(op.op == Op::kEvaluateFlags && op.left == reg && op.dst == 31 &&
            op.flags);
      CHECK(op.field.width == (wide ? 16 : 8));
      CHECK(std::holds_alternative<native::Failure>(flags(word ^ 1, 0)));
    }
  }
  // Enumerate width, op54, op31, subtract and all accumulator fields.
  for (unsigned prefix = 0; prefix < 8; ++prefix)
    for (unsigned family = 0; family < 8; ++family)
      for (unsigned lower = 0; lower < 64; ++lower) {
        const auto word =
            0x1b020020u | (prefix << 29) | (family << 21) | (lower << 10);
        const auto decoded = arm64::Decode(word, 0, {});
        const bool low = family == 0 && (prefix == 0 || prefix == 4);
        const bool wide = prefix == 4 && (family == 1 || family == 5);
        const bool high =
            prefix == 4 && (family == 2 || family == 6) && lower == 31;
        CHECK(std::holds_alternative<native::Operation>(decoded) ==
              (low || wide || high));
        if (!high) continue;
        const auto& op = std::get<native::Operation>(decoded);
        CHECK(op.op == (family == 2 ? Op::kSignedMultiplyHigh
                                    : Op::kUnsignedMultiplyHigh));
        CHECK(op.bits == 64 && op.dst == 0 && op.left == 1 && op.right == 2 &&
              !op.flags);
      }
  struct Example {
    std::uint32_t word;
    Op op;
  };
  for (const auto& e : std::array{Example{0xdac02020, Op::kAbs},
                                  Example{0x5ac01c20, Op::kPopcount},
                                  Example{0x9ac26020, Op::kMaxSigned},
                                  Example{0x9ac26420, Op::kMaxUnsigned},
                                  Example{0x9ac26820, Op::kMinSigned},
                                  Example{0x9ac26c20, Op::kMinUnsigned},
                                  Example{0xdac01820, Op::kCtz}}) {
    for (auto mask : {0u, 0x80000000u}) {
      const auto w = e.word ^ mask;
      CHECK(std::get<native::Failure>(arm64::Decode(w, 0, {})).reason ==
            "requires_cssc");
      const auto decoded =
          std::get<native::Operation>(arm64::Decode(w, 0, {true}));
      CHECK(decoded.op == e.op);
      CHECK(decoded.bits == ((w >> 31) ? 64u : 32u));
    }
  }
  CHECK(std::get<native::Operation>(arm64::Baseline(0x17ffffff, 4))
            .displacement == -4);
  for (const auto& e : std::array{Example{0x5ac01420, Op::kCountLeadingSign},
                                  Example{0xdac01420, Op::kCountLeadingSign},
                                  Example{0x5ac00420, Op::kReverse16},
                                  Example{0xdac00420, Op::kReverse16},
                                  Example{0xdac00820, Op::kReverse32},
                                  Example{0x5ac00820, Op::kRev},
                                  Example{0xdac00c20, Op::kRev}}) {
    auto op = std::get<native::Operation>(arm64::Baseline(e.word, 0));
    CHECK(op.op == e.op && op.left == 1 && op.dst == 0);
    CHECK(op.bits == ((e.word >> 31) ? 64u : 32u));
  }
  CHECK(
      std::holds_alternative<native::Failure>(arm64::Baseline(0x5ac00c20, 0)));
  CHECK(std::get<native::Operation>(arm64::Baseline(0x92401c00, 0)).value ==
        255);
  for (auto word : {0x110003ffu, 0x510003ffu, 0x1100063fu, 0x0b2353ffu}) {
    const auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
    CHECK(op.op == (word == 0x1100063fu ? Op::kSetStack : Op::kAdjustStack));
    CHECK(op.AdjustsStack() && op.TruncatesStack());
  }
  for (auto word : {0x910003ffu, 0x310003ffu}) {
    const auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
    CHECK(!op.TruncatesStack() && op.AdjustsStack() == !op.flags);
  }
  for (auto word : {0x52800000u | (2u << 21), 0xd503233fu, 0x0b008000u,
                    0x1200fc00u, 0xd503245fu, 0xffffffffu, 0x0b2357ffu})
    CHECK(std::holds_alternative<native::Failure>(arm64::Baseline(word, 0)));
  CHECK(
      std::holds_alternative<native::Failure>(arm64::Baseline(0xd503201f, 2)));
}

void TestPhysicalCallInputs() {
  native::Flow flow;
  flow.leaders = 1;
  flow.graph.resize(5);
  flow.graph[0].operation.emplace(Op::kConstant, 64, 0).value = 17;
  flow.graph[1].operation.emplace(Op::kCall, 64);
  flow.graph[2].operation.emplace(Op::kConstant, 64, 0).value = 31;
  flow.graph[3].operation.emplace(Op::kCall, 64);
  flow.graph[4].operation.emplace(Op::kReturn, 64);
  flow.calls = {1, 3};
  const artifact::ReadingCall calls[]{{4, false, {}, artifact::VirtualAddress{256}, 0},
                                      {12, false, {}, artifact::VirtualAddress{512}, 1}};
  const auto producers = [&](std::span<const artifact::ReadingCall> sites) {
    native::ControlLayout layout;
    artifact::RecoveryEvidence evidence;
    native::ReadingOrigins origins{evidence.reading_inputs, evidence.reading_positions, 0, {}};
    layout.reading_calls = sites;
    layout.reading_origins = &origins;
    layout.reading_register = 0;
    layout.points.resize(flow.graph.size());
    layout.scalars = native::PlanScalarJoins(flow, arm64::kRegisters, abi::Aapcs64::scalar,
                                            {}, {}, &layout);
    unsigned seen = 0;
    for (const auto& producer : origins.producers) {
      CHECK(producer.reg == 0 && (producer.site == 1 || producer.site == 3));
      CHECK(producer.definition == producer.site);
      seen |= 1u << producer.site;
    }
    return seen;
  };
  constexpr auto first = 1u << 1, second = 1u << 3;
  CHECK(producers(calls) == (first | second));
  // A lexical projection may encounter the higher physical PC first.
  flow.graph[1].original_word = 3;
  flow.graph[3].original_word = 1;
  CHECK(producers(calls) == (first | second));
  CHECK(producers(std::span(calls).first(1)) == second);
  CHECK(producers(std::span(calls).last(1)) == first);
}

void TestReplyPlacement() {
  std::array<native::Point, 6> graph{};
  graph[0].operation.emplace(Op::kZero, 64, 0, 1);
  graph[0].target = 3;
  graph[1].operation.emplace(Op::kCall, 64);
  graph[2].operation.emplace(Op::kBranch, 64);
  graph[2].target = 4;
  graph[3].operation.emplace(Op::kCall, 64);
  graph[4].operation.emplace(Op::kAdd, 64, 2, 21, 3);
  graph[5].operation.emplace(Op::kSub, 64, 1, 21, 4);
  graph[1].leader = 1;
  graph[3].leader = 2;
  graph[4].leader = 3;
  native::ControlLayout layout;
  artifact::RecoveryEvidence evidence;
  native::ReadingOrigins origins{evidence.reading_inputs, evidence.reading_positions, 0, {}};
  std::array<artifact::ReadingCall, 2> calls{};
  layout.reading_calls = calls;
  layout.reading_origins = &origins;
  layout.points.resize(graph.size());
  auto& plan = layout.scalars;
  plan.bindings.resize(graph.size());
  plan.output_names = 2;
  for (unsigned site : {1, 3}) plan.call_outputs.emplace_back(site, 21, 7).joined_reply = true;
  plan.bindings[4].left = plan.bindings[5].left = 7;
  auto check = [&](bool sink) {
    native::PlanLocalDeclarations(layout, graph, arm64::kRegisters);
    CHECK(origins.join_reads.size() == (sink ? 1u : 0u));
    CHECK(plan.call_outputs.front().deferred_reply == sink);
    if (sink) CHECK(origins.join_reads.front().site == 4 && origins.join_reads.front().reg == 21);
  };
  check(true);
  graph[5].leader = 4;
  check(false);
  graph[5].leader = 0;
  check(true);
  plan.bindings[2].destination = 7;
  check(false);
  plan.bindings[2].destination = 0;
  check(true);
  plan.call_outputs.pop_back();
  check(false);
}

void TestComparisonInputs() {
  std::array<native::Point, 4> graph{};
  native::ControlLayout layout;
  layout.points.resize(graph.size());
  auto& bindings = layout.scalars.bindings;
  bindings.resize(graph.size());
  graph[0].operation.emplace(Op::kAnd, 32, 8, 0, 1);
  bindings[0].initialize = true;
  bindings[0].destination = 1;
  auto& sub = graph[1].operation.emplace(Op::kSub, 32, arm64::kRegisters.zero, 8, 1);
  sub.flags = true;
  bindings[1].left = 1;
  layout.stateful.entry_reads = {0, 2, 0, 0};
  auto& shift = graph[2].operation.emplace(Op::kXor, 64, 8, 1, 2);
  shift.distance = 3;
  auto& select = graph[3].operation.emplace(Op::kSelect, 64, 0, 8, 2);
  const native::StructuredFunction function{graph, layout, graph.size(), artifact::ByteOrder::kLittle};
  auto comparison = [&] { return native::PredicateCursor(function, arm64::kRegisters).Inputs(3).arithmetic_site; };
  for (auto use : {Op::kSelect, Op::kSelectIncrement, Op::kSelectInvert,
                   Op::kSelectNegate, Op::kCompareAdd, Op::kCompareSub, Op::kAddCarry,
                   Op::kSubCarry, Op::kConditional}) {
    select.op = use;
    CHECK(comparison() == 2);
  }
  {
    const std::array<artifact::ReadingCall, 1> calls{};
    layout.reading_calls = calls;
    layout.scalars.call_outputs.emplace_back(0, 8, 5).joined_reply = true;
    bindings[1].left = 5;
    CHECK(comparison() == 2);
    bindings[2].destination = 5;
    CHECK(!comparison());
    bindings[2].destination = 0;
    layout.points[3].transfer = native::Transfer::kRepeat;
    layout.local_declarations.push_back({1, 5});
    CHECK(!comparison());
    layout.local_declarations.front() = {0, 5};
    CHECK(comparison() == 2);
    layout.local_declarations.clear();
    layout.points[3].transfer = native::Transfer::kOriginal;
    layout.scalars.call_outputs.clear();
    layout.reading_calls = {};
    bindings[1].left = 1;
  }
  layout.stateful.references = 2;
  CHECK(!comparison());
  layout.stateful.references = 0;
  bindings[0].initialize = false;
  CHECK(comparison() == 2);
  bindings[1].destination = 1;
  CHECK(!comparison());
  bindings[1].destination = 0;
  bindings[2].destination = 1;
  CHECK(!comparison());
  shift.op = Op::kSelect;
  shift.distance = 0;
  auto cached = [&] {
    native::PredicateCursor cursor(function, arm64::kRegisters);
    CHECK(cursor.Inputs(2).arithmetic_site == 2);
    CHECK(cursor.Inputs(3).arithmetic_site == comparison());
  };
  cached();
  CHECK(!comparison());
  bindings[2].destination = 3;
  cached();
  CHECK(comparison() == 2);
  layout.points[3].transfer = native::Transfer::kRepeat;
  layout.local_declarations = {{1, 1}};
  CHECK(!comparison());
  bindings[0].declared_in_body = true;
  CHECK(comparison() == 2);
  bindings[0].declared_in_body = false;
  layout.local_declarations = {{0, 1}};
  CHECK(comparison() == 2);
  layout.local_declarations.clear();
  layout.points[3].transfer = native::Transfer::kOriginal;
  bindings[2].destination = 0;
  shift.op = Op::kXor;
  shift.distance = 3;
  bindings[0].initialize = true;
  sub.distance = 1;
  CHECK(comparison() == 2);
  layout.open_call_base = 0;
  CHECK(!comparison());
  layout.open_call_base.reset();
  sub.immediate = true;
  CHECK(!comparison());
  sub.immediate = false;
  sub.distance = sub.bits;
  CHECK(!comparison());
  sub.distance = 0;
  shift.flags = true;
  CHECK(!comparison());
  shift.flags = false;
  layout.points[3].transfer = native::Transfer::kRepeat;
  CHECK(!comparison());
  layout.points[3].transfer = native::Transfer::kGuard;
  CHECK(comparison() == 2);
  graph[3].leader = 1;
  CHECK(!comparison());
}

void TestReadingComparison() {
  std::array<native::Point, 3> graph{};
  auto& cmp = graph[0].operation.emplace(Op::kSub, 64, arm64::kRegisters.zero, 8, 1);
  cmp.flags = true;
  auto& reader = graph[1].operation.emplace(Op::kSelect, 32, 9, 4, 5);
  graph[2].operation.emplace(Op::kConditional, 64);
  native::ControlLayout layout;
  const std::array<artifact::ReadingCall, 1> calls{{{16, false, 3}}};
  layout.reading_calls = calls;
  const native::StructuredFunction function{graph, layout, graph.size(), artifact::ByteOrder::kLittle};
  auto check = [&](bool first, bool second) {
    native::PredicateCursor cursor(function, arm64::kRegisters);
    CHECK(bool(cursor.Inputs(1).arithmetic_site) == first);
    const auto warm = cursor.Inputs(2);
    const auto cold = native::PredicateCursor(function, arm64::kRegisters).Inputs(2);
    CHECK(bool(warm.arithmetic_site) == second && warm.arithmetic_site == cold.arithmetic_site);
    if (second) CHECK(warm.state_inputs == 258 && warm.state_inputs == cold.state_inputs);
  };
  check(true, true);
  // The producer's destination can be live. Replaying the old inputs
  // still requires both physical words to survive, even on cache hits.
  for (auto op : {Op::kAnd, Op::kAndNot}) {
    cmp.op = op;
    cmp.dst = 7;
    check(true, true);
    reader.dst = 1;
    check(true, false);
    reader.dst = 9;
    cmp.dst = 8;
    check(false, false);
  }
  cmp.op = Op::kSub;
  cmp.dst = arm64::kRegisters.zero;
  // Unprojected executable bodies use the same surviving register reads.
  layout.reading_calls = {};
  check(true, true);
  layout.scalars.interface_facts.result_bits = 32;
  check(false, false);
  layout.scalars.interface_facts.result_bits = 0;
  layout.load_result = 0;
  check(false, false);
  layout.load_result.reset();
  layout.stateful.references = 1u << 8;
  check(false, false);
  layout.stateful.references = 0;
  reader.dst = 8;
  check(true, false);
  reader.dst = 9;
  layout.reading_calls = calls;
  reader.dst = 8;  // W8 destroys the X8 input even though the flags survive.
  check(true, false);
  reader.dst = 1;
  check(true, false);
  reader.dst = 9;
  layout.open_call_base = 0;
  check(false, false);
  layout.open_call_base.reset();
  graph[2].leader = 1;
  check(true, false);
  graph[2].leader = 0;
  reader.op = Op::kCall;
  check(false, false);
  reader.op = Op::kConstant;
  check(false, true);
  reader.dst = 1;
  check(false, false);
  reader.op = Op::kStore;
  reader.memory.bits = 32;
  reader.memory.pair = true;
  reader.memory.second = 8;
  reader.left = 4;
  check(false, true);  // STP reads W1 and W8, but writes neither.
  reader.memory.mode = native::AddressMode::kPostIndex;
  reader.left = 8;
  check(false, false);
  reader.left = 4;
  reader.op = Op::kLoad;
  reader.dst = 9;
  check(false, false);  // The second destination W8 invalidates X8.
  reader.memory.second = 10;
  check(false, true);
  reader.memory.mode = native::AddressMode::kPreIndex;
  reader.left = 1;
  check(false, false);
  reader.memory = {};
  reader.op = Op::kNop;
  cmp.dst = 8;
  auto zero = [&] { return native::PredicateCursor(function, arm64::kRegisters).Inputs(2).result_site; };
  CHECK(zero() == 1);
  graph[2].operation->condition = 2;
  CHECK(!zero());
  graph[2].operation->condition = 4;
  CHECK(zero() == 1);
  reader.op = Op::kConstant;
  reader.bits = 32;
  reader.dst = 8;
  CHECK(!zero());
  graph[2].operation->condition = 1;
  reader.op = Op::kXor;
  reader.dst = 8;
  CHECK(!zero());
}

void TestSharedComparison() {
  std::array<native::Point, 7> graph{};
  native::ControlLayout layout;
  layout.points.resize(graph.size());
  auto& bindings = layout.scalars.bindings;
  bindings.resize(graph.size());
  graph[0].operation.emplace(Op::kAnd, 32, 8, 0, 1);
  bindings[0].initialize = true;
  bindings[0].destination = 1;
  auto& cmp = graph[1].operation.emplace(Op::kSub, 32, arm64::kRegisters.zero, 8);
  cmp.flags = cmp.immediate = true;
  cmp.value = 17;
  bindings[1].left = 1;
  graph[2].operation.emplace(Op::kSelect, 64, 8, 1, 2);
  auto& middle = graph[3].operation.emplace(Op::kAdd, 64, 1, 1, 2);
  graph[4].operation.emplace(Op::kSelectNegate, 64, 8, 1, 2);
  graph[5].operation.emplace(Op::kSelectInvert, 64, 1, 8, 2);
  graph[6].operation.emplace(Op::kConditional, 64);
  const native::StructuredFunction function{graph, layout, graph.size(), artifact::ByteOrder::kLittle};
  auto check = [&](unsigned expected) {
    native::PredicateCursor cursor(function, arm64::kRegisters);
    CHECK(cursor.Inputs(2).arithmetic_site == 2);
    for (const auto site : {4u, 5u, 6u, 4u, 6u}) {
      const auto warm = cursor.Inputs(site);
      const auto cold = native::PredicateCursor(function, arm64::kRegisters).Inputs(site);
      CHECK(warm.arithmetic_site == expected && warm.arithmetic_site == cold.arithmetic_site);
    }
  };
  check(2);
  for (auto reader : {Op::kAddCarry, Op::kSubCarry}) {
    graph[2].operation->op = reader;
    check(2);
    graph[2].operation->flags = true;
    check(0);
    graph[2].operation->flags = false;
  }
  graph[2].operation->op = Op::kSelect;
  graph[3].leader = 1;
  check(0);
  graph[3].leader = 0;
  middle.flags = true;
  check(0);
  middle.flags = false;
  middle.op = Op::kCall;
  check(0);
  middle.op = Op::kAdd;
  layout.points[6].transfer = native::Transfer::kRepeat;
  native::PredicateCursor latch(function, arm64::kRegisters);
  CHECK(latch.Inputs(5).arithmetic_site == 2);
  CHECK(!latch.Inputs(6).arithmetic_site);
}

void TestSharedFlagResult() {
  std::array<native::Point, 4> graph{};
  native::ControlLayout layout;
  layout.points.resize(graph.size());
  auto& writer = graph[0].operation.emplace(Op::kAdd, 64, 8, 8, 1);
  writer.flags = true;
  auto& first = graph[1].operation.emplace(Op::kSelect, 32, 9, 1, 2);
  first.condition = 10;  // GE needs V as well as N.
  graph[2].operation.emplace(Op::kSelectNegate, 64, 10, 1, 2).condition = 4;
  auto& last = graph[3].operation.emplace(Op::kConditional, 64);
  last.condition = 1;
  const native::StructuredFunction function{graph, layout, graph.size(), artifact::ByteOrder::kLittle};
  auto check = [&](bool survives) {
    native::PredicateCursor cursor(function, arm64::kRegisters);
    CHECK(!cursor.Inputs(1).result_site);
    for (auto site : {2u, 3u, 2u}) {
      const auto warm = cursor.Inputs(site);
      const auto cold = native::PredicateCursor(function, arm64::kRegisters).Inputs(site);
      CHECK(warm.result_site == unsigned(survives) && warm.result_site == cold.result_site);
      CHECK(warm.result_name == cold.result_name);
    }
  };
  check(true);
  first.dst = 8;  // W8 destroys the raw X8 result.
  check(false);
  writer.left = 7;
  for (auto dst : {7u, 8u}) {
    first.dst = dst;
    native::PredicateCursor cursor(function, arm64::kRegisters);
    CHECK(cursor.Inputs(1).arithmetic_site == 1);
    const auto warm = cursor.Inputs(2);
    const auto cold = native::PredicateCursor(function, arm64::kRegisters).Inputs(2);
    CHECK(warm.result_site == (dst == 7) && warm.result_site == cold.result_site);
    CHECK(warm.arithmetic_site == (dst == 8) && warm.arithmetic_site == cold.arithmetic_site);
    CHECK(warm.state_inputs == cold.state_inputs);
  }
  writer.left = 8;
  auto& bindings = layout.scalars.bindings;
  bindings.resize(graph.size());
  bindings[0].local = true;
  check(true);
  bindings[0].discard_result = true;
  check(false);
  bindings[0].discard_result = false;
  bindings[0].local = false;
  bindings[0].destination = 1;
  check(true);  // Independent local survives the same register write.
  bindings[1].destination = 1;
  check(false);
  bindings[1].destination = 0;
  first.op = Op::kAddCarry;
  check(true);
  first.flags = true;
  check(false);
}

void TestZeroTestValue() {
  std::array<native::Point, 3> graph{};
  native::ControlLayout layout;
  layout.points.resize(graph.size());
  auto& bindings = layout.scalars.bindings;
  bindings.resize(graph.size());
  auto& result = graph[0].operation.emplace(Op::kSub, 64, 8, 8);
  result.flags = result.immediate = true;
  result.value = 1;
  bindings[0].destination = 1;
  auto& middle = graph[1].operation.emplace(Op::kAdd, 64, 1, 1, 2);
  auto& branch = graph[2].operation.emplace(Op::kConditional, 64);
  const native::StructuredFunction function{graph, layout, graph.size(), artifact::ByteOrder::kLittle};
  auto value = [&] { return native::PredicateCursor(function, arm64::kRegisters).Inputs(2).result_name; };
  for (const auto op : {Op::kAdd, Op::kSub, Op::kAnd, Op::kAndNot}) {
    result.op = op;
    for (const auto bits : {32u, 64u}) {
      result.bits = bits;
      for (unsigned condition = 0; condition < 16; ++condition) {
        branch.condition = condition;
        const bool logical = op == Op::kAnd || op == Op::kAndNot;
        const bool supported = logical ? condition < 14 :
            condition < 2 || condition == 4 || condition == 5;
        CHECK(value() == (supported ? 1u : 0u));
      }
    }
  }
  branch.condition = 1;
  graph[1].leader = 1;
  CHECK(!value());
  graph[1].leader = 0;
  bindings[1].destination = 1;
  CHECK(!value());
  bindings[1].destination = 0;
  middle.flags = true;
  CHECK(!value());
  middle.flags = false;
  middle.op = Op::kCall;
  CHECK(!value());
  middle.op = Op::kAdd;
  result.dst = arm64::kRegisters.zero;
  CHECK(!value());
  result.dst = 8;
  layout.points[2].transfer = native::Transfer::kRepeat;
  bindings[0].initialize = true;
  CHECK(!value());
  bindings[0].initialize = false;
  layout.local_declarations = {{1, 1}};
  CHECK(!value());
  layout.local_declarations = {{1, 2}};
  bindings[0].declared_in_body = true;  // Mutable storage in the preheader.
  CHECK(value() == 1);
  bindings[0].declared_in_body = false;
  CHECK(!value());
  layout.local_declarations = {{0, 1}, {1, 2}};
  CHECK(value() == 1);
}

void TestBranchFlagInputs() {
  native::Flow flow;
  flow.leaders = 3;
  flow.calls = {5};
  auto& p = flow.graph;
  p.resize(7);
  p[0].operation.emplace(Op::kConstant, 64, 4).value = 64;
  p[1].operation.emplace(Op::kConstant, 64, 5).value = 128;
  auto& branch = p[2].operation.emplace(Op::kConditional, 64);
  p[3].leader = 1;
  p[3].operation.emplace(Op::kReturn, 64);
  p[4].leader = 2;
  auto& select = p[4].operation.emplace(Op::kSelect, 64, 3, 4, 5);
  p[5].operation.emplace(Op::kCall, 64, 0, 3).register_target = true;
  p[6].operation.emplace(Op::kReturn, 64);
  auto target = [&] {
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(5, native::RegisterFacts::Purpose::kCallTarget);
  };
  for (unsigned condition = 0; condition < 14; ++condition) {
    branch.condition = condition;
    p[2].target = 4;
    select.condition = condition;
    CHECK(target() == 64);
    select.condition = condition ^ 1;
    CHECK(target() == 128);
  }
  // Both ordinals now reach the same successor. Its outgoing flag
  // definition must join the two contributions, not pick the first.
  p[2].target = 3;
  p[3].operation.emplace(Op::kNop, 64);
  CHECK(!target());
  // A loop can re-enter the select with flags independent of the entry test.
  p[2].target = 4;
  p[3].operation.emplace(Op::kReturn, 64);
  p[5].operation.emplace(Op::kWriteFlags, 64, 31, 2).flags = true;
  p[6].operation.emplace(Op::kZero, 64, 0, 1);
  p[6].target = 4;
  p.resize(9);
  flow.leaders = 4;
  flow.calls = {7};
  p[7].leader = 3;
  p[7].operation.emplace(Op::kCall, 64, 0, 3).register_target = true;
  p[8].operation.emplace(Op::kReturn, 64);
  auto loop = [&] {
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(7, native::RegisterFacts::Purpose::kCallTarget);
  };
  CHECK(!loop());
  p[5].operation.emplace(Op::kNop, 64);
  CHECK(loop() == 128);
}

void TestTranslatedSubtraction() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {5};
  auto& p = flow.graph;
  p.resize(7);
  auto& left = p[0].operation.emplace(Op::kRelativeAddress, 64, 4);
  auto& right = p[1].operation.emplace(Op::kRelativeAddress, 64, 5);
  left.symbolic_pc = right.symbolic_pc = true;
  left.displacement = 64;
  right.displacement = 64;  // PC is four bytes later.
  p[2].operation.emplace(Op::kWriteFlags, 64, 31, 2).flags = true;
  auto& compare = p[3].operation.emplace(Op::kSub, 64, 31, 4, 5);
  compare.flags = true;
  auto& select = p[4].operation.emplace(Op::kSelect, 64, 3, 4, 5);
  p[5].operation.emplace(Op::kCall, 64, 0, 3).register_target = true;
  p[6].operation.emplace(Op::kReturn, 64);
  auto target = [&](unsigned condition) {
    select.condition = condition;
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, false})
        .At(5, native::RegisterFacts::Purpose::kCallTarget);
  };
  for (unsigned width : {32u, 64u}) {
    compare.bits = width;
    CHECK(target(4) == 64 && target(0) == 68);
    CHECK(!target(2) && !target(6) && !target(10));
    compare.distance = 1;
    CHECK(!target(4));
    compare.distance = 0;
    compare.op = Op::kAdd;
    CHECK(!target(4));
    compare.op = Op::kCompareSub;
    compare.condition = 0;
    compare.fallback_flags = 8;
    CHECK(target(4) == 64);
    compare.fallback_flags = 0;
    CHECK(!target(4));
    compare.op = Op::kSubCarry;
    CHECK(target(4) == 64);
    std::swap(compare.left, compare.right);
    right.displacement = 61;  // Difference one, possible borrow makes zero.
    CHECK(!target(0) && target(4) == 65);
    right.displacement = 64;
    std::swap(compare.left, compare.right);
    compare.op = Op::kSub;
  }
}

void TestArithmeticFlagBounds() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {6};
  auto& p = flow.graph;
  p.resize(8);
  p[0].operation.emplace(Op::kConstant, 64, 4).value = 64;
  p[1].operation.emplace(Op::kConstant, 64, 5).value = 128;
  auto& bound = p[2].operation.emplace(Op::kConstant, 64, 6);
  auto& prior = p[3].operation.emplace(Op::kWriteFlags, 64, 31, 2);
  prior.flags = true;
  auto& select = p[5].operation.emplace(Op::kSelect, 64, 3, 4, 5);
  p[6].operation.emplace(Op::kCall, 64, 0, 3).register_target = true;
  p[7].operation.emplace(Op::kReturn, 64);
  auto target = [&](unsigned condition) {
    select.condition = condition;
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(6, native::RegisterFacts::Purpose::kCallTarget);
  };
  for (unsigned bits : {32u, 64u}) {
    const auto sign = std::uint64_t{1} << (bits - 1);
    const auto mask = UINT64_MAX >> (64 - bits);
    auto& op = p[4].operation.emplace(Op::kSub, bits, 31, 1, 6);
    op.flags = true;
    bound.value = ~mask;
    CHECK(target(2) == 64 && target(6) == 128 && !target(0));
    bound.value = 1;
    CHECK(!target(2) && !target(6));
    bound.value = mask;
    CHECK(target(8) == 128 && !target(2));  // Never above UINT_MAX.
    bound.value = sign;
    CHECK(target(10) == 64 && !target(4) && !target(6));
    bound.value = sign + 1;
    CHECK(!target(10));
    bound.value = sign - 1;
    CHECK(target(12) == 128);
    bound.value = sign - 2;
    CHECK(!target(12));
    std::swap(op.left, op.right);
    bound.value = 0;
    CHECK(target(8) == 128 && !target(2));
    std::swap(op.left, op.right);
    op.op = Op::kAdd;
    CHECK(target(2) == 128 && target(6) == 128);
    op.op = Op::kCompareSub;
    op.condition = 0;
    op.fallback_flags = 2;
    CHECK(target(2) == 64);
    op.fallback_flags = 0;
    CHECK(!target(2));
    op.op = Op::kSubCarry;
    CHECK(!target(2));
    prior.left = 6;
    CHECK(!target(2));  // Borrow is possible with carry clear.
    prior.left = 2;
    op.op = Op::kAddCarry;
    CHECK(!target(2));
    prior.left = 6;
    CHECK(target(2) == 128);
    prior.left = 2;
  }
}

void TestLogicalFlagBounds() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {6};
  auto& p = flow.graph;
  p.resize(8);
  p[0].operation.emplace(Op::kConstant, 64, 4).value = 64;
  p[1].operation.emplace(Op::kConstant, 64, 5).value = 128;
  auto& mask = p[2].operation.emplace(Op::kConstant, 64, 6);
  auto& select = p[4].operation.emplace(Op::kSelect, 64, 3, 4, 5);
  p[5].operation.emplace(Op::kReadFlags, 64, 7);
  p[6].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  p[7].operation.emplace(Op::kReturn, 64);
  auto value = [&](unsigned reg, unsigned condition = 0) {
    select.condition = condition;
    p[6].operation->left = reg;
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(6, native::RegisterFacts::Purpose::kCallTarget);
  };
  for (unsigned bits : {32u, 64u}) {
    const auto sign = std::uint64_t{1} << (bits - 1);
    auto& op = p[3].operation.emplace(Op::kAnd, bits, 0, 1, 6);
    op.flags = true;
    mask.value = 0;
    CHECK(value(0) == 0 && value(7) == 0x40000000 && value(3) == 64);
    mask.value = sign - 1;
    CHECK(!value(0) && !value(7) && !value(3));
    CHECK(value(3, 4) == 128);  // MI cannot hold.
    mask.value = sign;
    CHECK(!value(3, 4) && value(3, 12) == 128);  // Zero or negative, never GT.
    op.right = 2;
    CHECK(!value(3, 12) && !value(3, 4) && !value(3));
    CHECK(value(3, 2) == 128 && value(3, 6) == 128);  // C and V clear.
    op.left = 6;
    op.shift = native::Shift::kRight;
    op.distance = 1;
    CHECK(value(0) == 0 && value(7) == 0x40000000);
    op.op = Op::kAndNot;
    CHECK(value(0) == sign && value(7) == 0x80000000 && value(3, 4) == 64);
    mask.value = sign | 1;
    CHECK(!value(0) && value(7) == 0x80000000);
    op.shift = native::Shift::kArithmetic;
    CHECK(!value(7) && !value(3, 4));
    op.shift = native::Shift::kRotate;
    CHECK(!value(7) && !value(3, 4));
  }
}

void TestCancellingRegisterReads() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {4};
  auto& p = flow.graph;
  p.resize(6);
  p[0].operation.emplace(Op::kConstant, 64, 3);
  p[1].operation.emplace(Op::kWriteFlags, 64, 31, 3).flags = true;
  p[3].operation.emplace(Op::kReadFlags, 64, 2);
  p[4].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
  p[5].operation.emplace(Op::kReturn, 64);
  auto value = [&](unsigned reg) {
    p[4].operation->left = reg;
    return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
        .At(4, native::RegisterFacts::Purpose::kCallTarget);
  };
  for (unsigned bits : {32u, 64u}) {
    auto& sub = p[2].operation.emplace(Op::kSub, bits, 0, 1, 1);
    sub.flags = true;
    CHECK(value(0) == 0 && value(2) == 0x60000000);
    sub.right = 4;
    CHECK(!value(0) && !value(2));
    sub.right = 1;
    sub.distance = 1;
    CHECK(!value(0) && !value(2));
    sub.distance = 0;
    sub.right_extension = {16, true};
    CHECK(!value(0) && !value(2));
    sub.left_extension = {16, false};
    CHECK(!value(0) && !value(2));
    sub.left_extension = sub.right_extension;
    CHECK(value(0) == 0 && value(2) == 0x60000000);
    p[2].operation.emplace(Op::kAndNot, bits, 0, 1, 1).flags = true;
    CHECK(value(0) == 0 && value(2) == 0x40000000);
    for (std::uint64_t flags = 0; flags < 16; ++flags) {
      p[0].operation->value = flags << 28;
      p[2].operation.emplace(Op::kSubCarry, bits, 0, 1, 1).flags = true;
      CHECK(value(0) == ((flags & 2) ? 0 : UINT64_MAX >> (64 - bits)));
      CHECK(value(2) == ((flags & 2) ? 0x60000000u : 0x80000000u));
      auto& compare = p[2].operation.emplace(Op::kCompareSub, bits, 31, 1, 1);
      compare.flags = true;
      compare.condition = 0;
      compare.fallback_flags = 9;
      CHECK(value(2) == ((flags & 4) ? 0x60000000u : 0x90000000u));
    }
    p[1].operation->left = 4;
    CHECK(!value(2));
    p[2].operation->fallback_flags = 6;
    CHECK(value(2) == 0x60000000);
    p[2].operation.emplace(Op::kSubCarry, bits, 0, 1, 1).flags = true;
    CHECK(!value(0) && !value(2));
    p[1].operation->left = 3;
  }
}

void TestFlagEncodings() {
  for (unsigned reg = 0; reg < 32; ++reg) {
    const auto read =
        std::get<native::Operation>(arm64::Baseline(0xd53b4200u | reg, 0));
    const auto write =
        std::get<native::Operation>(arm64::Baseline(0xd51b4200u | reg, 0));
    CHECK(read.op == Op::kReadFlags && read.dst == reg && read.bits == 64 &&
          !read.flags);
    CHECK(write.op == Op::kWriteFlags && write.left == reg &&
          write.bits == 64 && write.flags && write.dst == 31);
    for (unsigned adjacent : {0xd53b4220u, 0xd51b4220u})
      CHECK(std::holds_alternative<native::Failure>(
          arm64::Baseline(adjacent | reg, 0)));
  }
  for (unsigned width : {0u, 0x80000000u}) {
    for (unsigned sub : {0u, 0x40000000u}) {
      for (unsigned flags : {0u, 0x20000000u}) {
        auto word = width | sub | flags | 0x1a1f03ffu;
        auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
        CHECK(op.op == (sub ? Op::kSubCarry : Op::kAddCarry));
        CHECK(op.flags == bool(flags) && op.dst == 31 && op.left == 31 &&
              op.right == 31 && op.bits == (width ? 64u : 32u));
      }
      for (unsigned immediate : {0u, 0x800u}) {
        for (unsigned cond = 0; cond < 16; ++cond) {
          for (unsigned fallback = 0; fallback < 16; ++fallback) {
            auto word =
                width | sub | 0x3a5f03e0u | immediate | (cond << 12) | fallback;
            auto op = std::get<native::Operation>(arm64::Baseline(word, 0));
            CHECK(op.flags && op.dst == 31 && op.left == 31);
            if (cond >= 14) {
              CHECK(op.op == (sub ? Op::kSub : Op::kAdd));
              CHECK(!op.condition && !op.fallback_flags);
            } else {
              CHECK(op.op == (sub ? Op::kCompareSub : Op::kCompareAdd));
              CHECK(op.condition == cond && op.fallback_flags == fallback);
            }
            CHECK(op.immediate == bool(immediate) &&
                  (immediate ? op.value : op.right) == 31);
            for (auto reserved : {0x10u, 0x400u})
              CHECK(std::holds_alternative<native::Failure>(
                  arm64::Baseline(word | reserved, 0)));
          }
        }
      }
    }
  }
}

// Instrument the policy boundary, not the production solver. A backedge
// revisits both calls after LR is clobbered, before either cleanup is solved.
struct CountingCleanupPolicy : abi::Aapcs64 {
  inline static unsigned frame_checks = 0, solves = 0;
  static bool VerifyUnwind(const State& state,
                           const native::RegisterRoles& roles,
                           const artifact::FrameRow& row,
                           std::optional<std::uint64_t> frame_origin) {
    ++frame_checks;
    return Aapcs64::VerifyUnwind(state, roles, row, frame_origin);
  }
  static bool VerifyCleanup(State state, const native::RegisterRoles& roles,
                            const native::CleanupPath& path,
                            artifact::ByteOrder order,
                            std::optional<std::uint64_t> frame_origin) {
    ++solves;
    return Aapcs64::VerifyCleanup(std::move(state), roles, path, order,
                                  frame_origin);
  }
};

void TestCleanupOwnership() {
  using namespace artifact;
  // Save LR, BL worker twice, CBNZ X0 back to the first BL, restore LR,
  // RET. Two independent landing entries call the same resume binding.
  constexpr std::uint8_t caller[] = {
      0xfe, 0x0f, 0x1f, 0xf8, 7,    0,    0, 0x94, 6,    0,    0,
      0x94, 0xc0, 0xff, 0xff, 0xb5, 0xfe, 7, 0x41, 0xf8, 0xc0, 3,
      0x5f, 0xd6, 6,    0,    0,    0x94, 5, 0,    0,    0x94};
  constexpr std::uint8_t worker[] = {0, 0, 0x40, 0xf9, 0xc0, 3, 0x5f, 0xd6};
  constexpr std::uint8_t resume[] = {0xc0, 3, 0x5f, 0xd6};
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters,
                              arm64::Render};
  enum class Entries { kSame, kSuffix, kIndependent };
  for (auto entries :
       {Entries::kSame, Entries::kSuffix, Entries::kIndependent}) {
    auto code = std::to_array(caller);
    if (entries == Entries::kSuffix) {
      // Branch from 24 to 28 instead of transferring directly to runtime.
      code[24] = 1;
      code[27] = 0x14;
    }
    for (bool valid : {true, false}) {
      Function functions[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, worker, {}},
          {VirtualAddress{48}, Evidence::kDefinedFunction, {}, resume, {}}};
      functions[2].resume_candidate = true;
      functions[0].exceptions =
          std::make_shared<const ExceptionTable>(ExceptionTable{
              {{4, 8, 24}, {8, 12, entries == Entries::kSame ? 24u : 28u}},
              true,
              {{4, 8, 31, 16, {{30, -16}}},
               {8, 12, 31, 16, {{30, valid ? -16 : -8}}},
               {24, 32, 31, 16, {{30, -16}}}}});
      const native::CallIndex index(
          functions, native::AddressModel::kFixed, target,
          native::detail::Solve<CountingCleanupPolicy>);
      for (unsigned pass = 0; pass < 2; ++pass) {
        CountingCleanupPolicy::frame_checks = CountingCleanupPolicy::solves = 0;
        const auto result = index.Recover(0);
        CHECK(CountingCleanupPolicy::frame_checks >= 4);
        if (!valid) {
          const auto* failure = std::get_if<Failure>(&result);
          CHECK(failure && failure->offset == 8 &&
                failure->reason == "unverified_unwind_frame");
          CHECK(CountingCleanupPolicy::solves == 0);
        } else {
          const auto* source = std::get_if<Source>(&result);
          CHECK(source && source->cleanup_calls == 2);
          CHECK(CountingCleanupPolicy::solves ==
                (entries == Entries::kIndependent ? 2u : 1u));
          CHECK(source->instructions == (entries == Entries::kSame ? 7u : 8u));
        }
      }
      if (valid && entries == Entries::kSame) {
        // Only the earlier BLs need cleanup. After restoring LR and SP,
        // a terminal store has no normal continuation in this frame.
        auto tail = code;
        tail[20] = 11;  // B from byte 20 to byte 64.
        tail[21] = tail[22] = 0;
        tail[23] = 0x14;
        constexpr std::uint8_t store[] = {0x61, 0, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
        Function chain[] = {
            {VirtualAddress{0}, Evidence::kDefinedFunction, {}, tail, {}},
            functions[1], functions[2],
            {VirtualAddress{64}, Evidence::kDefinedFunction, {}, store, {}}};
        chain[0].exceptions = functions[0].exceptions;
        const native::CallIndex mixed(chain, native::AddressModel::kFixed, target,
                                      native::detail::Solve<abi::Aapcs64>);
        for (unsigned pass = 0; pass < 2; ++pass) {
          const auto result = mixed.Recover(0);
          const auto* source = std::get_if<Source>(&result);
          CHECK(source && source->cleanup_calls == 2);
          CHECK(source->text.find("function_3(s);") != std::string::npos);
        }
      }
    }
  }
}

void CheckEntryLoad(const std::string& body, unsigned bits, bool natural_array) {
  const auto width = std::to_string(bits);
  const auto load = body.find(".load_le");
  CHECK(load != std::string::npos && load == body.rfind(".load_le"));
  if (natural_array) {
    const auto array = body.find("const abcd::native::GuestArray<" + width + "> array3{address3};");
    const auto index = body.find("array3[");
    CHECK(array < index && index < load && index == body.rfind("array3["));
    CHECK(body.find("].load_le(s)") != std::string::npos);
  } else {
    CHECK(body.find("s.load_le<" + width + ">(") != std::string::npos);
    CHECK(body.find("GuestArray<") == std::string::npos);
  }
}

void TestScalarReaderChains() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto code = [](std::initializer_list<std::uint32_t> words) {
    std::vector<std::uint8_t> bytes;
    for (auto word : words)
      for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(word >> shift));
    return bytes;
  };
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto load = 0xf9400060u;  // LDR X0,[X3]
  constexpr auto add = 0x11000400u;   // ADD W0,W0,#1
  constexpr auto sub = 0xd1000400u;   // SUB X0,X0,#1
  const auto narrow = code({load, add, ret});
  const auto wide = code({0xb9400060u, sub, ret});  // LDR W0,[X3]
  const auto repeated = code({load, add, sub, 0xca000000u, ret});  // EOR X0,X0,X0
  const auto indexed = code({0xb860d860u, sub, ret});  // LDR W0,[X3,W0,SXTW #2]
  auto check = [&](const Source& source, unsigned transfer, unsigned result, bool index) {
    CHECK(source.load_result == 0 && source.load_bits == result);
    CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
    CHECK(source.addresses.reads == 8 && !source.addresses.writes);
    const auto& params = source.memory_parameters;
    CHECK(params.base == 3 && params.index_width == (index ? 32 : 0));
    if (index) {
      CHECK(params.index == 0 && params.signed_index);
      CHECK(source.text.find("index0") != std::string::npos);
    }
    const auto& body = source.text;
    CheckEntryLoad(body, transfer, index);
    CHECK(body.find("address3") != std::string::npos && body.find("s.x0") == std::string::npos);
    CHECK(body.find("return ") != std::string::npos);
  };
  auto recover = [&](Bytes bytes) {
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  // Even a cancelled result must execute the original faulting load.
  const auto cancelled = recover(repeated);
  check(cancelled, 64, 64, false);
  CHECK(cancelled.text.find("s.load_le<64>") < cancelled.text.find("return 0ull;"));
  CHECK(cancelled.text.find("const u64 value") == std::string::npos);
  check(recover(code({load, 0x9b000000u, ret})), 64, 64, false);  // MADD X0,X0,X0,X0
  const auto doubled = recover(code({load, 0x8b000000u, ret}));  // ADD X0,X0,X0
  check(doubled, 64, 64, false);
  const auto alias = recover(code({0xf9400000u, add, ret}));  // LDR X0,[X0]
  CHECK(alias.load_result == 0 && alias.load_bits == 32 && alias.memory_parameters.base == 0);
  CHECK(alias.text.find("address0") != std::string::npos && alias.text.find("s.x0") == std::string::npos);

  // Save LR; BL wrapper; ADD X2,X0,X1; restore LR; RET.
  const auto caller = code({0xf81f0ffeu, 0x94000005u, 0x8b010002u, 0xf84107feu, ret});
  const auto tail = code({0x14000004u});
  auto chain = [&](Bytes bytes, unsigned transfer, unsigned result, bool index) {
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, caller, {}},
        {VirtualAddress{24}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{40}, Evidence::kDefinedFunction, {}, bytes, {}}};
    const std::string type = result == 32 ? "u32" : "u64";
    const std::string args = index ? "s, s.x3, std::int32_t(s.x0)" : "s, s.x3";
    for (bool warm : {false, true}) {
      const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      auto at = [&](unsigned site) { return std::get<Source>(calls.Recover(site)); };
      if (warm) check(at(2), transfer, result, index);
      const auto body = at(0).text;
      const auto invocation = body.find(" = read_1(" + args + ");");
      CHECK(invocation != std::string::npos && body.find(type + " read_1(") < invocation);
      const auto commit = body.find("s.x0 = ", invocation);
      CHECK(commit < body.find("s.x2 = ") && body.find("s.x2 = ") != std::string::npos);
      const auto wrapper = at(1);
      CHECK(wrapper.load_result == 0 && wrapper.load_bits == result);
      CHECK(wrapper.forwarded_addresses.reads == 8 && !wrapper.addresses.Registers());
      CHECK(wrapper.text.find(index ? "return read_2(s, address3, index0);"
                                    : "return read_2(s, address3);") != std::string::npos);
      auto leaf = at(2);
      check(leaf, transfer, result, index);
      CHECK(leaf.text.find(result == 32 ? " + " : " - ") != std::string::npos);
      arm64::DefineFunction(leaf, 2);
      CHECK(leaf.text.find(type + " read_2(") != std::string::npos);
      CHECK(leaf.text.find("s.x0 = read_2(" + args + ");") != std::string::npos);
      CHECK(at(0).text == body);
    }
  };
  chain(narrow, 64, 32, false);
  chain(wide, 32, 64, false);
  chain(indexed, 32, 64, true);

  auto scalar_chain = [&](Bytes bytes, unsigned result, unsigned inputs, unsigned wide_mask,
                          std::string parameters, std::string forwarded, std::string actual) {
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, caller, {}},
        {VirtualAddress{24}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{40}, Evidence::kDefinedFunction, {}, bytes, {}}};
    const std::string type = result == 32 ? "u32" : "u64";
    const bool indexed_input = inputs & (1u << 4);
    auto signature = [&](Source source, unsigned id) {
      CHECK(source.load_result == 0 && source.load_bits == result);
      CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
      const auto& params = source.memory_parameters;
      CHECK(params.base == 3 && params.scalar_inputs == inputs && params.wide_inputs == wide_mask);
      CHECK(params.index_width == (indexed_input ? 32 : 0));
      if (indexed_input) CHECK(params.index == 4 && params.signed_index);
      const auto name = "read_" + std::to_string(id);
      arm64::DefineFunction(source, id);
      CHECK(source.text.find(type + " " + name + "(RegisterState& s, const u64 address3" +
                             parameters + ")") != std::string::npos);
      CHECK(source.text.find("s.x0 = " + name + "(s, s.x3" + actual + ");") != std::string::npos);
    };
    for (bool warm : {false, true}) {
      const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      auto at = [&](unsigned site) { return std::get<Source>(calls.Recover(site)); };
      if (warm) {
        signature(at(2), 2);
        signature(at(1), 1);
      }
      const auto body = at(0).text;
      const auto invoke = body.find(" = read_1(s, s.x3" + actual + ");");
      CHECK(invoke != std::string::npos && body.find(type + " read_1(") < invoke);
      CHECK(body.find("s.x2 = ") != std::string::npos &&
            body.find("s.x0 = ", invoke) < body.find("s.x2 = "));
      const auto wrapper = at(1);
      CHECK(wrapper.forwarded_addresses.reads == 8 && !wrapper.addresses.Registers());
      CHECK(wrapper.text.find("return read_2(s, address3" + forwarded + ");") != std::string::npos);
      signature(wrapper, 1);
      const auto leaf = at(2);
      signature(leaf, 2);
      CHECK(leaf.addresses.reads == 8 && !leaf.addresses.writes);
      const auto& text = leaf.text;
      CheckEntryLoad(text, 64, indexed_input);
      CHECK(text.find("s.x") == std::string::npos && text.find("return ") != std::string::npos);
      CHECK(text.find("input3") == std::string::npos && text.find("input4") == std::string::npos);
      if (inputs & 2) CHECK(text.find("input1") != std::string::npos);
      if (inputs & 4) CHECK(text.find("input2") != std::string::npos);
      if (inputs & 8) CHECK(text.find("address3") != text.rfind("address3"));
      if (indexed_input) {
        CHECK(text.find("index4") != text.rfind("index4"));
        CHECK(text.find("int(index4)") != std::string::npos ||
              text.find("std::int32_t(index4)") != std::string::npos);
        if (result == 32) CHECK(text.find("u32(index4)") != std::string::npos);
      }
      CHECK(at(0).text == body);
    }
  };
  // CRC32X produces W0 but consumes all of X1. The helper must not
  // truncate the second operand to the result width at its call boundary.
  {
    auto crc_target = target;
    crc_target.decode = *arm64::SelectDecoder("arm64+crc");
    const auto bytes = code({load, 0x9ac14c00u, ret});  // CRC32X W0,W0,X1
    auto source = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, crc_target));
    CHECK(source.load_result == 0 && source.load_bits == 32);
    CHECK(source.memory_parameters.scalar_inputs == 2 && source.memory_parameters.wide_inputs == 2);
    arm64::DefineFunction(source, 1);
    CHECK(source.text.find("const u64 input1)") != std::string::npos);
    CHECK(source.text.find("crc32_update<64>(u32(value1), input1)") != std::string::npos);
  }
  constexpr auto add_x1 = 0x8b010000u;  // ADD X0,X0,X1
  constexpr auto madd_x2 = 0x9b000800u;  // MADD X0,X0,X0,X2
  scalar_chain(code({load, add_x1, ret}), 64, 2, 2, ", const u64 input1", ", input1", ", s.x1");
  scalar_chain(code({load, madd_x2, ret}), 64, 4, 4, ", const u64 input2", ", input2", ", s.x2");
  // X2 is consumed first, but the W1 parameter precedes it in the signature.
  scalar_chain(code({load, madd_x2, 0x0b010000u, ret}), 32, 6, 4,
               ", const u32 input1, const u64 input2", ", input1, input2", ", u32(s.x1), s.x2");
  scalar_chain(code({load, 0x8b030000u, ret}), 64, 8, 8, "", "", "");  // ADD X0,X0,X3
  constexpr auto signed_load = 0xf864d860u;  // LDR X0,[X3,W4,SXTW #3]
  scalar_chain(code({signed_load, 0x8b040000u, ret}), 64, 16, 16,
               ", const u64 index4", ", index4", ", s.x4");
  scalar_chain(code({signed_load, 0x0b040000u, ret}), 32, 16, 0,
               ", const std::int32_t index4", ", index4", ", std::int32_t(s.x4)");

  for (auto extra : {0x31000400u,  // ADDS W0,W0,#1
                     0x91000401u,  // ADD X1,X0,#1
                     0x8b080000u,  // ADD X0,X0,X8
                     0x9a000000u,  // ADC X0,X0,X0 consumes carry.
                     0x9b002000u,  // MADD X0,X0,X0,X8
                     0x910023e0u,  // ADD X0,SP,#8
                     0xf9400060u,  // LDR X0,[X3]
                     0xf9000060u})  // STR X0,[X3]
    CHECK(!recover(code({load, extra, ret})).load_result);

  native::Flow flow;
  CHECK(!native::DecodeFlow(narrow, target.decode, flow));
  native::detail::CallEffects effects;
  effects.cleanup = std::make_unique<native::CleanupPlan>();
  const auto cleanup = native::detail::Solve<abi::Aapcs64>(flow, target, effects);
  CHECK(!std::get<Source>(cleanup).load_result);
}

std::vector<std::uint8_t> MemoryCode(std::initializer_list<std::uint32_t> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint8_t>(word >> shift));
  return bytes;
}

std::string CompactMemoryText(std::string text) {
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  return text;
}

void TestClosedExitContract() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto check = [&](std::initializer_list<std::uint32_t> words, bool only_faults) {
    const auto code = MemoryCode(words);
    const Function functions[]{
        {VirtualAddress{0x1000}, Evidence::kDefinedFunction, "entry", code, {}}};
    const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    for (int repeat = 0; repeat < 2; ++repeat) {
      RecoveryEvidence evidence;
      const auto result = index.Recover(0, nullptr, 0, {}, &evidence);
      CHECK(std::holds_alternative<Source>(result));
      const auto& summary = evidence.summary;
      CHECK(summary.decoded && summary.machine_fault_possible);
      const auto facts = summary.entry_guarantees;
      CHECK(facts.no_normal_return == only_faults);
      if (only_faults) CHECK(!facts.terminates && !facts.no_fault && !facts.return_convention);
    }
  };
  constexpr auto trap = 0xd4200000u, udf = 0u, ret = 0xd65f03c0u;
  constexpr auto choose = 0xb4000040u;  // CBZ X0, .+8
  check({trap, ret}, true);             // Unreachable RET.
  check({choose, udf, trap}, true);
  check({choose, trap, ret}, false);
  check({choose, ret, trap}, false);
  check({0xb5000000u, trap}, true);    // CBNZ X0, . may diverge.
  check({0xf9400001u, ret}, false);    // A load may fault or succeed.

  // A normal reply from the inner call only reaches the local trap.
  // Neither a bypass nor an unclosed recursive assumption may borrow it.
  const auto outer = MemoryCode({0x94000040u, 0xd63f0100u, ret});
  const auto middle = MemoryCode({0x94000040u, trap});
  const auto returning = MemoryCode({ret});
  const auto tail_escape = MemoryCode({choose, 0x17ffffbfu, 0x97ffffbeu, trap});
  const auto return_escape = MemoryCode({choose, ret, 0x97ffff7eu, trap});
  const auto recursive = MemoryCode({0x94000000u, trap});
  const auto dirty_return = MemoryCode({choose, trap, 0x97fffefeu, ret});
  const auto dirty_tail = MemoryCode({choose, trap, 0x97fffebeu, 0x17fffebdu});
  const auto after_load = MemoryCode({0x94000040u, trap});
  const auto loading = MemoryCode({0xf9400001u, ret});
  const auto dirty_join = MemoryCode({0xb4000080u, 0xb4000041u, 0x97fffdfeu, ret, trap});
  const Function nested[]{
      {VirtualAddress{0x4000}, Evidence::kDefinedFunction, "outer", outer, {}},
      {VirtualAddress{0x4100}, Evidence::kDefinedFunction, "middle", middle, {}},
      {VirtualAddress{0x4200}, Evidence::kDefinedFunction, "returning", returning, {}},
      {VirtualAddress{0x4300}, Evidence::kDefinedFunction, "tail_escape", tail_escape, {}},
      {VirtualAddress{0x4400}, Evidence::kDefinedFunction, "return_escape", return_escape, {}},
      {VirtualAddress{0x4500}, Evidence::kDefinedFunction, "recursive", recursive, {}},
      {VirtualAddress{0x4600}, Evidence::kDefinedFunction, "dirty_return", dirty_return, {}},
      {VirtualAddress{0x4700}, Evidence::kDefinedFunction, "dirty_tail", dirty_tail, {}},
      {VirtualAddress{0x4800}, Evidence::kDefinedFunction, "after_load", after_load, {}},
      {VirtualAddress{0x4900}, Evidence::kDefinedFunction, "loading", loading, {}},
      {VirtualAddress{0x4a00}, Evidence::kDefinedFunction, "dirty_join", dirty_join, {}}};
  for (bool warm : {false, true}) {
    const native::CallIndex calls(nested, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    if (warm) {
      CHECK(std::holds_alternative<Source>(calls.Recover(1)));
      CHECK(std::holds_alternative<Source>(calls.Recover(9)));
    }
    RecoveryEvidence memory;
    CHECK(std::holds_alternative<Source>(calls.Recover(8, nullptr, 0, {}, &memory)));
    const auto& effects = memory.summary.entry_guarantees;
    CHECK(effects.no_normal_return && !effects.no_memory_read && effects.no_memory_write);
    for (auto id : {0u, 1u, 3u, 4u, 5u, 6u, 7u, 10u, 0u}) {
      RecoveryEvidence report;
      const auto body = calls.Recover(id, nullptr, 0, {}, &report);
      const auto& facts = report.summary.entry_guarantees;
      CHECK(facts.no_normal_return == (id < 2));
      if (id >= 5) {
        CHECK(std::holds_alternative<Failure>(body));
        if (id > 5) CHECK(std::get<Failure>(body).reason == "unrestored_register");
        continue;
      }
      CHECK(std::holds_alternative<Source>(body));
      if (id < 2) {
        CHECK(!facts.terminates && !facts.return_convention && !facts.no_fault);
        CHECK(!report.summary.has_return_site && report.summary.calls.size() == 1);
        CHECK(report.summary.calls.front().function == id + 1);
      } else {
        CHECK(facts.return_convention && report.summary.has_return_site == (id == 4));
      }
    }
  }

  // Closed calls and local faults end the same preservation obligation.
  // A bypass to RET or a tail still observes every incoming dirty bit.
  constexpr auto write19 = 0xaa0003f3u;  // MOV X19, X0
  const auto sequence = MemoryCode({0x94000040u, 0x9400007fu, 0xd63f0100u, ret});
  const auto halt = MemoryCode({udf});
  const auto merged = MemoryCode({0xb4000080u, 0xb4000041u, write19, ret, trap});
  const auto tail_write = MemoryCode({choose, trap, write19, 0x17ffff3du});
  const auto platform_write = MemoryCode({0xaa0003f2u, trap});
  const auto separate = MemoryCode({choose, ret, write19, trap});
  const auto dirty_bypass = MemoryCode({write19, choose, 0x97fffebeu, ret});
  const Function exits[]{
      {VirtualAddress{0x5000}, Evidence::kDefinedFunction, "sequence", sequence, {}},
      {VirtualAddress{0x5100}, Evidence::kDefinedFunction, "returns", returning, {}},
      {VirtualAddress{0x5200}, Evidence::kDefinedFunction, "halt", halt, {}},
      {VirtualAddress{0x5300}, Evidence::kDefinedFunction, "merged", merged, {}},
      {VirtualAddress{0x5400}, Evidence::kDefinedFunction, "tail_write", tail_write, {}},
      {VirtualAddress{0x5500}, Evidence::kDefinedFunction, "platform", platform_write, {}},
      {VirtualAddress{0x5600}, Evidence::kDefinedFunction, "separate", separate, {}},
      {VirtualAddress{0x5700}, Evidence::kDefinedFunction, "dirty_bypass", dirty_bypass, {}}};
  for (bool warm : {false, true}) {
    const native::CallIndex calls(exits, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    if (warm) {
      CHECK(std::holds_alternative<Source>(calls.Recover(2)));
      CHECK(std::holds_alternative<Source>(calls.Recover(1)));
    }
    for (auto id : {0u, 3u, 4u, 5u, 6u, 7u, 0u}) {
      RecoveryEvidence report;
      const auto body = calls.Recover(id, nullptr, 0, {}, &report);
      const auto& summary = report.summary;
      CHECK(summary.entry_guarantees.no_normal_return == (id == 0));
      if (id == 0 || id == 6) {
        CHECK(std::holds_alternative<Source>(body));
        CHECK(summary.has_return_site == (id == 6));
        if (!id) {
          CHECK(summary.calls.size() == 2);
          CHECK(summary.calls[0].function == 1 && summary.calls[1].function == 2);
        }
      } else {
        CHECK(std::holds_alternative<Failure>(body));
        CHECK(std::get<Failure>(body).reason ==
              (id == 5 ? "platform_register_modified" : "unrestored_register"));
        if (id == 7) CHECK(summary.has_return_site && summary.calls.size() == 1);
      }
    }
  }

  // A faulting path can write below its entry SP, through an alias,
  // or into its caller's frame. Only the first preserves that frame.
  const auto forward = MemoryCode({0x14000040u});
  const auto conditional = MemoryCode({choose, 0x9400003fu, ret});
  const auto nested_stop = MemoryCode({0x94000040u, ret});
  constexpr auto spill = 0xf81f0ffeu;  // STR X30, [SP, #-16]!
  for (const auto store : {spill, 0xf9000020u, 0xf90003e0u}) {
    const auto ending = MemoryCode({store, udf});
    const Function chain[]{
        {VirtualAddress{0x6000}, Evidence::kDefinedFunction, "forward", forward, {}},
        {VirtualAddress{0x6100}, Evidence::kDefinedFunction, "conditional", conditional, {}},
        {VirtualAddress{0x6200}, Evidence::kDefinedFunction, "nested_stop", nested_stop, {}},
        {VirtualAddress{0x6300}, Evidence::kDefinedFunction, "ending", ending, {}}};
    for (bool warm : {false, true}) {
      const native::CallIndex calls(chain, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      if (warm) CHECK(std::holds_alternative<Source>(calls.Recover(3)));
      for (auto id : {0u, 3u, 2u, 1u, 0u}) {
        RecoveryEvidence report;
        const auto body = calls.Recover(id, nullptr, 0, {}, &report);
        const auto& facts = report.summary.entry_guarantees;
        CHECK(std::holds_alternative<Source>(body) == (id != 0 || store == spill));
        CHECK(facts.preserves_caller_frame == (store == spill));
        CHECK(facts.return_convention == (id < 2 && store == spill));
        CHECK(facts.no_normal_return == (id >= 2));
        CHECK(!facts.no_memory_write && !facts.no_fault && !facts.terminates);
      }
    }
  }

  // Binding is not completion. The same external or interposable site
  // must block strict recovery if an independent path can still reach it.
  const auto check_binding = [&](std::initializer_list<std::uint32_t> words,
                                 std::string_view refusal, std::size_t offset, std::uint64_t bias = 0,
                                 std::optional<std::size_t> first_hop = {}) {
    const auto caller = MemoryCode(words);
    const auto fault = MemoryCode({trap});
    const auto normal = MemoryCode({ret});
    Function entries[]{
        {VirtualAddress{bias + 0x3000}, Evidence::kDefinedFunction, "stop", fault, {}},
        {VirtualAddress{bias + 0x3100}, Evidence::kDefinedFunction, "replaceable", fault, {}},
        {VirtualAddress{bias + 0x3200}, Evidence::kDefinedFunction, "caller", caller, {}},
        {VirtualAddress{bias + 0x3300}, Evidence::kDefinedFunction, "normal", normal, {}}};
    entries[1].preemptible = true;
    const native::CallIndex calls(entries, native::AddressModel::kFixed, target,
                                   native::detail::Solve<abi::Aapcs64>);
    for (int repeat = 0; repeat < 2; ++repeat) {
      RecoveryEvidence report;
      const auto body = calls.Recover(2, nullptr, 0, {}, &report);
      const auto& summary = report.summary;
      if (refusal == "fallthrough_outside") {
        const auto direct = calls.Recover(2);
        for (const auto* result : {&body, &direct}) {
          CHECK(std::holds_alternative<Failure>(*result));
          CHECK(std::get<Failure>(*result).reason == refusal && std::get<Failure>(*result).offset == offset);
        }
        CHECK(!summary.entry_guarantees.no_normal_return && summary.incomplete_continuation);
        CHECK(report.HasReading() && !report.open_body.empty() && !summary.calls.empty());
        const auto& last = summary.calls.back();
        CHECK(!last.tail && last.offset == offset && last.target_register == 8);
        CHECK(last.address.has_value() == first_hop.has_value());
        CHECK(last.preemptible == (first_hop == 1));
        CHECK(last.function == (last.preemptible ? std::nullopt : first_hop));
        if (first_hop)
          CHECK(last.address->value == std::get<VirtualAddress>(entries[*first_hop].start).value);
        continue;
      }
      if (refusal == "misaligned_target" || refusal == "unproven_register_target" ||
          refusal == "call_address_overflow") {
        const auto direct = calls.Recover(2);
        CHECK(std::holds_alternative<Failure>(direct));
        CHECK(std::get<Failure>(direct).reason == refusal && std::get<Failure>(direct).offset == offset);
      }
      if (refusal.empty()) {
        CHECK(std::holds_alternative<Source>(body));
        CHECK(summary.entry_guarantees.no_normal_return && summary.calls.size() == 1);
        CHECK(summary.calls.front().function == 0 && !summary.has_return_site);
      } else {
        CHECK(std::holds_alternative<Failure>(body));
        CHECK(std::get<Failure>(body).offset == offset && std::get<Failure>(body).reason == refusal);
        CHECK(!summary.entry_guarantees.no_normal_return && !summary.calls.empty());
        const auto& last = summary.calls.back();
        CHECK(last.offset == offset && !last.function);
        CHECK(last.preemptible == (refusal == "preemptible_call_target"));
        if (refusal == "unproven_register_target") {
          CHECK(last.target_register == 8 && report.HasReading() && !report.open_body.empty());
          CHECK(summary.calls.size() == 2 && summary.calls.front().function == 0);
        }
        if (refusal == "call_address_overflow") {
          CHECK(!last.address && !last.section_target && !last.target_register && summary.open_control);
          CHECK(!last.relocation && report.open_body.empty());
        } else if (refusal == "misaligned_target") {
          CHECK(last.target_register == 8 && !last.address && !last.target_input);
          CHECK(summary.has_return_site && summary.calls.size() == 2);
        } else if (offset == 12 && refusal != "unproven_register_target") {
          CHECK(summary.calls.size() == 3 && summary.calls[1].offset == 8);
          CHECK(!summary.calls[1].function && report.HasReading() && !report.open_body.empty());
        }
      }
    }
  };
  // The last BL is an ordinary call, even when its normal continuation
  // would leave the extent. Only an independent closed proof can remove it.
  check_binding({0x97ffff80u}, {}, 0);
  check_binding({0x97ffff80u, 0x9400003fu}, {}, 0);
  // Closing a callee can make an entire suffix unreachable. The last
  // word can still have an independent predecessor or a back edge.
  for (unsigned length : {1u, 200u, 201u, 402u, 804u}) {
    const auto fault = MemoryCode({trap});
    const auto normal = MemoryCode({ret});
    const auto update = MemoryCode({0x91000400u});  // ADD X0,X0,#1
    for (bool bypass : {false, true}) {
      auto code = bypass ? MemoryCode({choose, 0x97ffff7fu}) : MemoryCode({0x97ffff80u});
      for (unsigned n = 0; n < length; ++n) code.insert(code.end(), update.begin(), update.end());
      for (bool returns : {false, true}) {
        const Function entries[]{
            {VirtualAddress{0x3000}, Evidence::kDefinedFunction, "callee", returns ? normal : fault, {}},
            {VirtualAddress{0x3200}, Evidence::kDefinedFunction, "caller", code, {}}};
        const native::CallIndex calls(entries, native::AddressModel::kFixed, target,
                                      native::detail::Solve<abi::Aapcs64>);
        for (bool observe : {false, true, false, true}) {
          RecoveryEvidence report;
          const auto body = calls.Recover(1, nullptr, 0, {}, observe ? &report : nullptr);
          const bool closed = !bypass && !returns;
          CHECK(std::holds_alternative<Source>(body) == closed);
          if (!closed) {
            const auto& failure = std::get<Failure>(body);
            CHECK(failure.reason == "fallthrough_outside" && failure.offset == code.size() - 4);
          }
          if (!observe) continue;
          CHECK(report.summary.entry_guarantees.no_normal_return == closed);
          CHECK(report.summary.incomplete_continuation == !closed);
          CHECK(report.summary.calls.size() == 1 && report.summary.calls.front().function == 0);
          CHECK(closed || (report.HasReading() && !report.open_body.empty()));
        }
      }
    }
  }
  {
    const auto fault = MemoryCode({trap});
    const auto wrapper = MemoryCode({0x97ffffc0u});
    const auto caller = MemoryCode({0x97ffffc0u, ret});
    const auto normal = MemoryCode({ret});
    const auto branch = MemoryCode({choose, 0x97fffeffu, 0x97ffffbeu});
    const auto cycle = MemoryCode({0x94000000u});
    const Function entries[]{
        {VirtualAddress{0x3000}, Evidence::kDefinedFunction, "stop", fault, {}},
        {VirtualAddress{0x3100}, Evidence::kDefinedFunction, "wrapper", wrapper, {}},
        {VirtualAddress{0x3200}, Evidence::kDefinedFunction, "caller", caller, {}},
        {VirtualAddress{0x3300}, Evidence::kDefinedFunction, "normal", normal, {}},
        {VirtualAddress{0x3400}, Evidence::kDefinedFunction, "bypass", branch, {}},
        {VirtualAddress{0x3500}, Evidence::kDefinedFunction, "cycle", cycle, {}}};
    const native::CallIndex calls(entries, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    for (int repeat = 0; repeat < 2; ++repeat) {
      CHECK(std::holds_alternative<Source>(calls.Recover(2)));
      RecoveryEvidence report;
      CHECK(std::holds_alternative<Source>(calls.Recover(1, nullptr, 0, {}, &report)));
      CHECK(report.summary.entry_guarantees.no_normal_return && report.summary.calls.size() == 1);
      CHECK(!report.summary.calls[0].tail && !report.summary.incomplete_continuation);
      for (auto id : {4u, 5u}) {
        RecoveryEvidence rejected;
        const auto result = calls.Recover(id, nullptr, 0, {}, &rejected);
        CHECK(std::holds_alternative<Failure>(result));
        CHECK(std::get<Failure>(result).reason == "fallthrough_outside");
        CHECK(std::get<Failure>(result).offset == (id == 4 ? 8 : 0));
        CHECK(!rejected.summary.entry_guarantees.no_normal_return);
        CHECK(rejected.summary.incomplete_continuation && rejected.HasReading());
        CHECK(rejected.summary.calls.size() == (id == 4 ? 2 : 1));
      }
    }
  }
  constexpr auto outside = 0x94000400u, tail_outside = 0x14000400u;
  check_binding({0x97ffff80u, outside, ret}, {}, 0);
  check_binding({0x97ffff80u, 0x97ffffbfu, tail_outside}, {}, 0);
  check_binding({choose, 0x97ffff7fu, outside, ret}, "unresolved_call_target", 8);
  check_binding({choose, 0x97ffff7fu, tail_outside}, "external_target", 8);
  check_binding({0xb4000060u, 0x97ffff7fu, outside, 0x97ffffbdu, ret},
                "preemptible_call_target", 12);
  check_binding({0xb4000060u, 0x97ffff7fu, outside, outside, ret},
                "unresolved_call_target", 12);
  check_binding({0x94000040u, outside, ret}, "unresolved_call_target", 4);
  check_binding({outside, ret}, "unresolved_call_target", 0);
  // The PC-relative target falls outside the address domain. A normal
  // bypass reaches exactly the same word as the closed continuation.
  constexpr auto backwards_call = 0x96000000u, backwards_tail = 0x16000000u;
  constexpr auto high = UINT64_MAX - 0x3fffull;
  check_binding({0x97ffff80u, backwards_call, ret}, {}, 0);
  check_binding({0x97ffff80u, backwards_tail}, {}, 0);
  check_binding({choose, 0x97ffff7fu, backwards_call, ret}, "call_address_overflow", 8);
  check_binding({choose, 0x97ffff7fu, backwards_tail}, "call_address_overflow", 8);
  check_binding({0x94000040u, backwards_call, ret}, "call_address_overflow", 4);
  check_binding({0x97ffff80u, outside, ret}, {}, 0, high);
  check_binding({choose, 0x97ffff7fu, outside, ret}, "call_address_overflow", 8, high);
  constexpr auto stop_address = 0xd2860008u, invoke_x8 = 0xd63f0100u;  // MOV X8,#0x3000 / BLR X8.
  // Target resolution reads the pre-call state. The missing successor
  // is discharged only by a closed, non-returning invocation.
  check_binding({stop_address, invoke_x8}, {}, 0);
  check_binding({stop_address, invoke_x8, invoke_x8}, {}, 0);
  check_binding({0x97ffff80u, invoke_x8}, {}, 0);
  check_binding({invoke_x8}, "fallthrough_outside", 0);
  check_binding({0xd2866008u, invoke_x8}, "fallthrough_outside", 4, 0, 3);  // Returns.
  check_binding({0xd2862008u, invoke_x8}, "fallthrough_outside", 4, 0, 1);  // Interposable.
  check_binding({0xd2864008u, invoke_x8}, "fallthrough_outside", 4, 0, 2);  // Recursive.
  check_binding({choose, 0x97ffff7fu, invoke_x8}, "fallthrough_outside", 8);
  check_binding({stop_address, invoke_x8, ret}, {}, 0);
  check_binding({stop_address, invoke_x8, invoke_x8, ret}, {}, 0);
  check_binding({0x97ffff80u, invoke_x8, ret}, {}, 0);
  // A known invalid target, like an unresolved one, is a dependency
  // only if the call remains reachable after the earlier call closes.
  constexpr auto load_unaligned_address = 0xd2800068u;  // MOV X8,#3
  check_binding({0x97ffff80u, load_unaligned_address, invoke_x8, ret}, {}, 0);
  check_binding({choose, 0x97ffff7fu, load_unaligned_address, invoke_x8, ret}, "misaligned_target", 12);
  check_binding({0x94000040u, load_unaligned_address, invoke_x8, ret}, "misaligned_target", 8);
  check_binding({choose, 0x97ffff7fu, invoke_x8, ret}, "unproven_register_target", 8);
  check_binding({0xb4000060u, stop_address, invoke_x8, invoke_x8, ret},
                "unproven_register_target", 12);

  // A direct branch is resolved to a tail after physical discovery.
  // Neither path has a local RET, but the tail can forward a return.
  const auto branch = MemoryCode({choose, 0x1400003fu, trap});
  const auto leaf = MemoryCode({ret});
  const Function functions[]{
      {VirtualAddress{0x1000}, Evidence::kDefinedFunction, "forward", branch, {}},
      {VirtualAddress{0x1100}, Evidence::kDefinedFunction, "leaf", leaf, {}}};
  const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                native::detail::Solve<abi::Aapcs64>);
  RecoveryEvidence evidence;
  CHECK(std::holds_alternative<Source>(index.Recover(0, nullptr, 0, {}, &evidence)));
  CHECK(evidence.summary.calls.size() == 1 && !evidence.summary.has_return_site &&
        !evidence.summary.entry_guarantees.no_normal_return);

  // A closed non-returning target removes BL's continuation but keeps
  // the link publication. Independent tails share the same evidence.
  const auto stop = MemoryCode({trap});
  const auto invoke = MemoryCode({0x97ffffc0u, ret});  // BL 0x1100 at 0x1200.
  const auto dirty = MemoryCode({0xd10043ffu, 0x17ffff7fu});  // SUB SP,#16 then B 0x1100.
  const auto chain = MemoryCode({0x17ffff00u});  // B 0x1000 at 0x1400.
  const auto mixed = MemoryCode({choose, 0x17fffeffu, ret});  // B 0x1100 or RET.
  // One proved tail to stop and a cycle through another function.
  const auto cycle = MemoryCode({choose, 0x17fffebfu, 0x1400003eu});
  const auto back = MemoryCode({0x17ffffc0u});
  const auto write_stop = MemoryCode({0xf9000020u, trap});  // STR X0,[X1] before BRK.
  const auto mixed_write = MemoryCode({choose, 0x17ffffbfu, ret});
  const auto split = MemoryCode({choose, 0x17fffdbfu, 0x1400003eu});
  const auto misaligned = MemoryCode({0xd10023ffu, 0x97fffd3fu, 0x97fffffeu, ret});
  // Bypass reaches the invalid callee at +12. The recursive call at +8
  // is reachable only through the lost continuation of BL stop.
  const auto bypass = MemoryCode({0xb4000060u, 0x97fffcffu, 0x97fffffeu, 0x97fffd7du, ret});
  const auto resumes = MemoryCode({0x97ffff40u, 0x14000000u});  // BL returns then spin.
  const Function graph[]{
      functions[0],
      {VirtualAddress{0x1100}, Evidence::kDefinedFunction, "stop", stop, {}},
      {VirtualAddress{0x1200}, Evidence::kDefinedFunction, "invoke", invoke, {}},
      {VirtualAddress{0x1300}, Evidence::kDefinedFunction, "dirty", dirty, {}},
      {VirtualAddress{0x1400}, Evidence::kDefinedFunction, "chain", chain, {}},
      {VirtualAddress{0x1500}, Evidence::kDefinedFunction, "mixed", mixed, {}},
      {VirtualAddress{0x1600}, Evidence::kDefinedFunction, "cycle", cycle, {}},
      {VirtualAddress{0x1700}, Evidence::kDefinedFunction, "back", back, {}},
      {VirtualAddress{0x1800}, Evidence::kDefinedFunction, "write_stop", write_stop, {}},
      {VirtualAddress{0x1900}, Evidence::kDefinedFunction, "mixed_write", mixed_write, {}},
      {VirtualAddress{0x1a00}, Evidence::kDefinedFunction, "split", split, {}},
      {VirtualAddress{0x1b00}, Evidence::kDefinedFunction, "returns", leaf, {}},
      {VirtualAddress{0x1c00}, Evidence::kDefinedFunction, "misaligned", misaligned, {}},
      {VirtualAddress{0x1d00}, Evidence::kDefinedFunction, "bypass", bypass, {}},
      {VirtualAddress{0x1e00}, Evidence::kDefinedFunction, "resumes", resumes, {}}};
  for (const bool warm : {false, true}) {
    const native::CallIndex closed(graph, native::AddressModel::kFixed, target,
                                   native::detail::Solve<abi::Aapcs64>);
    if (warm) CHECK(std::holds_alternative<Source>(closed.Recover(1)));
    for (const auto id : {5u, 9u, 10u, 5u, 9u, 10u}) {
      CHECK(std::holds_alternative<Source>(closed.Recover(id, nullptr, 0, {}, &evidence)));
      const auto facts = evidence.summary.entry_guarantees;
      CHECK(!facts.no_normal_return && !facts.no_fault && !facts.terminates);
      CHECK(facts.preserves_caller_frame == (id != 9));
      CHECK(facts.no_memory_write == (id != 9));
      CHECK(evidence.summary.has_return_site == (id != 10));
    }
    for (const auto id : {4u, 2u, 3u, 6u, 7u, 0u, 4u, 12u, 13u, 2u, 13u, 14u}) {
      const auto body = closed.Recover(id, nullptr, 0, {}, &evidence);
      const bool forwarded = id == 0 || id == 2 || id == 4;
      CHECK(std::holds_alternative<Source>(body) == forwarded);
      CHECK(evidence.summary.entry_guarantees.no_normal_return == forwarded);
      CHECK(!evidence.summary.entry_guarantees.return_convention);
      if (id == 2) {
        const auto& source = std::get<Source>(body);
        CHECK(source.instructions == 1 && !evidence.summary.has_return_site);
        CHECK(source.text.find("s.x30 = ") < source.text.find("return function_1(s);"));
        CHECK(source.text.find("return function_1(s);") != std::string::npos);
      }
      if (id == 3) CHECK(std::get<Failure>(body).reason == "unbalanced_stack");
      if (id == 14) CHECK(std::get<Failure>(body).reason == "no_proven_return");
      if (id == 12) {
        CHECK(std::get<Failure>(body).reason == "unaligned_stack_adjustment");
        CHECK(evidence.summary.has_return_site && evidence.summary.calls.size() == 2);
      }
      if (id == 13) {
        CHECK(std::get<Failure>(body).reason == "unproven_callee");
        CHECK(std::get<Failure>(body).offset == 12);
        CHECK(evidence.summary.has_return_site && evidence.summary.calls.size() == 3);
      }
    }
  }
}

void TestLeafFrameOrigin() {
  native::Flow flow;
  flow.leaders = 1;
  flow.graph.resize(5);
  auto& input = flow.graph[0].operation.emplace(Op::kLoad, 32, 8);
  input.left = 1;
  input.memory.bits = 32;
  auto& save = flow.graph[1].operation.emplace(Op::kStore, 32, 8);
  save.memory.stack = true;
  save.memory.bits = 32;
  auto& middle = flow.graph[2].operation.emplace(Op::kLoad, 32, 9);
  middle.left = 2;
  middle.memory.bits = 32;
  auto& reload = flow.graph[3].operation.emplace(Op::kLoad, 32, 10);
  reload.memory.stack = true;
  reload.memory.bits = 32;
  flow.graph[4].operation.emplace(Op::kReturn, 64);
  native::ControlLayout layout;
  layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
                                        {{1, {-4, 0}}, {3, {-4, 0}}});
  layout.scalars.bindings.resize(flow.graph.size());
  auto& source = layout.scalars.bindings[0];
  source.local = true;
  layout.scalars.bindings[1].left = 1;
  const auto check = [&](bool retained) {
    const auto plan = native::PlanStatefulInterface(flow, layout, arm64::kRegisters,
                                                    abi::Aapcs64::scalar);
    CHECK(!plan.signature.result_bits && plan.reload_origins.empty());
    CHECK(layout.frame.At(3)->ReloadedLocal() == unsigned(retained));
  };
  check(true);
  middle.op = Op::kStore;  // An unclassified pointer may overlap the frame.
  check(false);
  // A known pair occupies both lanes but is not itself a scalar slot.
  // Its second lane ends exactly at the adjacent snapshot.
  middle.memory.stack = middle.memory.pair = true;
  middle.dst = 2;
  middle.memory.second = 3;
  layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
                                        {{1, {-4, 0}}, {2, {-12, -4}}, {3, {-4, 0}}});
  check(true);
  middle.memory.stack = middle.memory.pair = false;
  middle.dst = 9;
  layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
                                        {{1, {-4, 0}}, {3, {-4, 0}}});
  check(false);
  middle.op = Op::kLoad;
  input.memory.bits = 16;
  check(false);
  input.memory.bits = 32;
  check(true);
  source.local = false;
  check(false);
}

void TestFrameReadIdentity() {
  native::Flow flow;
  flow.leaders = 3;
  auto& graph = flow.graph;
  graph.resize(6);
  for (auto i : {0, 1, 4}) {
    auto& op = graph[i].operation.emplace(i ? Op::kLoad : Op::kStore, 32, i ? 8 : 0);
    op.memory.bits = 32;
    op.memory.stack = true;
  }
  graph[2].operation.emplace(Op::kZero, 64, 0, 1);
  graph[2].target = 4;
  graph[3].leader = 1;
  auto& middle = graph[3].operation.emplace(Op::kLoad, 32, 9, 2);
  middle.memory.bits = 32;
  graph[4].leader = 2;
  graph[5].operation.emplace(Op::kReturn, 64);
  native::ControlLayout layout;
  layout.scalars.bindings.resize(6);
  layout.scalars.bindings[1].local = true;
  layout.frame = native::PlanFrameSlots(graph, arm64::kRegisters,
                                        {{0, {-4, 0}}, {1, {-4, 0}}, {4, {-4, 0}}});
  const auto check = [&](bool expected) {
    native::PlanStatefulInterface(flow, layout, arm64::kRegisters, abi::Aapcs64::scalar);
    const auto* access = layout.frame.At(4);
    CHECK(access && (access->reload == native::FrameAccess::Reload::kPriorRead) == expected);
    CHECK(access->ReloadedLocal() == (expected ? 2u : 0u));
  };
  check(true);
  layout.scalars.bindings[4].local = true;
  middle.op = Op::kStore;  // Only one arm may alias the slot.
  middle.dst = 8;  // Store the first load, not an undefined incoming X9.
  check(false);
  using Reload = native::FrameAccess::Reload;
  CHECK(layout.frame.At(4)->reload == Reload::kNone);
  CHECK(!layout.scalars.bindings[3].frame_write_anchor);
  // Both paths go through the same possible write. The later read
  // retains an order witness, never the old scalar or a call origin.
  graph[2].target = 3;
  check(false);
  CHECK(layout.frame.At(4)->reload == Reload::kPossibleWrite);
  CHECK(layout.frame.At(4)->reload_site == 4);
  CHECK(layout.scalars.bindings[3].frame_write_anchor);
  graph[2].target = 4;
  check(false);
  CHECK(layout.frame.At(4)->reload == Reload::kNone);
  CHECK(!layout.scalars.bindings[3].frame_write_anchor);
  middle.memory.stack = true;
  layout.frame = native::PlanFrameSlots(graph, arm64::kRegisters,
      {{0, {-4, 0}}, {1, {-4, 0}}, {3, {-4, 0}}, {4, {-4, 0}}});
  middle.dst = 0;
  check(false);
  layout.frame = native::PlanFrameSlots(graph, arm64::kRegisters,
      {{0, {-4, 0}}, {1, {-4, 0}}, {3, {-8, -4}}, {4, {-4, 0}}});
  check(true);
  auto& read = layout.scalars.bindings[1];
  read.local = false;
  check(false);
  read.destination = 2;
  read.single_writer = true;
  check(true);
  read.entry_value = true;
  check(false);
  read.entry_value = false;
  read.selected = true;
  check(false);
  read.selected = false;
  read.single_writer = false;
  check(false);
}

void TestPrivateFrameCallResult() {
  native::Flow flow;
  flow.leaders = 1;
  flow.calls = {0, 2};
  flow.graph.resize(5);
  flow.graph[0].operation.emplace(Op::kCall, 64);
  auto& store = flow.graph[1].operation.emplace(Op::kStore, 64, 0);
  store.memory.bits = 64;
  store.memory.stack = true;
  flow.graph[2].operation.emplace(Op::kCall, 64);
  auto& load = flow.graph[3].operation.emplace(Op::kLoad, 64, 0);
  load.memory.bits = 64;
  load.memory.stack = true;
  flow.graph[4].operation.emplace(Op::kReturn, 64);
  native::ControlLayout layout;
  native::FrameAccess spill{1, {-16, -8}};
  spill.active_frame_store = true;
  layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
                                        {spill, {3, {-16, -8}}});
  layout.scalar_calls = {{0, {1, 1, 0, 64}}, {2, {1, 1, 0, 64}}};
  layout.scalars.bindings.resize(flow.graph.size());
  auto& result = layout.scalars.bindings.front();
  result.initialize = true;
  result.destination = 1;
  layout.scalars.bindings[1].left = 1;
  auto check = [&](bool retained) {
    const auto plan = native::PlanStatefulInterface(flow, layout, arm64::kRegisters,
                                                     abi::Aapcs64::scalar);
    CHECK(plan.signature.result_bits == 64);
    CHECK(plan.reload_origins.size() == unsigned(retained));
    CHECK(layout.frame.At(3)->ReloadedLocal() == unsigned(retained && result.initialize));
    CHECK(plan.forwarded_calls.size() == unsigned(retained));
    if (retained) {
      CHECK(plan.reload_origins.front().load == 3 && plan.reload_origins.front().call == 0);
      CHECK(plan.forwarded_calls.front() == 0);
    }
  };
  check(false);
  layout.scalar_calls[1].preserves_caller_frame = true;
  check(true);
  // A mutable local loses its naming proof without invalidating the
  // independent origin of the returned address.
  result.initialize = false;
  check(true);
  result.initialize = true;
  check(true);
  layout.scalar_calls[1].preserves_caller_frame = false;
  check(false);
  layout.scalar_calls.pop_back();
  native::StateCall writer[] = {{2, {0, 1, 0}}};
  writer[0].observed = true;
  writer[0].normal = {1, 0, 64};
  layout.state_calls = writer;
  auto bounded = [&](bool complete, bool overlap) {
    native::FrameAccess last{2, {-8, -4}};
    last.complete_call_footprint = complete;
    const native::FrameAccess first{2, overlap ? ir::MemoryRange{-12, -8}
                                               : ir::MemoryRange{-24, -20}};
    layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
        {spill, first, last, {3, {-16, -8}}});
  };
  bounded(false, false);
  check(false);
  bounded(true, false);
  check(true);
  CHECK(!writer[0].preserves_caller_frame);
  bounded(true, true);
  CHECK(!layout.frame.At(3));
}

void TestPrivateFrameIntegerUse() {
  native::Flow flow;
  flow.leaders = 1;
  flow.graph.resize(4);
  flow.calls = {1};
  auto& store = flow.graph[0].operation.emplace(Op::kStore, 32, 1);
  store.memory.bits = 32;
  store.memory.stack = true;
  auto& call = flow.graph[1].operation.emplace(Op::kCall, 64);
  auto& load = flow.graph[2].operation.emplace(Op::kLoad, 64, 8);
  load.memory.bits = 32;
  load.memory.stack = load.memory.sign = true;
  flow.graph[3].operation.emplace(Op::kReturn, 64);
  native::ControlLayout layout;
  auto plan_frame = [&] {
    native::FrameAccess spill{0, {-16, -12}};
    spill.active_frame_store = store.displacement >= 0;
    layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
                                          {spill, {2, {-16, -12}}});
  };
  plan_frame();
  auto known = [&] {
    artifact::Source source{};
    source.computation = {2, 0, 0, 32};
    native::PublishIntegerUses(flow, layout, arm64::kRegisters, source);
    const auto& uses = source.integer_parameter_uses;
    CHECK(uses.empty() || (uses.size() == 1 && uses[0].slot == 1 &&
                          uses[0].bits == 32 && uses[0].signed_use));
    return !uses.empty();
  };
  layout.scalar_calls.push_back({1, {0, 0, 0, 64}});
  CHECK(!known());
  layout.scalar_calls.front().preserves_caller_frame = true;
  CHECK(known());
  call.register_target = true;
  CHECK(!known());
  call.register_target = false;
  layout.scalar_calls.clear();
  native::StateCall calls[] = {{1, {1}, 0}};
  layout.state_calls = calls;
  CHECK(!known());
  calls[0].preserves_caller_frame = true;
  CHECK(known());
  store.displacement = load.displacement = -4;
  plan_frame();
  CHECK(!known());
  store.displacement = load.displacement = 0;
  plan_frame();
  calls[0].site = 0;
  CHECK(!known());

  // Frame isolation is a local proof, independent of whole-frame preservation.
  calls[0].site = 1;
  calls[0].preserves_caller_frame = false;
  auto bounded = [&](bool complete, bool overlap = false) {
    native::FrameAccess spill{0, {-16, -12}};
    spill.active_frame_store = store.displacement >= 0;
    native::FrameAccess last{1, {-4, 0}};
    last.complete_call_footprint = complete;
    const auto start = overlap ? -13 : -12;
    layout.frame = native::PlanFrameSlots(flow.graph, arm64::kRegisters,
        {spill, {1, {start, -8}}, last, {2, {-16, -12}}});
    return known();
  };
  CHECK(bounded(true));
  call.register_target = true;
  CHECK(!bounded(true));
  auto& point = flow.graph[1];
  point.target_observed = true;
  point.target = SIZE_MAX;
  CHECK(!bounded(true));
  point.target = 7;
  CHECK(bounded(true));
  CHECK(!bounded(false));
  CHECK(!bounded(true, true));
  call.symbolic_pc = true;
  CHECK(!bounded(true));
  point.independent_target = true;
  CHECK(bounded(true));
  CHECK(!bounded(false));
  CHECK(!bounded(true, true));
  point.independent_target = false;
  call.symbolic_pc = false;
  call.relocated_call = true;
  CHECK(!bounded(true));
  call.relocated_call = false;
  store.displacement = load.displacement = -4;
  CHECK(!bounded(true));
}

void TestReorderedComparisonScope() {
  using Kind = native::LayoutRange::Kind;
  std::array<native::Point, 3> graph{};
  auto& compare = graph[0].operation.emplace(Op::kSub, 32, arm64::kRegisters.zero, 8);
  compare.flags = compare.immediate = true;
  compare.value = 13;
  graph[1].operation.emplace(Op::kConditional, 64).condition = 2;
  graph[2].operation.emplace(Op::kLoad, 32, 8, 0).memory.bits = 32;
  native::ControlLayout layout;
  layout.points.resize(graph.size());
  layout.scalars.bindings.resize(graph.size());
  layout.scalars.bindings[0].left = 3;
  auto& load = layout.scalars.bindings[2];
  load.destination = 3;
  auto proven = [&] {
    native::PlanLocalDeclarations(layout, graph, arm64::kRegisters);
    const native::StructuredFunction body{graph, layout, graph.size(), artifact::ByteOrder::kLittle};
    return native::PredicateCursor(body, arm64::kRegisters).Inputs(1).arithmetic_site == 1;
  };
  layout.ranges = {{Kind::kBlock, 2, 3}, {Kind::kBlock, 0, 2}};
  CHECK(proven() && load.initialize);
  // A local alone cannot prove the use still follows its initializer.
  load.local = true;
  std::swap(layout.ranges[0], layout.ranges[1]);
  CHECK(!proven() && !load.initialize);
  layout.ranges = {{Kind::kBeginScope}, {Kind::kBlock, 2, 3},
                   {Kind::kEndScope}, {Kind::kBlock, 0, 2}};
  CHECK(!proven() && !load.initialize);
}

void TestLoopComparisonScope() {
  std::array<native::Point, 5> graph{};
  graph[0].operation.emplace(Op::kLoad, 32, 8, 0).memory.bits = 32;
  auto& compare = graph[1].operation.emplace(Op::kSub, 32, arm64::kRegisters.zero, 8);
  compare.flags = compare.immediate = true;
  compare.value = 13;
  graph[2].operation.emplace(Op::kStore, 32, 8, 0).memory.bits = 32;
  graph[3].operation.emplace(Op::kConditional, 64).condition = 8;
  graph[3].target = 0;
  graph[4].operation.emplace(Op::kReturn, 64);
  auto layout = native::PlanControl(graph);
  CHECK(layout.points[3].transfer == native::Transfer::kRepeat);
  CHECK(layout.points[3].exclusive_latch);
  layout.scalars.bindings.resize(graph.size());
  auto& local = layout.scalars.bindings[0];
  local.initialize = true;
  local.destination = 1;
  layout.scalars.bindings[1].left = 1;
  auto check = [&](bool inside) {
    auto candidate = layout;
    native::PlanLoopPublications(candidate, graph, arm64::kRegisters);
    CHECK(candidate.points[0].loop == (inside ? native::LoopKind::kUnconditional
                                              : native::LoopKind::kPostTest));
    CHECK(candidate.points[3].transfer == (inside ? native::Transfer::kExitTest
                                                  : native::Transfer::kRepeat));
    CHECK(candidate.loop_publications.empty());
    if (inside) {
      const native::StructuredFunction body{graph, candidate, graph.size(), artifact::ByteOrder::kBig};
      CHECK(native::PredicateCursor(body, arm64::kRegisters).Inputs(3).arithmetic_site == 2);
    }
  };
  check(true);
  local.initialize = false;  // Existing outer storage needs no layout change.
  check(false);
  local.initialize = true;
  layout.points[3].exclusive_latch = false;
  check(false);
  layout.points[3].exclusive_latch = true;
  graph[2].operation->op = Op::kCall;
  check(false);
  graph[2].operation.emplace(Op::kZero, 32, 0, 9);
  graph[2].target = 3;
  graph[0].operation.emplace(Op::kNonzero, 32, 0, 9);
  graph[0].target = 3;
  const auto shared = native::PlanControl(graph);
  CHECK(!shared.points[3].exclusive_latch);
}

void TestLoopPublications() {
  native::Flow flow;
  flow.graph.resize(3);
  auto& graph = flow.graph;
  graph[0].operation.emplace(Op::kXor, 64, 9, 0, 1);
  graph[1].operation.emplace(Op::kAdd, 64, 0, 9, 1);
  graph[2].operation.emplace(Op::kConditional, 64);
  native::ControlLayout layout;
  layout.points.resize(3);
  layout.points[0].loop = native::LoopKind::kPostTest;
  layout.points[2].transfer = native::Transfer::kRepeat;
  layout.scalars.bindings.resize(3);
  auto& definition = layout.scalars.bindings[0];
  definition.destination = 1;
  layout.scalars.bindings[1].left = 1;
  auto check = [&](bool deferred) {
    definition.write_state = true;
    layout.loop_publications.clear();
    native::PlanLoopPublications(layout, graph, arm64::kRegisters);
    CHECK(definition.write_state == !deferred);
    CHECK(layout.loop_publications.size() == unsigned(deferred));
    if (!layout.loop_publications.empty()) {
      const auto& write = layout.loop_publications.front();
      CHECK(write.site == 2 && write.reg == 9 && write.definition == 1);
    }
  };
  check(true);
  auto& test = *graph[2].operation;
  auto& predicate = layout.scalars.bindings[2];
  for (auto op : {Op::kZero, Op::kNonzero, Op::kBitClear, Op::kBitSet, Op::kCompareBranch}) {
    test.op = op;
    test.left = 9;
    test.right = 1;
    predicate.left = 0;
    check(false);
    predicate.left = 1;
    check(true);
    predicate.left = 2;
    check(false);  // The definition belongs to another register.
  }
  test.left = 1;
  test.right = 9;
  predicate.left = 0;
  check(false);
  predicate.right = 1;
  check(true);
  predicate.right = 0;
  test.immediate = true;
  check(true);  // An immediate comparison has no second register.
  graph[2].operation.emplace(Op::kConditional, 64);
  graph[0].operation->left = 9;
  definition.left = 1;
  check(false);
  definition.entry_value = true;
  check(true);
  definition.left = 0;
  check(false);
  definition.entry_value = false;
  graph[0].operation->left = 0;
  layout.scalars.bindings[1].left = 0;
  check(false);  // Unsubstituted architectural read.
  layout.scalars.bindings[1].left = 1;
  layout.stateful.references = 1u << 9;
  check(false);
  layout.stateful.references = 0;
  definition.initialize = true;
  check(false);  // Local declared inside the loop.
  definition.initialize = false;
  graph[1].leader = 1;
  check(false);
  graph[1].leader = 0;
  graph[1].operation->dst = 9;
  check(false);
  // A later mirrored definition supersedes the first one only if the
  // latch uses that exact value and its declaration survives the loop.
  auto& final = layout.scalars.bindings[1];
  final.destination = 2;
  graph[2].operation.emplace(Op::kNonzero, 64, 0, 9);
  auto repeated = [&](unsigned read, bool deferred) {
    predicate.left = read;
    definition.write_state = final.write_state = true;
    layout.loop_publications.clear();
    native::PlanLoopPublications(layout, graph, arm64::kRegisters);
    CHECK(definition.write_state == !deferred && final.write_state == !deferred);
    CHECK(layout.loop_publications.size() == unsigned(deferred));
    if (!layout.loop_publications.empty())
      CHECK(layout.loop_publications.front().definition == 2);
  };
  repeated(2, true);
  repeated(1, false);
  repeated(0, false);
  final.initialize = true;
  repeated(2, false);
  final = {};
  graph[2].operation.emplace(Op::kConditional, 64);
  graph[1].operation.emplace(Op::kLoad, 64, 0, 1).memory.bits = 64;
  check(false);  // Even a load through another base can fault.
  graph[1].operation.emplace(Op::kCall, 64);
  check(false);
}

void TestLoopResultPredicate() {
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto loop = [&](unsigned condition) {
    const auto bytes = MemoryCode({
        0x72001028u,  // ANDS W8, W1, #31
        0x54000080u,  // B.EQ exit
        0x8b080000u,  // ADD X0, X0, X8
        0xf1000508u,  // SUBS X8, X8, #1
        0x54ffffc0u | condition,  // B.cond back to ADD
        0xd65f03c0u});
    const auto source = std::get<artifact::Source>(native::Recover<abi::Aapcs64>(bytes, target));
    return CompactMemoryText(source.text);
  };
  for (unsigned condition : {0u, 1u, 2u}) {
    const auto body = loop(condition);
    const auto write = body.find(condition == 1 ? "s.x8=countdown" : "s.x8=value");
    CHECK(write != std::string::npos);
    const auto name = body.substr(write + 5, body.find(';', write) - write - 5);
    const auto enter = body.find("if(" + name + "!=0)");
    const auto update = body.find("sub_flags(s," + name + ",1ull);");
    if (condition == 1) CHECK(body.find("sub_flags(s," + name + ",1ull);--" + name + ";") == update);
    else CHECK(body.find("countdown") == std::string::npos);
    const auto repeat = body.find("while(" + (condition == 2 ? "s.c" :
        name + (condition ? "!=0" : "==0")) + ");");
    CHECK(body.find("logical_flags(") < write && write < enter && enter < update &&
          update < repeat && repeat != std::string::npos);
  }
}

void TestPackedWordProjection() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  // Both loads must be evaluated once. The second producer aliases its left input.
  const auto bytes = MemoryCode({0xfd400020u, 0xfd400041u, 0x0ea18402u, 0x2e211c00u,
                                 0x6e0c2402u, 0xfd000002u, 0xd65f03c0u});
  const auto text = CompactMemoryText(std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target)).text);
  CHECK(text.find("low_sum3=u32(packed1)+u32(packed2);") != std::string::npos);
  CHECK(text.find("high_xor4=u32(packed1>>32)^u32(packed2>>32);") != std::string::npos);
  CHECK(text.find("packed5=u64(low_sum3)|(u64(high_xor4)<<32);") != std::string::npos);
  CHECK(text.find("s.vectors[2][0]=packed5;") != std::string::npos);
  CHECK(text.find(",packed5,false,true);") != std::string::npos);

  std::array<native::Point, 5> graph{};
  auto put = [&](unsigned site, unsigned word) {
    graph[site].operation = std::get<native::Operation>((*arm64::SelectDecoder("arm64"))(word, 4 * site));
  };
  put(0, 0xfd400020u);
  put(1, 0xfd400041u);
  put(2, 0x0ea18402u);
  put(3, 0x6e042402u);  // insert the high source into the low destination
  put(4, 0xfd000002u);
  const auto rows = native::PlanPackedWords(graph);
  CHECK(rows.size() == 5 && rows[3].left == 3 && rows[3].right == 1 && rows[4].left == 4);
  graph[3].leader = 1;
  CHECK(native::PlanPackedWords(graph).empty());
  graph[3].leader = 0;
  put(2, 0xd63f0060u);  // No register provenance through a callback.
  CHECK(native::PlanPackedWords(graph).empty());
  put(2, 0x0ea18402u);
  put(3, 0x6e142402u);  // Upper 64 bits are outside this projection.
  CHECK(native::PlanPackedWords(graph).empty());
  put(3, 0x6e042402u);
  put(4, 0xfd000001u);  // An unrelated store does not demand the merge.
  CHECK(native::PlanPackedWords(graph).empty());
}

void TestObservedScalarUpdates() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto recover = [&](std::initializer_list<std::uint32_t> words) {
    const auto bytes = MemoryCode(words);
    const auto source = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
    CHECK(!source.scalar.result_bits && !source.load_result && !source.store_bits);
    return CompactMemoryText(source.text);
  };
  // Derive identity from the actual architectural publication. A register
  // expression or a second evaluation cannot stand in for the same local.
  auto published = [](const std::string& body, unsigned reg, const std::string& type,
                      std::size_t start = 0) {
    const auto prefix = "s.x" + std::to_string(reg) + "=";
    const auto at = body.find(prefix, start);
    CHECK(at != std::string::npos);
    const auto begin = at + prefix.size();
    const auto end = body.find(';', begin);
    CHECK(end != std::string::npos && end > begin);
    const auto name = body.substr(begin, end - begin);
    CHECK(body.find("const" + type + name + "=") < at);
    return name;
  };
  constexpr auto add = 0x8b010008u;    // ADD X8,X0,X1
  constexpr auto sub = 0xcb010009u;    // SUB X9,X0,X1
  constexpr auto skip = 0xb4000042u;   // CBZ X2,.+8
  constexpr auto save = 0xf9000068u;   // STR X8,[X3]
  constexpr auto adds = 0x2b090108u;   // ADDS W8,W8,W9
  constexpr auto cmp = 0xeb09011fu;    // CMP X8,X9
  constexpr auto sum = 0x8b090100u;    // ADD X0,X8,X9
  constexpr auto clear = 0xd2800008u;  // MOV X8,#0
  constexpr auto select = 0x9a880120u;  // CSEL X0,X9,X8,EQ
  auto add_flags = [](const std::string& text, const std::string& left, const std::string& right) {
    const auto operands = "(s,u32(" + left + "),u32(" + right + ")";
    const auto flags = std::min(text.find("add_flags" + operands),
                                text.find("add_carry_flags" + operands));
    CHECK(flags != std::string::npos);
    CHECK(text.find("_flags" + operands) == text.rfind("_flags" + operands));
    return flags;
  };
  constexpr auto ret = 0xd65f03c0u;
  for (bool branch : {false, true}) {
    // A compare consumes both values. Only X9 survives to the return.
    // A potential fault after that same compare must still see old X8.
    const auto private_value = branch ? recover({add, sub, skip, cmp, clear, sum, ret})
                                      : recover({add, sub, cmp, clear, sum, ret});
    const auto comparison = private_value.find("sub_flags(s,value1,");
    CHECK(comparison != std::string::npos && private_value.find("s.x8=value1;") == std::string::npos);
    CHECK(private_value.find("s.x8=", comparison) != std::string::npos);
    const auto visible = branch ? recover({add, sub, skip, cmp, save, clear, sum, ret})
                                : recover({add, sub, cmp, save, clear, sum, ret});
    const auto before = visible.find("s.x8=value1;");
    const auto test = visible.find("sub_flags(s,value1,");
    const auto fault = visible.find("s.store_le<64>(");
    CHECK(before < test && test < fault && fault != std::string::npos);

    // A fault on the store observes both full-width definitions. ADDS
    // reads their low words before replacing X8, while X9 survives CMP.
    const auto body = branch ? recover({add, sub, skip, save, adds, cmp, sum, ret})
                             : recover({add, sub, save, adds, cmp, sum, ret});
    const auto store = body.find("s.store_le<64>(");
    CHECK(store != std::string::npos);
    const auto old = published(body, 8, "u64");
    const auto kept = published(body, 9, "u64");
    CHECK(body.find("s.x8=") < store && body.find("s.x9=") < store);
    const auto updated = published(body, 8, "u32", store);
    CHECK(old != updated && kept != updated);
    const auto flags = add_flags(body, old, kept);
    const auto publish = body.find("s.x8=" + updated + ";", store);
    const auto operands = "u64(" + updated + ")";
    const auto compare = body.find("sub_flags(s," + operands + "," + kept + ");", publish);
    const auto use = body.find(operands + "+" + kept, compare);
    CHECK(store < flags && flags < publish && publish < compare && compare < use &&
          use != std::string::npos);

    // Only ADDS consumes the old X8 as data. The new W8 dies before its
    // first read, but the same instruction's NZCV still drives CSEL.
    constexpr auto other_store = 0xf9000062u;  // STR X2,[X3]
    const auto dead = branch ? recover({add, sub, skip, other_store, adds, clear, select, ret})
                             : recover({add, sub, other_store, adds, clear, select, ret});
    const auto left = published(dead, 8, "u64");
    const auto right = published(dead, 9, "u64");
    const auto update = add_flags(dead, left, right);
    // MOV clears physical X8 but not the named, pre-ADDS input. Compare
    // modulo 2^32 and use the new X8 only in the false arm.
    const auto choice = dead.find("(u32(" + left + ")==(0u-u32(" + right + ")))?" + right + ":");
    CHECK(dead.find("s.store_le<64>(") < update && update < choice && choice != std::string::npos);
    CHECK(dead.find("_flags(s,") == dead.rfind("_flags(s,"));
    const auto cleared = dead.find("s.x8=", update);
    CHECK(cleared < choice && dead.find("s.x8=", cleared + 1) == std::string::npos);
    CHECK(dead.find(":" + left + ";", choice) == std::string::npos);
  }

  constexpr auto base = 0xca010103u;   // EOR X3,X8,X1
  constexpr auto spill = 0xf90000a3u;  // STR X3,[X5]
  constexpr auto pre = 0xf8408c68u;    // LDR X8,[X3,#8]!
  constexpr auto post = 0xf8408468u;   // LDR X8,[X3],#8
  constexpr auto mix = 0xca000060u;    // EOR X0,X3,X0
  for (auto load : {pre, post}) {
    for (bool branch : {false, true}) {
      const auto body = branch ? recover({add, sub, base, skip, spill, load, sum, mix, ret})
                               : recover({add, sub, base, spill, load, sum, mix, ret});
      const auto access = body.find("s.load_le<64>(");
      CHECK(access != std::string::npos && body.rfind("s.load_le<64>(") == access);
      const auto old_base = published(body, 3, "u64");
      const auto old_data = published(body, 8, "u64");
      const auto kept = published(body, 9, "u64");
      CHECK(body.find("s.x3=") < access && body.find("s.x8=") < access &&
            body.find("s.x9=") < access);
      const auto loaded = published(body, 8, "u64", access);
      CHECK(loaded != old_data && loaded != old_base && loaded != kept);
      CHECK(body.find("constu64" + loaded + "=s.load_le<64>(") < access);
      const auto address = body.substr(access, body.find(',', access) - access);
      CHECK(address.ends_with("(" + old_base + (load == pre ? "+8ull" : "")) ||
            address.ends_with(load == pre ? "(s.x3+8ull" : "(s.x3"));
      const auto publish = body.find("s.x8=" + loaded + ";", access);
      const auto writeback = body.find("s.x3=", access);
      CHECK(publish < writeback && writeback != std::string::npos);
      CHECK(body.find("s.x3=" + old_base + "+8ull;", writeback) == writeback ||
            body.find("s.x3=s.x3+8ull;", writeback) == writeback);
      const auto use = body.find(loaded + "+" + kept, writeback);
      CHECK(use != std::string::npos && body.find("s.x3^", writeback) != std::string::npos);
      CHECK(body.find(old_base + "^", writeback) == std::string::npos);
    }
  }
}

void TestPairLoadScopes() {
  // The first LDP overwrites its base. The second one must take a new
  // snapshot using the updated register, even for identical instructions.
  std::array<native::Point, 4> graph{};
  constexpr unsigned words[]{0xb4000042u, 0xa9400400u, 0xa9400400u, 0xd65f03c0u};
  for (unsigned i = 0; i < graph.size(); ++i)
    graph[i].operation = std::get<native::Operation>(arm64::Baseline(words[i], i * 4));
  graph[0].target = 2;
  native::ControlLayout plan;
  plan.points.resize(graph.size());
  plan.points[2].label = true;
  const auto render = [&] {
    const native::StructuredFunction function{graph, plan, graph.size(), artifact::ByteOrder::kLittle};
    return CompactMemoryText(std::get<artifact::Source>(arm64::Render(function)).text);
  };
  const auto jumped = render();
  CHECK(jumped.find("gotoblock_2;{constautopair=s.load_pair_le<64>") != std::string::npos);
  CHECK(jumped.find("s.x0=pair[0];s.x1=pair[1];}block_2:;constautopair2=s.load_pair_le<64>") !=
        std::string::npos);
  CHECK(jumped.find("s.x0=pair2[0];s.x1=pair2[1];return;") != std::string::npos);
  graph[0].target = 1;
  plan.points[2].label = false;
  const auto linear = render();
  CHECK(linear.find("{constautopair") == std::string::npos);
  CHECK(linear.find("s.x1=pair[1];constautopair2=s.load_pair_le<64>(s.x0,") != std::string::npos);
  // The first pair precedes the branch and cannot be skipped. Only
  // the second declaration is inside the jump interval.
  std::swap(graph[0], graph[1]);
  graph[1].target = 3;
  plan.points[3].label = true;
  const auto split = render();
  CHECK(split.find("{constautopair=") == std::string::npos);
  CHECK(split.find("gotoblock_3;{constautopair2=") != std::string::npos);
  CHECK(split.find("s.x1=pair2[1];}block_3:;") != std::string::npos);
}

void TestMemoryLoopEntry() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  // STR X1,[X0] observes every entry bit before the first W1 write.
  // On later iterations the store must see the zero-extended increment.
  const auto bytes = MemoryCode({0xf9000001u, 0x11000421u, 0x35ffffc1u, 0xd65f03c0u});
  const auto body = CompactMemoryText(std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target)).text);
  CHECK(body.find("u64value2=s.x1;") != std::string::npos);
  CHECK(body.find("s.x1=value2;") != std::string::npos);
  CHECK(body.find("s.x1=value2;") == body.rfind("s.x1"));
}

void TestPairComponentIdentity() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto recover = [&](std::initializer_list<std::uint32_t> words) {
    const auto bytes = MemoryCode(words);
    return CompactMemoryText(std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target)).text);
  };
  constexpr auto pair = 0xa9402468u;     // LDP X8,X9,[X3]
  constexpr auto words = 0x29402468u;    // LDP W8,W9,[X3]
  constexpr auto signed_words = 0x69402468u;  // LDPSW X8,X9,[X3]
  constexpr auto sum = 0x8b090100u;      // ADD X0,X8,X9
  constexpr auto update = 0x8b090108u;   // ADD X8,X8,X9
  constexpr auto clear = 0x52800008u;    // MOV W8,#0
  constexpr auto ret = 0xd65f03c0u;
  const auto body = recover({pair, sum, ret});
  CHECK(body.find("u64(pair_at_1[0])+u64(pair_at_1[1])") != std::string::npos);
  CHECK(body.find("load_pair_") == body.rfind("load_pair_") && body.find("load_pair_") != std::string::npos);
  const auto narrow = recover({words, sum, ret});
  CHECK(narrow.find("u64(u32(pair_at_1[0]))+u64(u32(pair_at_1[1]))") != std::string::npos);
  // CMP X8,X9 followed by CSEL X0,X8,X9,HI.
  const auto select = recover({pair, 0xeb09011fu, 0x9a898100u, ret});
  CHECK(select.find("u64(pair_at_1[0])>u64(pair_at_1[1])") != std::string::npos);
  CHECK(select.find("?u64(pair_at_1[0]):u64(pair_at_1[1])") != std::string::npos);
  // STR X9,[X8,X9,LSL #3] uses one lane twice. A following LDR
  // overwrites only the base, after consuming its reaching definition.
  constexpr auto store = 0xf8297909u;
  constexpr auto replace_base = 0xf9400108u;
  const auto access = recover({pair, store, replace_base, store, ret});
  CHECK(access.find("load_le<64>(u64(pair_at_1[0])") != std::string::npos);
  CHECK(access.find("store_le<64>(u64(pair_at_1[0])") != std::string::npos);
  CHECK(access.find("store_le<64>(u64(pair_at_1[0])") ==
        access.rfind("store_le<64>(u64(pair_at_1[0])"));
  CHECK(access.find("s.x9") == access.rfind("s.x9") && access.find("s.x9=") != std::string::npos);
  // LDR X0,[X2,X9,LSL #3] has no other use of the pair. A path
  // replacing W9 must disqualify the old index at the merge.
  constexpr auto by_index = 0xf8697840u;
  const auto guarded_index = recover({pair, 0xb4000042u, by_index, ret});
  CHECK(guarded_index.find("u64(pair_at_1[1])") != std::string::npos);
  CHECK(recover({pair, 0xb4000042u, 0x52800009u, by_index, ret}).find("pair_at_") ==
        std::string::npos);
  const auto indexed = recover({words, store, ret});
  CHECK(indexed.find("u64(u32(pair_at_1[0]))") != std::string::npos);
  CHECK(indexed.find("u64(u32(pair_at_1[1]))") != std::string::npos);
  const auto killed = recover({pair, clear, sum, ret});
  CHECK(killed.find("u64(pair_at_1[0])") == std::string::npos);
  CHECK(killed.find("u64(pair_at_1[1])") != std::string::npos);
  const auto changed = recover({pair, update, sum, ret});
  CHECK(changed.find("u64(pair_at_1[0])") != std::string::npos);
  CHECK(changed.find("u64(pair_at_1[0])") == changed.rfind("u64(pair_at_1[0])"));
  // A raw memory word must never serve as the full-width register.
  const auto extended = recover({signed_words, sum, ret});
  CHECK(extended.find("u64(pair_at_") == std::string::npos);
  CHECK(extended.find("u64(int(pair_at_1[0]))+u64(int(pair_at_1[1]))") != std::string::npos);
  const auto low_words = recover({signed_words, 0x0b090100u, ret});  // ADD W0,W8,W9
  CHECK(low_words.find("u32(pair_at_1[0])+u32(pair_at_1[1])") != std::string::npos);
  const auto signed_scoped = recover({0xb4000062u, signed_words, sum, ret});
  CHECK(signed_scoped.find("u64pair_at_2[2];") != std::string::npos);
  CHECK(signed_scoped.find("u64(int(pair_at_2[0]))+u64(int(pair_at_2[1]))") != std::string::npos);
  const auto signed_kill = recover({signed_words, clear, sum, ret});
  // Both register publications extend the word, but only X9's
  // component may still supply the sum after W8 is overwritten.
  const auto published = signed_kill.find("s.x9=u64(int(pair_at_1[1]));");
  CHECK(signed_kill.find("s.x8=u64(int(pair_at_1[0]));") < published);
  CHECK(published != std::string::npos);
  CHECK(signed_kill.find("pair_at_1[0]", published) == std::string::npos);
  CHECK(signed_kill.find("s.x8=0u;returnu64(int(pair_at_1[1]));", published) != std::string::npos);
  CHECK(recover({signed_words, 0xb4000042u, words, sum, ret}).find("pair_at_") == std::string::npos);
  CHECK(recover({0xb4000042u, pair, sum, ret}).find("pair_at_") == std::string::npos);
  // A single fallthrough carries both halves, but a write kills just its lane.
  const auto guarded = recover({pair, 0xb4000042u, sum, ret});
  CHECK(guarded.find("u64(pair_at_1[0])+u64(pair_at_1[1])") != std::string::npos);
  CHECK(guarded.find("constautopair_at_1=") != std::string::npos);
  CHECK(guarded.find("load_pair_") == guarded.rfind("load_pair_"));
  const auto scoped = recover({0xb4000062u, pair, sum, ret});
  CHECK(scoped.find("u64pair_at_2[2];") != std::string::npos);
  CHECK(scoped.find("u64(pair_at_2[0])+u64(pair_at_2[1])") != std::string::npos);
  const auto partial = recover({pair, 0xb4000062u, clear, sum, ret});
  CHECK(partial.find("u64(pair_at_1[0])") == std::string::npos);
  CHECK(partial.find("u64(pair_at_1[1])") != std::string::npos);
  // One external definition supplies the entire cycle. A W8 write on
  // the backedge invalidates only lane zero, not the independent X9.
  const auto loop = recover({pair, sum, 0xb5ffffe2u, ret});
  CHECK(loop.find("u64(pair_at_1[0])+u64(pair_at_1[1])") != std::string::npos);
  const auto mixed = recover({pair, sum, clear, 0xb5ffffc2u, ret});
  CHECK(mixed.find("u64(pair_at_1[0])") == std::string::npos);
  CHECK(mixed.find("u64(pair_at_1[1])") != std::string::npos);
  // Two loads from the same address are still distinct events.
  const auto reload = recover({pair, 0xb4000042u, pair, sum, ret});
  CHECK(reload.find("pair_at_") == std::string::npos);
  // STP X9,X8,[X8] uses the first lane twice, including the address.
  constexpr auto reverse = 0xa9002109u;
  constexpr auto duplicate = 0xa90024a9u;  // STP X9,X9,[X5]
  constexpr auto second_only = 0xa90024a4u;  // STP X4,X9,[X5]
  const auto copy = recover({pair, reverse, ret});
  CHECK(copy.find("store_pair_le<64>(u64(pair_at_1[0]),u64(pair_at_1[1]),u64(pair_at_1[0]),") !=
        std::string::npos);
  CHECK(copy.find("load_pair_") == copy.rfind("load_pair_"));
  // STP X5,X9,[X8],#16 consumes the original base before publishing X8.
  const auto post = recover({pair, 0xa8812505u, ret});
  CHECK(post.find("store_pair_le<64>(u64(pair_at_1[0]),s.x5,u64(pair_at_1[1]),false,true);"
                  "s.x8=u64(pair_at_1[0])+16ull;") != std::string::npos);
  // LDP X9,X10,[X8] consumes the old X8 and replaces the other lane.
  const auto next = recover({pair, 0xa9402909u, ret});
  CHECK(next.find("load_pair_le<64>(u64(pair_at_1[0]),false,true)") != std::string::npos);
  const auto twice = recover({signed_words, duplicate, ret});
  CHECK(twice.find(",u64(int(pair_at_1[1])),u64(int(pair_at_1[1])),") != std::string::npos);
  const auto second = recover({words, 0xb4000042u, second_only, ret});
  CHECK(second.find(",s.x4,u64(u32(pair_at_1[1])),") != std::string::npos);
  // A conflicting W9 write on one path invalidates the second datum.
  CHECK(recover({pair, 0xb4000042u, 0x52800009u, second_only, ret}).find("pair_at_") ==
        std::string::npos);
  CHECK(recover({pair, 0xb4000042u, pair, reverse, ret}).find("pair_at_") == std::string::npos);
}

void TestPairStoreIdentity() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto recover = [&](std::initializer_list<std::uint32_t> words) {
    const auto bytes = MemoryCode(words);
    const auto source = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
    CHECK(!source.store_bits && !source.load_result && !source.scalar.result_bits);
    return CompactMemoryText(source.text);
  };
  constexpr auto add = 0x8b010008u;    // ADD X8,X0,X1
  constexpr auto sub = 0xcb010009u;    // SUB X9,X0,X1
  constexpr auto pair = 0xa9002468u;   // STP X8,X9,[X3]
  constexpr auto sum = 0x8b090100u;    // ADD X0,X8,X9
  constexpr auto clear = 0xd2800008u;  // MOV X8,#0
  constexpr auto ret = 0xd65f03c0u;
  // The overwrite after the sum cannot make the earlier X8 private.
  // The other path around STP must agree on both reaching definitions.
  for (bool branch : {false, true}) {
    constexpr auto skip = 0xb4000042u;  // CBZ X2,.+8
    const auto body = branch ? recover({add, sub, skip, pair, sum, clear, ret})
                             : recover({add, sub, pair, sum, clear, ret});
    const auto first = body.find("s.x8=value1;");
    const auto second = body.find("s.x9=value2;");
    const auto store = body.find("s.store_pair_le<64>(");
    const auto data = body.find(",value1,value2,false,true);", store);
    const auto use = body.find("value1+value2", data);
    CHECK(body.find("constu64value1=") < first && first < store);
    CHECK(body.find("constu64value2=") < second && second < store);
    CHECK(store < data && data < use && use != std::string::npos);
    CHECK(body.rfind("s.store_pair_le<64>(") == store);
    CHECK(body.rfind("s.x8=") > use);
  }

  // ADD X3,X0,X1; STP X8,X9,[X3],#16; ADD X0,X3,X2; RET.
  // The old base is visible on fault, the updated base feeds the sum.
  const auto update = recover({0x8b010003u, 0xa8812468u, 0x8b020060u, ret});
  const auto store = update.find("s.store_pair_le<64>(");
  const auto writeback = update.find("s.x3=", store);
  const auto use = update.find("s.x3+s.x2", writeback);
  CHECK(update.find("s.x3=") < store && store < writeback);
  CHECK(writeback < use && use != std::string::npos);

  // A pair load replaces both inputs on success, unlike the store.
  const auto load = recover({add, sub, 0xa9402468u, sum, ret});
  const auto access = load.find("s.load_pair_le<64>(");
  CHECK(load.find("s.x8=") < access && load.find("s.x9=") < access);
  CHECK(access != std::string::npos &&
        load.find("s.x8=pair_at_3[0];s.x9=pair_at_3[1];", access) != std::string::npos);
  CHECK(load.find("u64(pair_at_3[0])+u64(pair_at_3[1])", access) != std::string::npos);
  // A stack reload writes X29 and X30 only. Keep X8 and X9 local
  // across the fault boundary while still publishing both before it.
  const auto unsaved = MemoryCode({add, sub, 0xa9407bfdu, sum, ret});
  CHECK(std::holds_alternative<Failure>(native::Recover<abi::Aapcs64>(unsaved, target)));
  const auto restore = recover({0xa9bf7bfdu, add, sub, 0xa8c17bfdu, sum, ret});
  const auto reload = restore.find("s.load_pair_le<64>(s.sp,");
  CHECK(restore.find("s.x8=value2;") < reload && restore.find("s.x9=value3;") < reload);
  CHECK(reload != std::string::npos && restore.find("value2+value3", reload) != std::string::npos);
}

void TestStatefulCopyNames() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto save = 0xf81f0ffeu;     // STR X30,[SP,#-16]!
  constexpr auto restore = 0xf84107feu;  // LDR X30,[SP],#16
  constexpr auto ret = 0xd65f03c0u;
  const auto callee = MemoryCode({save, 0x91000400u, restore, ret});  // ADD X0,X0,#1
  // Start with an entry snapshot or an immutable sum. A W copy of the
  // sum must truncate, and the next X copy must zero-extend that result.
  enum class Start { kEntry, kSum, kTruncate };
  for (const auto start : {Start::kEntry, Start::kSum, Start::kTruncate}) {
    const bool entry = start == Start::kEntry;
    const bool truncate = start == Start::kTruncate;
    const auto caller = MemoryCode({
        save,
        entry ? 0xaa0003e8u : 0x8b010008u,     // MOV X8,X0 or ADD X8,X0,X1
        truncate ? 0x2a0803e9u : 0xaa0803e9u,  // MOV W9,W8 or MOV X9,X8
        0xaa0903eau,                           // MOV X10,X9
        0xaa0a03e0u,                           // MOV X0,X10
        0x9400000bu,                           // BL 64 (from byte 20)
        restore, ret});
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, caller, {}},
        {VirtualAddress{64}, Evidence::kDefinedFunction, {}, callee, {}}};
    const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    std::string cold;
    for (unsigned run = 0; run < 2; ++run) {
      const auto source = std::get<Source>(calls.Recover(0));
      CHECK(source.stateful.result_bits == 64 && !source.stateful_references);
      CHECK(source.stateful.inputs == (entry ? 1u : 3u));
      CHECK(source.stateful.wide_inputs == source.stateful.inputs);
      if (run) CHECK(source.text == cold);
      else cold = source.text;
      const auto body = CompactMemoryText(source.text);
      std::size_t cursor = 0;
      auto once = [&](const std::string& statement) {
        const auto at = body.find(statement);
        CHECK(at != std::string::npos && at >= cursor && at == body.rfind(statement));
        cursor = at + statement.size();
      };
      const std::string root = entry ? "input0" : "value2";
      if (entry) CHECK(body.find("value2") == std::string::npos);
      else once("constu64value2=input0+input1;");
      once("s.x8=" + root + ";");
      if (truncate) once("constu32value3=u32(value2);");
      else CHECK(body.find("value3") == std::string::npos);
      once("s.x9=" + (truncate ? std::string("value3") : root) + ";");
      if (truncate) once("constu64value4=u64(value3);");
      else CHECK(body.find("value4") == std::string::npos);
      const std::string argument = truncate ? "value4" : root;
      once("s.x10=" + argument + ";");
      CHECK(body.find("value5") == std::string::npos);
      once("s.x0=" + argument + ";");
      const auto link = body.find("s.x30=");
      CHECK(link != std::string::npos && link >= cursor);
      for (const std::string reg : {"s.x8=", "s.x9=", "s.x10=", "s.x0="}) {
        const auto write = body.find(reg);
        CHECK(write < link && body.find(reg, write + 1) > link);
      }
      cursor = link + 1;
      const auto invoke = "effect_1(s," + argument + ");";
      CHECK(body.find("constu64result=" + invoke, cursor) != std::string::npos);
      once(invoke);
      CHECK(!source.adapter_commits_result && body.rfind("s.x0=") < link);
      once("s.x30=s.load_le<64>(");
      once("returnresult;");
    }
  }
}

void TestPrivateStatefulCopies() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto save = 0xf81f0ffeu;     // STR X30,[SP,#-16]!
  constexpr auto restore = 0xf84107feu;  // LDR X30,[SP],#16
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto skip = 0xb4000042u;     // CBZ X2,.+8
  constexpr auto spill = 0xf90007e0u;    // STR X0,[SP,#8]
  constexpr auto twice = 0x8b080100u;    // ADD X0,X8,X8
  constexpr auto replace = 0x91000448u;  // ADD X8,X2,#1
  auto recover = [&](std::initializer_list<std::uint32_t> words, unsigned references = 0) {
    const auto bytes = MemoryCode(words);
    const auto source = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
    CHECK(source.stateful.result_bits == 64 && source.stateful_references == references);
    const auto body = CompactMemoryText(source.text);
    CHECK(body.find("s.store_le<64>(") < body.find("s.load_le<64>("));
    CHECK(body.find("s.load_le<64>(") != std::string::npos);
    return body;
  };

  // Two uses rule out expression inlining. The only MOV is overwritten
  // before either memory observation, so no mirrored move triggers planning.
  const auto entry = recover({save, 0xaa0003e8u, twice, replace, skip, spill, restore, ret});
  CHECK(entry.find("value2") == std::string::npos);
  const auto sum = entry.find("input0+input0;");
  const auto write = entry.find("s.x8=input2+1ull;");
  CHECK(sum < write && write < entry.rfind("s.store_le<64>("));
  CHECK(entry.find("s.x8=") == write && entry.rfind("s.x8=") == write);

  // X8 stays observable, but the copy in X9 is private. A W copy must
  // still truncate the sum before its two full-width consumers read it.
  for (bool narrow : {false, true}) {
    const auto body = recover({
        save, 0x8b010008u,                     // ADD X8,X0,X1
        narrow ? 0x2a0803e9u : 0xaa0803e9u,  // MOV W9,W8 or MOV X9,X8
        0x8b090120u,                          // ADD X0,X9,X9
        0x91000449u,                          // ADD X9,X2,#1
        skip, spill, restore, ret});
    const auto root = body.find("constu64value2=input0+input1;s.x8=value2;");
    const auto use = body.find(narrow ? "u64(value3)+u64(value3);" : "value2+value2;");
    const auto overwrite = body.find("s.x9=input2+1ull;");
    CHECK(root < use && use < overwrite && overwrite < body.rfind("s.store_le<64>("));
    CHECK(body.find("s.x9=") == overwrite && body.rfind("s.x9=") == overwrite);
    if (narrow) {
      const auto snapshot = body.find("constu32value3=u32(value2);");
      CHECK(root < snapshot && snapshot < use);
    } else {
      CHECK(body.find("value3") == std::string::npos);
    }
  }

  // A conditional update aliases the incoming X1 slot. The MOV captures
  // its old value even on the path that increments X1 before the addition.
  const auto alias = recover({save, 0xaa0103e8u, skip, 0x91000421u,  // MOV X8,X1; CBZ; ADD X1,X1,#1
                              0x8b010100u, replace, restore, ret},  // ADD X0,X8,X1
                             1u << 1);
  const auto snapshot = alias.find("constu64value2=inout1;");
  const auto change = alias.find("inout1=inout1+1ull;");
  const auto consume = alias.find("value2+inout1;");
  CHECK(snapshot < change && change < consume && consume != std::string::npos);

  // The joined X8 must keep a shared name, even though each arm is a MOV.
  const auto joined = recover({save, 0xb4000062u, 0xaa0003e8u,  // CBZ X2,.+12; MOV X8,X0
                               0x14000002u, 0xaa0103e8u,        // B .+8; MOV X8,X1
                               twice, replace, restore, ret});
  CHECK(joined.find("value3+value3;") != std::string::npos);
}

void TestScalarWriterChains() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  const auto code = MemoryCode;
  const auto compact = CompactMemoryText;
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto add = 0x8b010002u;  // ADD X2,X0,X1
  constexpr auto store = 0xf9000462u;  // STR X2,[X3,#8]
  constexpr auto store_word = 0xb9000862u;  // STR W2,[X3,#8]
  const auto tail = code({0x14000004u});
  auto writer = [&](Bytes bytes, unsigned bits, unsigned inputs, unsigned wide, bool indexed,
                    std::optional<unsigned> guard = std::nullopt) {
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, bytes, {}}};
    // W4 is the address index. Its full X value is needed only for wide arithmetic.
    std::string parameters = "RegisterState&s,constu64address3";
    std::string forwarded = "s,address3", actual = "s,s.x3";
    if (indexed) {
      parameters += wide & 16 ? ",constu64index4" : ",constu32index4";
      forwarded += ",index4";
      actual += wide & 16 ? ",s.x4" : ",u32(s.x4)";
    }
    for (unsigned reg = 0; reg < 8; ++reg) {
      if (!(inputs & (1u << reg)) || reg == 3 || (indexed && reg == 4)) continue;
      const auto slot = std::to_string(reg);
      const bool full = wide & (1u << reg);
      parameters += std::string(full ? ",constu64input" : ",constu32input") + slot;
      forwarded += ",input" + slot;
      actual += full ? ",s.x" + slot : ",u32(s.x" + slot + ")";
    }
    auto check = [&](Source source, unsigned id) {
      CHECK(source.store_bits == bits && !source.store_input && !source.load_result);
      CHECK(source.store_output == 2);
      CHECK(source.store_displacement == (indexed || guard ? 0 : 8));
      CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
      const auto& params = source.memory_parameters;
      CHECK(params.base == 3 && params.scalar_inputs == inputs && params.wide_inputs == wide);
      CHECK(params.index_width == (indexed ? 32 : 0));
      if (indexed) CHECK(params.index == 4 && !params.signed_index);
      const auto& addresses = id ? source.addresses : source.forwarded_addresses;
      CHECK(!addresses.reads && addresses.writes == 8 && addresses.indexed == (indexed ? 8 : 0));
      const auto body = compact(source.text);
      if (id) {
        const auto commit = body.find("s.x2=");
        const auto width = std::to_string(bits);
        const auto effect = body.find(indexed ? "].store_le(s," : "s.store_le<" + width + ">(");
        CHECK(commit < effect && effect != std::string::npos);
        const auto published = body.find(';', commit);
        CHECK(published < effect && body.rfind("s.x2=") == commit);
        CHECK(body.find(".store_le") == body.rfind(".store_le"));
        if (indexed) {
          CHECK(body.find("constabcd::native::GuestArray<" + width + ">array3{address3};") < commit);
          CHECK(published < body.find("array3[") && body.find("array3[") < effect);
        }
        CHECK(body.find("address3") != std::string::npos);
        if (guard) {
          const auto slot = std::to_string(*guard);
          CHECK(body.find("input" + slot) < published);
          CHECK(body.find("s.x" + slot) == std::string::npos);
          CHECK(body.find('+') < published && body.find('-') < published);
        }
        if (inputs & 8) CHECK(body.find("address3") < published);
        if (indexed) CHECK(body.find("index4") < published && body.rfind("index4") > published);
        CHECK(body.find("input3") == std::string::npos && body.find("input4") == std::string::npos);
        for (unsigned reg = 0; reg < 3; ++reg)
          if (inputs & (1u << reg)) CHECK(body.find("input" + std::to_string(reg)) < effect);
      } else {
        CHECK(!source.addresses.Registers() && source.indexed_accesses.empty());
        CHECK(body.find("write_1(" + forwarded + ");") != std::string::npos);
        CHECK(body.find(".store_le") == std::string::npos && body.find("GuestArray<") == std::string::npos);
      }
      arm64::DefineFunction(source, id);
      const auto definition = compact(source.text);
      const auto name = "write_" + std::to_string(id);
      CHECK(definition.find("void" + name + "(" + parameters + ")") != std::string::npos);
      CHECK(definition.find(name + "(" + actual + ");") != std::string::npos);
    };
    for (bool warm : {false, true}) {
      const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      auto at = [&](unsigned id) { return std::get<Source>(calls.Recover(id)); };
      if (warm) check(at(1), 1);
      check(at(0), 0);
      check(at(1), 1);
      check(at(0), 0);
    }
  };
  writer(code({add, store, ret}), 64, 3, 3, false);
  writer(code({0xd28000e2u, store, ret}), 64, 0, 0, false);  // MOV X2,#7 is not STR XZR
  writer(code({0x0b010042u, store_word, ret}), 32, 6, 0, false);  // ADD W2,W2,W1
  // ADD W2,W2,W1; SUB X2,X2,X0. Only the original X0 is read at full width.
  writer(code({0x0b010042u, 0xcb000042u, store, ret}), 64, 7, 1, false);
  writer(code({0x8b030002u, store, ret}), 64, 9, 9, false);  // ADD X2,X0,X3
  // ADD X2,X0,X4; STR X2,[X3,W4,UXTW #3] and the corresponding W form.
  writer(code({0x8b040002u, 0xf8245862u, ret}), 64, 17, 17, true);
  writer(code({0x0b040002u, 0xb8245862u, ret}), 32, 17, 0, true);

  // CBZ selects between ADD W2,W0,W1 and SUB X2,X0,X1 before STR X2,[X3].
  constexpr auto add_word = 0x0b010002u;
  constexpr auto join = 0x14000002u;
  constexpr auto sub = 0xcb010002u;
  constexpr auto store_here = 0xf9000062u;
  auto diamond = [&](std::uint32_t guard) {
    return code({guard, add_word, join, sub, store_here, ret});
  };
  writer(diamond(0xb4000060u), 64, 3, 3, false, 0);  // CBZ X0 reuses input0.
  // Guard-only arguments retain their own width through the bare tail.
  writer(diamond(0xb4000065u), 64, 35, 35, false, 5);  // CBZ X5
  writer(diamond(0x34000065u), 64, 35, 3, false, 5);   // CBZ W5
  // A second guard consumes the first Phi (X6), not an additional ABI input.
  // CBZ W5; ADD W6,W0,W1; B; SUB X6,X0,X1; CBZ X6; ...; STR X2,[X3].
  writer(code({0x34000065u, 0x0b010006u, join, 0xcb010006u,
               0xb4000066u, add_word, join, sub, store_here, ret}),
         64, 35, 3, false, 5);

  auto reject = [&](Bytes bytes) {
    const auto leaf = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
    CHECK(!leaf.store_bits && !leaf.store_input);
  };
  reject(diamond(0xb4000068u));  // CBZ X8 reads a non-ABI input.
  // Both arms reach ADD X3,X3,#8, changing the address before the store.
  reject(code({0xb4000060u, add_word, join, sub, 0x91002063u, store_here, ret}));
  reject(code({0x8b010003u, 0xf9000463u, ret}));  // ADD X3,X0,X1; STR X3,[X3,#8]
  reject(code({add, 0x91000445u, store, ret}));  // ADD X5,X2,#1 also escapes.
  reject(code({0xab010002u, store, ret}));  // ADDS X2,X0,X1
  reject(code({0x8b080002u, store, ret}));  // ADD X2,X0,X8
}

void TestMultiRegisterMemoryChains() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto load2 = 0xf9400062u;  // LDR X2,[X3]
  constexpr auto add2 = 0x8b010002u;   // ADD X2,X0,X1
  constexpr auto sub4 = 0xcb010044u;   // SUB X4,X2,X1
  constexpr auto store4 = 0xf9000064u;  // STR X4,[X3]
  const auto tail = MemoryCode({0x14000004u});
  auto chain = [&](Bytes bytes, unsigned result_bits, unsigned inputs, unsigned wide,
                   unsigned destination = 2, std::optional<unsigned> guard = std::nullopt) {
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, bytes, {}}};
    const bool writer = !result_bits;
    const std::string name = writer ? "write_" : "read_";
    const std::string type = writer ? "void" : result_bits == 32 ? "u32" : "u64";
    std::string params = "RegisterState&s,constu64address3", args = "s,address3";
    for (unsigned reg = 0; reg < 8; ++reg) {
      if (!(inputs & (1u << reg))) continue;
      const auto input = "input" + std::to_string(reg);
      params += (wide & (1u << reg) ? ",constu64" : ",constu32") + input;
      args += "," + input;
    }
    auto check = [&](Source source, unsigned id) {
      const auto& memory = source.memory_parameters;
      CHECK(memory.base == 3 && memory.scalar_inputs == inputs && memory.wide_inputs == wide);
      CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
      if (writer) {
        CHECK(source.store_bits == 64 && source.store_output == 4 && !source.store_input);
        CHECK(!source.load_result);
      } else {
        CHECK(source.load_result == 0 && source.load_bits == result_bits && !source.store_bits);
        CHECK(source.load_destination == destination);
      }
      const auto body = CompactMemoryText(source.text);
      CHECK(body.find("s.x0=") == std::string::npos);
      const auto scratch = body.find("s.x2=");
      if (!id) {
        CHECK(!source.addresses.Registers() && source.forwarded_addresses.Registers() == 8);
        CHECK(body.find((writer ? "" : "return") + name + "1(" + args + ");") != std::string::npos);
        CHECK(scratch == std::string::npos && body.find("s.x4=") == std::string::npos);
      } else {
        CHECK(scratch != std::string::npos && scratch == body.rfind("s.x2="));
        CHECK((body.find("input0") != std::string::npos) == bool(inputs & 1));
        CHECK((body.find("input1") != std::string::npos) == bool(inputs & 2));
        CHECK(body.find("input2") == std::string::npos);
        if (writer) {
          const auto output = body.find("s.x4=");
          const auto store = body.find("s.store_le<64>(");
          CHECK(body.find(';', scratch) < output && body.find(';', output) < store);
          CHECK(store != std::string::npos && body.rfind("s.store_le<") == store);
          CHECK(body.rfind("s.x4=") == output);
        } else {
          const auto load = body.find("s.load_le<64>(");
          CHECK(load != std::string::npos && load == body.rfind("s.load_le<"));
          CHECK(load < body.find(';', scratch) && body.find(';', scratch) < body.find("return"));
          if (destination == 0) CHECK(body.find("u32", load) < scratch);
          CHECK(body.find("return") != std::string::npos);
          if (guard) {
            const auto published = body.find(';', scratch);
            const auto select = body.find('?');
            CHECK(load < scratch && published < select && select != std::string::npos);
            CHECK(body.find("s.x2") == scratch && body.rfind("s.x2") == scratch);
            CHECK(body.find('+', select) != std::string::npos);
            CHECK(body.find('-', select) != std::string::npos);
            const auto start = scratch + std::string_view("s.x2=").size();
            const auto local = body.substr(start, published - start);
            CHECK(!local.empty() && body.find(local, select) != std::string::npos);
            const auto predicate = *guard == 2 ? local : "input" + std::to_string(*guard);
            CHECK(body.find(predicate, published) < select);
            CHECK(body.find("s.x" + std::to_string(*guard), published) == std::string::npos);
          }
        }
      }
      arm64::DefineFunction(source, id);
      CHECK(CompactMemoryText(source.text).find(type + name + std::to_string(id) + "(" +
                                                params + ")") != std::string::npos);
    };
    for (bool warm : {false, true}) {
      const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      auto at = [&](unsigned id) { return std::get<Source>(calls.Recover(id)); };
      if (warm) check(at(1), 1);
      check(at(0), 0);
      check(at(1), 1);
      check(at(0), 0);
    }
  };
  // ADD X0,X2,X0 and ADD W0,W2,W0 consume the original result register.
  chain(MemoryCode({load2, 0x8b000040u, ret}), 64, 1, 1);
  chain(MemoryCode({load2, 0x0b000040u, ret}), 32, 1, 0);
  // The first X2 version feeds the next one but never reaches the caller.
  chain(MemoryCode({load2, 0x8b000042u, 0x8b000040u, ret}), 64, 1, 1);
  // LDR X0,[X3]; ADD W2,W0,W1; SUB X0,X2,X0. Only W1 reaches entry.
  chain(MemoryCode({0xf9400060u, 0x0b010002u, 0xcb000040u, ret}), 64, 2, 0, 0);
  // LDR X2,[X3]; CBZ guard,taken; ADD W0,W2,W1; B join; taken: SUB X0,X2,X1; join: RET.
  auto diamond = [&](std::uint32_t guard, std::uint32_t subtract) {
    return MemoryCode({load2, guard, 0x0b010040u, 0x14000002u, subtract, ret});
  };
  constexpr auto sub_x = 0xcb010040u;
  constexpr auto sub_w = 0x4b010040u;  // SUB W0,W2,W1
  chain(diamond(0xb4000062u, sub_x), 64, 2, 2, 2, 2);  // CBZ X2 uses the loaded value.
  chain(diamond(0xb4000062u, sub_w), 32, 2, 0, 2, 2);
  // A guard-only input keeps its own width independently of the result.
  chain(diamond(0xb4000065u, sub_w), 32, 34, 32, 2, 5);  // CBZ X5
  chain(diamond(0x34000065u, sub_x), 64, 34, 2, 2, 5);   // CBZ W5
  // The loaded X0 is the predicate, both arms define X2, and only the
  // shared ADD returns X0. The intermediate X0 cannot become an argument.
  chain(MemoryCode({0xf9400060u, 0xb4000060u, 0x0b010002u, 0x14000002u,
                    0xcb010002u, 0x8b010040u, ret}), 64, 2, 2, 0);

  chain(MemoryCode({add2, sub4, store4, ret}), 0, 3, 3);
  // ADD X2,X2,#1 replaces the first X2 before the faulting store.
  chain(MemoryCode({add2, 0x91000442u, sub4, store4, ret}), 0, 3, 3);

  auto reject = [&](Bytes bytes) {
    const auto source = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
    CHECK(!source.load_result && !source.store_bits);
  };
  reject(diamond(0xb4000068u, sub_x));  // CBZ X8 is outside the ABI input slots.
  // A second observable load between the join and return precludes a
  // single-access signature. Both reads and the final X0 write must survive.
  const auto extra_load = MemoryCode({load2, 0xb4000062u, 0x0b010040u, 0x14000002u,
                                      sub_x, 0xf9400465u, ret});
  const auto fallback = std::get<Source>(native::Recover<abi::Aapcs64>(extra_load, target));
  CHECK(!fallback.load_result && !fallback.store_bits);
  const auto text = CompactMemoryText(fallback.text);
  const auto first = text.find("record3.field_0.load_le(s)");
  const auto last = text.find("record3.field_8.load_le(s)");
  CHECK(text.find("GuestField<64>field_0;") < first && text.find("GuestField<64>field_8;") < first);
  CHECK(first < text.find("s.x0=") && text.find("s.x0=") < last && last != std::string::npos);
  constexpr auto side = 0x910004c5u;  // ADD X5,X6,#1
  reject(MemoryCode({load2, side, 0x8b000040u, ret}));
  reject(MemoryCode({add2, side, sub4, store4, ret}));
  reject(MemoryCode({add2, 0x91002063u, sub4, store4, ret}));  // ADD X3,X3,#8
  reject(MemoryCode({add2, sub4, store4, store4, ret}));
}

void TestEntryScalarFields() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto recover = [&](std::initializer_list<std::uint32_t> words) {
    const auto bytes = MemoryCode(words);
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto read = 0x39801060u;   // LDRSB X0,[X3,#4]
  constexpr auto write = 0x39001061u;  // STRB W1,[X3,#4]
  const auto single = recover({read, write, ret});
  CHECK(single.scalar_fields == 8 && single.address_fields.empty() &&
        single.field_extensions.empty() && single.field_updates.empty());
  CHECK(single.parameter_layouts.size() == 1);
  const auto& layout = single.parameter_layouts.front();
  const AddressMembers expected{{4, 8, true, true, {.sign_to_64 = true}}};
  CHECK(layout.base == 3 && !layout.displacement && !layout.index.width &&
        layout.members && *layout.members == expected);
  const auto text = CompactMemoryText(single.text);
  const auto view = text.find("constabcd::native::GuestField<8>field3{address3+4ull};");
  const auto load = text.find("field3.load_signed_le<64>(s)");
  const auto publish = text.find("s.x0=result;");
  const auto store = text.find("field3.store_le(s,");
  CHECK(view < load && load < publish && publish < store && store != std::string::npos);
  CHECK(text.find(".load_") == text.rfind(".load_") && text.find(".store_") == text.rfind(".store_"));
  CHECK(!single.adapter_commits_result && text.find("returnresult;") > store &&
        text.find("returnresult;") != std::string::npos);

  // The post-index store uses the old X3. Only its success advances X3.
  const auto post = recover({0xb9400060u, 0xb8004461u, ret});  // LDR W0,[X3]; STR W1,[X3],#4
  CHECK(post.scalar_fields == 8 && post.address_fields.empty() && post.field_updates.empty());
  const auto body = CompactMemoryText(post.text);
  const auto access = body.find("field3.store_le(s,");
  const auto advance = body.find("s.x3=address3+4ull;");
  CHECK(body.find("constabcd::native::GuestField<32>field3{address3};") < body.find("field3.load_le(s)") &&
        body.find("field3.load_le(s)") < access && access < advance && advance != std::string::npos);
  CHECK(advance == body.find("s.x3=") && advance == body.rfind("s.x3="));

  auto reject = [&](std::initializer_list<std::uint32_t> words) {
    const auto source = recover(words);
    CHECK(!source.scalar_fields && source.address_fields.empty());
    CHECK(source.text.find("GuestField<") == std::string::npos);
  };
  reject({read, ret});
  reject({write, ret});
  for (const bool reading : {false, true}) {
    const auto repeated = reading ? recover({read, read, ret}) : recover({write, write, ret});
    CHECK(repeated.scalar_fields == 8 && repeated.address_fields.empty());
    CHECK(repeated.parameter_layouts.size() == 1);
    const auto& members = repeated.parameter_layouts.front().members;
    CHECK(members && members->size() == 1);
    CHECK(members->front().read == reading && members->front().write == !reading);
    const auto code = CompactMemoryText(repeated.text);
    const auto transfer = reading ? "field3.load_signed_le<64>(s)" : "field3.store_le(s,";
    const auto first = code.find(transfer);
    const auto second = code.rfind(transfer);
    CHECK(code.find("GuestField<8>field3{address3+4ull};") < first && first < second);
    CHECK(code.find(transfer, first + 1) == second);
  }
  reject({read, 0xb9000461u, ret});           // STR W1,[X3,#4] overlaps the byte.
  reject({read, 0x39001081u, ret});           // STRB W1,[X4,#4] has a different origin.
  const auto prior = recover({0x385ff060u, 0x381ff061u, ret});  // LDURB/STURB at X3 - 1.
  CHECK(prior.scalar_fields == 8 && prior.address_fields.empty());
  const auto code = CompactMemoryText(prior.text);
  const auto prior_load = code.find("field3.load_le(s)");
  const auto prior_store = code.find("field3.store_le(s,");
  CHECK(code.find("GuestField<8>field3{address3-1ull};") < prior_load &&
        prior_load < prior_store && prior_store != std::string::npos);
  reject({0x385ff060u, 0x381fe061u, ret});    // STURB at X3 - 2.
  reject({0x385ff060u, 0x781ff061u, ret});    // STURH overlaps the byte.
}

void TestLoadedScalarArrays() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto recover = [&](std::initializer_list<std::uint32_t> words) {
    const auto bytes = MemoryCode(words);
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  constexpr auto pointer = 0xf9400403u;  // LDR X3,[X0,#8]
  constexpr auto indexed = 0xb8647860u;  // LDR W0,[X3,X4,LSL #2]
  constexpr auto scaled = 0x8b040c65u;   // ADD X5,X3,X4,LSL #3
  constexpr auto wide = 0xf94000a0u;     // LDR X0,[X5]
  constexpr auto word = 0xb94000a0u;     // LDR W0,[X5]
  constexpr auto ret = 0xd65f03c0u;
  // A computed base need not identify a persistent pointee. Its current
  // value still admits a natural subscript without publishing a layout.
  constexpr auto advance = 0x8b020063u;  // ADD X3,X3,X2
  const auto local = recover({pointer, advance, 0xb8645860u, ret});  // UXTW #2
  CHECK(local.uses_local_address_array && local.pointee_layouts.empty() && !local.address_arrays);
  CHECK(CompactMemoryText(local.text).find("AddressArray<4>{value2}[(u64(input4)&4294967295ull)]") !=
        std::string::npos);
  const auto negative = recover({pointer, advance, 0xb864d860u, ret});  // SXTW #2
  CHECK(CompactMemoryText(negative.text).find("AddressArray<4>{value2}[u64(int(u64(input4)))]") !=
        std::string::npos);
  const auto store = recover({pointer, advance, 0xb8245861u, ret});
  CHECK(CompactMemoryText(store.text).find("s.store_le<32>(abcd::native::AddressArray<4>{value2}[") !=
        std::string::npos);
  const auto unscaled = recover({pointer, advance, 0xb8644860u, ret});  // UXTW, byte offset
  CHECK(!unscaled.uses_local_address_array && unscaled.text.find("AddressArray<") == std::string::npos);

  const auto direct = recover({pointer, indexed, ret});
  CHECK(direct.pointee_layouts.size() == 1 && direct.pointee_layouts.front().stride == 4);
  const auto body = CompactMemoryText(direct.text);
  const auto view = body.find("constabcd::native::GuestArray<32>elements1{loaded_address1};");
  const auto index = body.find("elements1[");
  const auto read = body.find("].load_le(s)");
  CHECK(body.find("constu64loaded_address1=") < view && view < index &&
        index < read && read != std::string::npos && index == body.rfind("elements1["));
  CHECK(body.find("s.load_le<32>(") == std::string::npos);

  const auto computed = recover({pointer, scaled, wide, ret});
  CHECK(computed.pointee_layouts.size() == 1 && computed.pointee_layouts.front().stride == 8);
  const auto text = CompactMemoryText(computed.text);
  const auto address = text.find("constautoitem2=elements1[");
  const auto extract = text.find("s.x5=item2.address;");
  const auto load = text.find("item2.load_le(s)");
  CHECK(text.find("constabcd::native::GuestArray<64>elements1{loaded_address1};") < address &&
        address < extract && extract < load && load != std::string::npos &&
        text.find("elements1[") == text.rfind("elements1["));

  // A partial element cannot give the loaded pointer a scalar array view.
  const auto partial = recover({pointer, scaled, word, ret});
  CHECK(partial.local_dereferences.size() == 1 && partial.pointee_layouts.size() == 1);
  const auto& layout = partial.pointee_layouts.front();
  CHECK(layout.stride == 8 && layout.LeadingFieldBits() == 32 && !layout.ScalarElementBits());
  CHECK(partial.text.find("GuestArray<") == std::string::npos &&
        partial.text.find("AddressArray<8, abcd::native::GuestField<32>>") != std::string::npos &&
        partial.text.find("item2.load_le(s)") != std::string::npos);
  const auto entry = recover({indexed, ret});
  CHECK(entry.local_dereferences.empty() && entry.pointee_layouts.empty());
  CHECK(entry.address_arrays == 8 && entry.text.find("array3[index4].load_le(s)") != std::string::npos);
  CheckEntryLoad(entry.text, 32, true);

  // STRH W1 followed by LDRSH W0/X0. The subscript selects a halfword
  // regardless of which width the signed result is extended to.
  constexpr auto put_half = 0x78227861u;  // STRH W1,[X3,X2,LSL #1]
  for (bool narrow : {false, true}) {
    const auto get_half = narrow ? 0x78e27860u : 0x78a27860u;
    const auto source = recover({put_half, get_half, ret});
    CHECK(source.address_arrays == 8 && source.address_fields.empty() &&
          source.indexed_accesses.size() == 2 && source.field_extensions.empty());
    for (const auto& access : source.indexed_accesses) {
      CHECK(access.base == 3 && access.element_bits == 16 && !access.displacement);
      CHECK(access.index.input == 2 && access.index.width == 64 && access.index.coefficient == 2);
    }
    const auto& code = source.text;
    const auto declaration = code.find("const abcd::native::GuestArray<16> array3{address3};");
    const auto select = code.find("const auto element3 = array3[index2];");
    const auto store = code.find("element3.store_le(s, ");
    const auto reload = code.find(narrow ? "element3.load_signed_le<32>(s)"
                                         : "element3.load_signed_le<64>(s)");
    CHECK(declaration < select && select < store && store < reload && reload != std::string::npos);
    CHECK(code.find("array3[") == code.rfind("array3["));
    CHECK(code.find(".store_le") == code.rfind(".store_le") && code.find(".load_") == code.rfind(".load_"));
  }

  // Both transfers use the upper half of an element. The address is
  // expressed once relative to the element, not once per instruction.
  constexpr auto step16 = 0x8b021068u;  // ADD X8,X3,X2,LSL #4
  // Reload the base and index separately. The element address must use
  // both actual reloads, even if the field itself has a parameter view.
  auto reload = [&](std::uint32_t operation, std::uint32_t consumer) {
    return CompactMemoryText(recover({
        0xd10043ffu,  // SUB SP,SP,#16
        0xf90007e0u,  // STR X0,[SP,#8]
        0xb90007e1u,  // STR W1,[SP,#4]
        0xf94007e8u,  // LDR X8,[SP,#8]
        0xb94007e9u,  // LDR W9,[SP,#4]
        operation, consumer, 0x910043ffu, ret}).text);
  };
  constexpr auto select = 0x8b091108u;  // ADD X8,X8,X9,LSL #4
  constexpr auto read_field = 0xf9400500u;  // LDR X0,[X8,#8]
  const auto reloaded = reload(select, read_field);
  CHECK(reloaded.find("AddressArray<16>{stack_8_value4}[stack_12_value5]") != std::string::npos);
  const auto smaller = reload(0x8b090d08u, 0xf9400100u);  // LSL #3, LDR X0,[X8]
  CHECK(smaller.find("AddressArray<8>{stack_8_value4}[stack_12_value5]") != std::string::npos);
  const auto flagged = reload(0xab091108u, read_field);  // ADDS
  CHECK(flagged.find("add_flags(") != std::string::npos &&
        flagged.find("AddressArray<16>{") == std::string::npos);
  const auto integer = reload(select, 0xaa0803e0u);  // MOV X0,X8
  CHECK(integer.find("AddressArray<") == std::string::npos);
  // The transfer consumes the old address, even after the register
  // containing the index has been overwritten. Replacing the base itself
  // kills the proof. Neither case requires a second register walk.
  auto separated = [&](std::uint32_t overwrite) {
    return CompactMemoryText(recover({0xd10043ffu, 0xf90007e0u, 0xb90007e1u,
                                      0xf94007e8u, 0xb94007e9u, select, overwrite,
                                      read_field, 0x910043ffu, ret}).text);
  };
  const auto preserved = separated(0xd28000e9u);  // MOV X9,#7
  const auto subscript = preserved.find("AddressArray<16>{stack_8_value4}[stack_12_value5]");
  CHECK(subscript != std::string::npos && subscript < preserved.find("s.x9=7ull;"));
  const auto killed = separated(0xaa0203e8u);  // MOV X8,X2
  CHECK(killed.find("AddressArray<16>{") == std::string::npos);
  // Only the index register changes on the two arms. The address must
  // still be captured once before the branch and the load after it.
  const auto diamond = CompactMemoryText(recover({
      0xd10043ffu, 0xf90007e0u, 0xb90007e1u, 0xf94007e8u, 0xb94007e9u, select,
      0xb4000062u,  // CBZ X2,.+12
      0xd2800129u,  // MOV X9,#9
      0x14000002u,  // B .+8
      0xd28000e9u,  // MOV X9,#7
      read_field, 0x910043ffu, ret}).text);
  const auto captured = diamond.find("AddressArray<16>{stack_8_value4}[stack_12_value5]");
  const auto branch = diamond.find("if(");
  const auto field_read = diamond.find("array0[index1].field_8.load_le(s)");
  CHECK(captured < branch && branch < field_read && field_read != std::string::npos);
  CHECK(captured == diamond.rfind("AddressArray<16>{"));
  const auto copied_base = CompactMemoryText(recover({
      0xd10043ffu, 0xf90007e0u, 0xb90007e1u, 0xf94007e8u, 0xb94007e9u, select,
      0xaa0803eau,  // MOV X10,X8
      0xd28000e8u,  // MOV X8,#7
      0xf9400540u,  // LDR X0,[X10,#8]
      0x910043ffu, ret}).text);
  CHECK(copied_base.find("AddressArray<16>{stack_8_value4}[stack_12_value5]") != std::string::npos);
  constexpr auto step32 = 0x8b021468u;  // ADD X8,X3,X2,LSL #5
  constexpr auto put = 0xf9000501u;     // STR X1,[X8,#8]
  constexpr auto get = 0xf9400500u;     // LDR X0,[X8,#8]
  const auto interior = recover({step16, put, get, ret});
  CHECK(interior.address_arrays == 8 && interior.strided_fields == 8 && !interior.scalar_arrays);
  const auto first = interior.text.find("element3.field_8.store_le(s, ");
  const auto second = interior.text.find("element3.field_8.load_le(s)");
  CHECK(interior.text.find("const auto element3 = array3[index2];") < first &&
        interior.text.find("array3[") == interior.text.rfind("array3["));
  CHECK(interior.text.find("GuestField<64> field_8{address + 8ull};") < first &&
        first < second && second != std::string::npos);
  const auto mismatch = recover({step16, put, step32, get, step16, put, ret});
  CHECK(!mismatch.address_arrays && !mismatch.strided_fields && !mismatch.scalar_arrays);
  CHECK(mismatch.text.find("array3[") == std::string::npos);

  // A natural word access in between two halfword stores invalidates
  // the entire base, even when the last width matches the first.
  const auto mixed = recover({put_half, 0xb8627860u, put_half, ret});
  CHECK(mixed.indexed_accesses.size() == 3 && !mixed.address_arrays && mixed.address_fields.empty());
  CHECK(mixed.text.find("GuestArray<") == std::string::npos);
  const auto middle = mixed.text.find("s.load_le<32>(");
  const auto last = mixed.text.rfind("s.store_le<16>(");
  CHECK(mixed.text.find("s.store_le<16>(") < middle && middle < last && last != std::string::npos);
}

void TestConsecutiveMemoryReads() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto load0 = 0xf9400060u;  // LDR X0,[X3]
  constexpr auto load2 = 0xf9400062u;  // LDR X2,[X3]
  constexpr auto word1 = 0xb9400861u;  // LDR W1,[X3,#8]
  constexpr auto add = 0x8b010040u;    // ADD X0,X2,X1
  auto recover = [&](Bytes bytes) {
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  struct Read {
    unsigned reg, bits;
    std::optional<unsigned> field{};
  };
  auto reader = [&](Bytes bytes, std::initializer_list<Read> reads, unsigned result,
                    unsigned inputs = 0, unsigned wide = 0) {
    auto source = recover(bytes);
    CHECK(source.load_result == 0 && source.load_bits == result);
    CHECK(source.load_destination == reads.begin()->reg && !source.store_bits);
    CHECK(source.addresses.reads == 8 && !source.addresses.writes && !source.addresses.indexed);
    CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
    const auto& params = source.memory_parameters;
    CHECK(params.base == 3 && !params.index_width);
    CHECK(params.scalar_inputs == inputs && params.wide_inputs == wide);
    const auto body = CompactMemoryText(source.text);
    CHECK(body.find("address3") != std::string::npos && body.find("s.x3") == std::string::npos);
    std::size_t cursor = 0;
    auto next_load = [&](std::size_t start) {
      return std::min(body.find("s.load_le<", start), body.find(".load_le(s)", start));
    };
    for (auto [reg, bits, field] : reads) {
      const auto read = next_load(cursor);
      CHECK(read != std::string::npos);
      if (field) {
        const auto name = "field_" + std::to_string(*field);
        CHECK(body.find("abcd::native::GuestField<" + std::to_string(bits) + ">" + name + ";") < read);
        const auto receiver = "record3." + name;
        CHECK(read >= receiver.size() && body.find(receiver + ".load_le(s)", cursor) == read - receiver.size());
      } else {
        CHECK(source.scalar_fields == 8 && source.address_fields.empty());
        CHECK(body.find("GuestField<" + std::to_string(bits) + ">field3{address3};") < read);
        const std::string receiver = "field3";
        CHECK(read >= receiver.size() &&
              body.find(receiver + ".load_le(s)", cursor) == read - receiver.size());
      }
      const auto next = next_load(read + 1);
      // A later fault must observe every successful read, even an X0
      // subsequently replaced by the value returned through the adapter.
      const auto publish = body.find("s.x" + std::to_string(reg) + "=", cursor);
      const auto committed = body.find(';', publish);
      CHECK(read < committed && committed < next);
      cursor = read + 1;
    }
    CHECK(next_load(cursor) == std::string::npos);
    CHECK(body.find("return", cursor) != std::string::npos);
    arm64::DefineFunction(source, 1);
    std::string signature = result == 64 ? "u64" : "u32";
    signature += "read_1(RegisterState&s,constu64address3";
    std::string arguments = "s.x0=read_1(s,s.x3";
    for (unsigned reg = 0; reg < 8; ++reg) {
      if (!(inputs & (1u << reg))) continue;
      const auto slot = std::to_string(reg);
      const bool full = wide & (1u << reg);
      signature += (full ? ",constu64input" : ",constu32input") + slot;
      arguments += full ? ",s.x" + slot : ",u32(s.x" + slot + ")";
    }
    const auto definition = CompactMemoryText(source.text);
    CHECK(definition.find(signature + ")") != std::string::npos);
    CHECK(definition.find(arguments + ");") != std::string::npos);
    return body;
  };

  // Two loads feed ADD. Even identical addresses require two actual reads.
  const auto same = reader(MemoryCode({load2, 0xf9400061u, add, ret}), {{2, 64}, {1, 64}}, 64);
  CHECK(same.find('+', same.rfind("field3.load_le(s)")) != std::string::npos);
  // LDR X0; LDR W1; LDR X2,[X3,#16]; ADD X0,X0,X1; ADD X0,X0,X2.
  const auto triple = reader(MemoryCode({load0, word1, 0xf9400862u, 0x8b010000u, 0x8b020000u, ret}),
                             {{0, 64, 0}, {1, 32, 8}, {2, 64, 16}}, 64);
  CHECK(triple.find("s.x0=") == triple.rfind("s.x0="));
  // CBZ X4 selects ADD or SUB on the loaded pair. Both arms feed ADD W0,W0,W5.
  const auto joined = reader(MemoryCode({load2, word1, 0xb4000064u, 0x0b010040u,
                                         0x14000002u, 0x4b010040u, 0x0b050000u, ret}),
                             {{2, 64, 0}, {1, 32, 8}}, 32, 0x30, 0x10);
  CHECK(joined.rfind(".load_le(s)") < joined.find("input4"));
  CHECK(joined.find("input4") < joined.rfind("input5"));
  CHECK(joined.rfind("input5") != std::string::npos);
  CHECK(joined.find('-') != std::string::npos && joined.find('+') != std::string::npos);

  auto reject = [&](Bytes bytes) {
    const auto source = recover(bytes);
    CHECK(!source.load_result && !source.store_bits);
    return CompactMemoryText(source.text);
  };
  reject(MemoryCode({load2, 0xf9400081u, add, ret}));  // Second base is X4.
  reject(MemoryCode({0xf9400063u, word1, 0x8b010060u, ret}));  // LDR X3,[X3] changes the base.
  reject(MemoryCode({load2, word1, add, 0xb5ffffc4u, ret}));  // CBNZ X4 back to LDR W1.
  reject(MemoryCode({load2, 0xf8408461u, add, ret}));  // LDR X1,[X3],#8
  const auto extra = reject(MemoryCode({load2, word1, 0xf9400865u, add, ret}));  // Unused X5.
  CHECK(extra.find("record3.field_0.load_le(s)") < extra.find("record3.field_8.load_le(s)"));
  CHECK(extra.find("record3.field_8.load_le(s)") < extra.find("record3.field_16.load_le(s)"));
  CHECK(extra.find("record3.field_16.load_le(s)") != std::string::npos);
  const auto copy = reject(MemoryCode({load2, word1, add, 0xf9000860u, ret}));
  CHECK(copy.rfind(".load_le(s)") < copy.find("record3.field_16.store_le(s,"));
  CHECK(copy.find("record3.field_16.store_le(s,") != std::string::npos);
}

void TestOneSidedMemoryUpdates() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto load = 0xf9400060u;   // LDR X0,[X3]
  constexpr auto store = 0xf9000062u;  // STR X2,[X3]
  constexpr auto add0 = 0x0b010000u;   // ADD W0,W0,W1
  constexpr auto add2 = 0x0b010042u;   // ADD W2,W2,W1
  constexpr auto skip = 0xb4000040u;   // CBZ X0,+8
  constexpr auto outer = 0xb4000060u;  // CBZ X0,+12
  constexpr auto inner = 0x34000045u;  // CBZ W5,+8
  constexpr auto ret = 0xd65f03c0u;
  auto recover = [&](Bytes bytes) {
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  auto check = [&](Bytes bytes, bool writer, bool nested) {
    auto source = recover(bytes);
    const auto& params = source.memory_parameters;
    CHECK(params.base == 3 && !params.index_width);
    CHECK(params.scalar_inputs == ((writer ? 7u : 2u) | (nested ? 1u << 5 : 0u)));
    CHECK(params.wide_inputs == (writer ? 5u : 0u));
    CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
    const auto body = CompactMemoryText(source.text);
    const auto guard = body.find("if(");
    const auto add = body.find('+', guard);
    CHECK(guard < add && add != std::string::npos && body.find('?') == std::string::npos);
    CHECK(body.find("input1", guard) < body.find(';', add));
    if (nested) CHECK(body.find("input5", guard) < add);
    CHECK(body.find("s.x0") == std::string::npos);

    // Both paths must reach the same 64-bit local. Only the update truncates.
    const auto declaration = body.find("u64");
    CHECK(declaration < guard);
    const auto begin = declaration + 3;
    const auto end = body.find_first_of(";=", begin);
    CHECK(begin < end && end < guard);
    const auto local = body.substr(begin, end - begin);
    // Start after the predicate so "value == 0" is never an assignment.
    const auto update = body.find(local + "=", body.find('{', guard));
    CHECK(update < add && body.find("u32(" + local + ")", update) < add);
    const auto close = body.find('}', add);
    CHECK(close != std::string::npos);
    if (writer) {
      CHECK(source.store_bits == 64 && source.store_output == 2 && !source.store_input);
      CHECK(!source.load_result && source.addresses.writes == 8);
      CHECK(body.find(local + "=input2;") < guard && body.find("input0", guard) < add);
      const auto effect = body.find("s.store_le<64>(");
      CHECK(close < effect && effect != std::string::npos && effect == body.rfind("s.store_le<"));
      const auto publish = body.find("s.x2=");
      CHECK(add < publish && body.find(';', publish) < effect && publish == body.rfind("s.x2="));
      CHECK(body.find("s.x2") == publish && body.find(local, effect) != std::string::npos);
    } else {
      CHECK(source.load_result == 0 && source.load_destination == 0 && source.load_bits == 64);
      CHECK(!source.store_bits && source.addresses.reads == 8);
      const auto read = body.find("s.load_le<64>(");
      CHECK(read < guard && read == body.rfind("s.load_le<"));
      CHECK(body.find(local + "=s.load_le<64>(") < guard && body.find(local, guard) < update);
      CHECK(body.find("return" + local + ";", close) != std::string::npos);
    }
    arm64::DefineFunction(source, 1);
    std::string signature = writer ? "voidwrite_1(RegisterState&s,constu64address3,constu64input0,"
                                     "constu32input1,constu64input2"
                                   : "u64read_1(RegisterState&s,constu64address3,constu32input1";
    signature += nested ? ",constu32input5)" : ")";
    CHECK(CompactMemoryText(source.text).find(signature) != std::string::npos);
  };
  check(MemoryCode({load, skip, add0, ret}), false, false);
  check(MemoryCode({skip, add2, store, ret}), true, false);
  // Both guards bypass the same assignment and share the return or store.
  check(MemoryCode({load, outer, inner, add0, ret}), false, true);
  check(MemoryCode({outer, inner, add2, store, ret}), true, true);

  constexpr auto external = 0xb4000048u;  // CBZ X8,+8
  CHECK(!recover(MemoryCode({load, external, add0, ret})).load_result);
  CHECK(!recover(MemoryCode({external, add2, store, ret})).store_bits);
  const auto reader = recover(MemoryCode({load, skip, add0, 0xf9400465u, ret}));  // LDR X5,[X3,#8]
  const auto writer = recover(MemoryCode({skip, add2, store, 0xf9000462u, ret}));  // STR X2,[X3,#8]
  CHECK(!reader.load_result && !writer.store_bits);
  for (const auto* source : {&reader, &writer}) {
    CHECK(source->address_fields.size() == 2);
    CHECK(source->address_fields[0].bits == 64 && source->address_fields[1].bits == 64);
    const std::string method = source == &reader ? ".load_le(s)" : ".store_le(s,";
    const auto second = source->text.find("record3.field_8" + method);
    CHECK(source->text.find("record3.field_0" + method) < second && second != std::string::npos);
  }
}

void TestMemoryLoops() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto load = 0xf9400060u;   // LDR X0,[X3]
  constexpr auto store = 0xf9000062u;  // STR X2,[X3]
  constexpr auto done = 0xb4000081u;   // CBZ X1,+16
  constexpr auto add0 = 0x0b020000u;   // ADD W0,W0,W2
  constexpr auto add2 = 0x0b000042u;   // ADD W2,W2,W0
  constexpr auto dec = 0xd1000421u;    // SUB X1,X1,#1
  constexpr auto back = 0x17fffffdu;   // B -12
  constexpr auto ret = 0xd65f03c0u;
  auto recover = [&](Bytes bytes) {
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  auto check = [&](Bytes bytes, bool writer, bool post_test, bool nested) {
    auto source = recover(bytes);
    const auto& params = source.memory_parameters;
    CHECK(params.base == 3 && !params.index_width);
    CHECK(params.scalar_inputs == (writer ? 7 : 6));
    CHECK(params.wide_inputs == (writer || post_test ? 6 : 2));
    CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
    const auto body = CompactMemoryText(source.text);
    const auto guard = body.find("while(");
    const auto loop = post_test ? body.find("do{") : guard;
    CHECK(loop != std::string::npos && guard != std::string::npos);
    CHECK(body.find("goto") == std::string::npos && body.find("s.x0") == std::string::npos);
    const auto add = body.find('+', loop);
    const auto sub = body.find('-', loop);
    CHECK(loop < add && add < sub && sub != std::string::npos);
    CHECK(post_test ? sub < guard : guard < add);
    const auto close = post_test ? body.find(';', guard) : body.find('}', sub);
    CHECK(close != std::string::npos);
    if (nested) {
      const auto branch = body.find("if(", loop);
      CHECK(branch < add && body.find("input2", branch) < add);
    }

    // Both the predicate and decrement use the same loop-carried counter.
    const auto init = body.find("=input1;");
    CHECK(init < loop);
    const auto declaration = body.rfind("u64", init);
    CHECK(declaration < init);
    const auto counter = body.substr(declaration + 3, init - declaration - 3);
    CHECK(!counter.empty() && body.find(counter, guard) < body.find(')', guard));
    CHECK(body.find(counter + "=", add) < sub && body.find(counter + "-", add) < close);
    CHECK(body.find("s.x1=", sub) != std::string::npos);

    // A zero trip count bypasses the W update without truncating the initial X value.
    const auto initial = body.find(writer ? "=input2;" : "=s.load_le<64>(");
    CHECK(initial < loop);
    const auto boundary = body.find_last_of(";{}", initial);
    const auto start = boundary == std::string::npos ? 0 : boundary + 1;
    auto value = body.substr(start, initial - start);
    if (value.starts_with("u64")) value.erase(0, 3);
    CHECK(!value.empty() && body.find("u64" + value) < loop);
    CHECK(body.find(value + "=", loop) < add);
    if (!post_test) CHECK(body.find("u32(" + value + ")", loop) < add);
    if (writer) {
      CHECK(source.store_output == 2 && source.store_bits == 64 && !source.store_input);
      CHECK(source.addresses.writes == 8 && !source.load_result);
      const auto effect = body.find("s.store_le<64>(");
      CHECK(close < effect && effect != std::string::npos && effect == body.rfind("s.store_le<"));
      CHECK(body.find("s.x2=", add) < effect && body.find("s.x1=", sub) < effect);
      CHECK(body.find(value, effect) != std::string::npos);
    } else {
      CHECK(source.load_destination == 0 && source.load_result == 0 && source.load_bits == 64);
      CHECK(source.addresses.reads == 8 && !source.store_bits);
      CHECK(body.find("s.load_le<") == initial + 1 && body.rfind("s.load_le<") == initial + 1);
      CHECK(body.find("return" + value + ";", close) != std::string::npos);
    }
    arm64::DefineFunction(source, 1);
    const auto signature = writer
        ? "voidwrite_1(RegisterState&s,constu64address3,constu32input0,constu64input1,constu64input2)"
        : post_test ? "u64read_1(RegisterState&s,constu64address3,constu64input1,constu64input2)"
                    : "u64read_1(RegisterState&s,constu64address3,constu64input1,constu32input2)";
    CHECK(CompactMemoryText(source.text).find(signature) != std::string::npos);
  };
  check(MemoryCode({load, done, add0, dec, back, ret}), false, false, false);
  check(MemoryCode({done, add2, dec, back, store, ret}), true, false, false);
  // ADD X0,X0,X2; SUB X1,X1,#1; CBNZ X1,-8 tests the updated counter.
  check(MemoryCode({load, 0x8b020000u, dec, 0xb5ffffc1u, ret}), false, true, false);
  // CBZ W2 skips just the addition. Both paths decrement X1 and loop.
  check(MemoryCode({load, 0xb40000a1u, 0x34000042u, add0, dec, 0x17fffffcu, ret}),
        false, false, true);

  // A single static access can still execute repeatedly when it lies on the backedge.
  constexpr auto repeat = 0xb5ffffa1u;  // CBNZ X1,-12
  CHECK(!recover(MemoryCode({load, add0, dec, repeat, ret})).load_result);
  CHECK(!recover(MemoryCode({add2, store, dec, repeat, ret})).store_bits);
  CHECK(!recover(MemoryCode({load, done, 0x0b080000u, dec, back, ret})).load_result);  // W8
  CHECK(!recover(MemoryCode({done, 0x0b080042u, dec, back, store, ret})).store_bits);
}

void TestScheduledMemoryJoins() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  // Each branch runs one calculation and jumps backwards to the join.
  // Every instruction is reachable but the CFG has no cycle.
  auto check = [&](Bytes code, bool writer) {
    native::Flow flow;
    CHECK(!native::DecodeFlow(code, target.decode, flow));
    const auto layout = native::PlanControl(flow.graph);
    CHECK(!layout.ranges.empty());
    const auto source = std::get<Source>(native::Recover<abi::Aapcs64>(code, target));
    CHECK(source.memory_parameters.base == 3);
    CHECK(source.memory_parameters.scalar_inputs == (writer ? 3 : 6));
    CHECK(source.memory_parameters.wide_inputs == source.memory_parameters.scalar_inputs);
    const auto body = CompactMemoryText(source.text);
    CHECK(body.find("goto") == std::string::npos && body.find("while") == std::string::npos);
    const auto guard = body.find("if(");
    const auto second = body.find("else", guard);
    const auto join = body.find("+1ull", second);
    CHECK(guard < second && second < join && join != std::string::npos);
    if (writer) {
      CHECK(source.store_bits == 64 && !source.load_result);
      CHECK(join < body.find("s.x1=") && body.find("s.x1=") < body.find("s.store_le<64>("));
      CHECK(body.find("s.store_le<64>(") != std::string::npos);
    } else {
      CHECK(source.load_result == 0 && source.load_bits == 64);
      CHECK(body.find("s.load_le<64>(") < guard && body.find("s.x") == std::string::npos);
    }
  };
  check(MemoryCode({0xf9400060, 0xb4000081, 0x14000005, 0x91000400, 0x14000005,
                    0x0b020000, 0x17fffffd, 0xcb020000, 0x17fffffb, 0xd65f03c0}), false);
  check(MemoryCode({0xb4000080, 0x14000005, 0x91000441, 0x14000005, 0x0b000022,
                    0x17fffffd, 0xcb000022, 0x17fffffb, 0xf9000061, 0xd65f03c0}), true);
}

void TestMemoryReturns() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto load = 0xf9400060u;  // LDR X0,[X3]
  constexpr auto guard = 0xb4000061u;  // CBZ X1,+12
  constexpr auto add = 0x0b020000u;  // ADD W0,W0,W2
  constexpr auto sub_x = 0xcb020000u;  // SUB X0,X0,X2
  constexpr auto sub_w = 0x4b020000u;  // SUB W0,W0,W2
  constexpr auto ret = 0xd65f03c0u;
  auto recover = [&](Bytes bytes) {
    return std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
  };
  auto reader = [&](Bytes bytes, unsigned bits, unsigned wide, bool bypass) {
    auto source = recover(bytes);
    CHECK(source.load_destination == 0 && source.load_result == 0 && source.load_bits == bits);
    CHECK(source.addresses.reads == 8 && !source.addresses.writes && !source.store_bits);
    CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
    const auto& params = source.memory_parameters;
    CHECK(params.base == 3 && !params.index_width && params.scalar_inputs == 6);
    CHECK(params.wide_inputs == wide);
    const auto body = CompactMemoryText(source.text);
    const auto read = body.find("s.load_le<64>(");
    CHECK(read < body.find("input1") && body.find("input1") != std::string::npos);
    CHECK(read == body.find("s.load_le<") && read == body.rfind("s.load_le<"));
    CHECK(body.find("input2") != std::string::npos && body.find("s.x") == std::string::npos);
    CHECK(body.find("return") != body.rfind("return"));

    // Check each definition against the returned operand, regardless of the
    // order in which the two arms are laid out or the local names assigned.
    auto returned = [&](std::size_t operation, unsigned width) {
      CHECK(operation != std::string::npos);
      const auto assignment = body.rfind('=', operation);
      const auto type = width == 32 ? "u32" : "u64";
      const auto start = body.rfind("value", assignment);
      CHECK(start < assignment && assignment < operation);
      const auto local = body.substr(start, assignment - start);
      CHECK(body.find(type + local) < assignment);
      const auto operand = width == bits ? local : "u64(" + local + ")";
      CHECK(body.find("return" + operand + ";", operation) != std::string::npos);
      return local;
    };
    const auto sum = returned(body.find('+', read), 32);
    const auto other = bypass ? returned(read, 64) : returned(body.find('-', read), bits);
    CHECK(sum != other);

    arm64::DefineFunction(source, 1);
    std::string signature = bits == 32 ? "u32" : "u64";
    signature += "read_1(RegisterState&s,constu64address3,constu64input1,";
    signature += (wide & 4) ? "constu64input2)" : "constu32input2)";
    CHECK(CompactMemoryText(source.text).find(signature) != std::string::npos);
  };
  // The bypass RET returns the full load. Only the ADD exit needs zero extension.
  reader(MemoryCode({load, guard, add, ret, ret}), 64, 2, true);
  reader(MemoryCode({load, guard, add, ret, sub_x, ret}), 64, 6, false);
  reader(MemoryCode({load, guard, add, ret, sub_w, ret}), 32, 2, false);
  // CBZ X1 and CBZ W2 share the physical RET for the unchanged value.
  reader(MemoryCode({load, 0xb4000081u, 0x34000062u, add, ret, ret}), 64, 2, true);

  // The loop's inner CBZ exits through the first RET, while the final RET
  // consumes a different, narrower definition. A folded edge must return
  // the load even though the last return is in another lexical scope.
  const auto folded = recover(MemoryCode({
      load, 0xb4000081u, 0xb4000082u, 0xd1000421u, 0x17fffffdu,
      0xb5000042u, ret, add, ret}));
  CHECK(folded.load_result == 0 && folded.load_bits == 64);
  const auto loop_body = CompactMemoryText(folded.text);
  CHECK(loop_body.find("goto") == std::string::npos && loop_body.find("block_") == std::string::npos);
  const auto loop = loop_body.find("while(");
  const auto access = loop_body.find("=s.load_le<64>(");
  CHECK(access < loop && loop != std::string::npos);
  // Local declarations may be hoisted or combined with the assignment.
  auto assigned = [&](std::size_t assignment, std::string_view type) {
    const auto start = loop_body.rfind("value", assignment);
    CHECK(start < assignment && assignment != std::string::npos);
    const auto local = loop_body.substr(start, assignment - start);
    CHECK(loop_body.find(std::string(type) + local) < assignment);
    return local;
  };
  const auto value = assigned(access, "u64");
  const auto early = loop_body.find("return" + value + ";", loop);
  const auto close = loop_body.find('}', loop);
  CHECK(early < close && close != std::string::npos);
  const auto sum = loop_body.find('+', close);
  CHECK(sum != std::string::npos);
  const auto assignment = loop_body.rfind('=', sum);
  const auto narrow = assigned(assignment, "u32");
  CHECK(narrow != value && loop_body.find(value, assignment) < sum);
  CHECK(loop_body.find("return" + value + ";", close) < assignment);
  CHECK(loop_body.find("returnu64(" + narrow + ");", sum) != std::string::npos);

  auto fallback = [&](Bytes bytes) {
    const auto source = recover(bytes);
    CHECK(!source.load_result && !source.store_bits && !source.scalar.result_bits);
    return CompactMemoryText(source.text);
  };
  // The taken arm performs a second load, which must remain observable.
  const auto twice = fallback(MemoryCode({load, guard, add, ret, 0xf9400460u, ret}));
  CHECK(twice.find("GuestField<64>field_0;") != std::string::npos);
  CHECK(twice.find("GuestField<64>field_8;") != std::string::npos);
  const auto second_read = twice.find("record3.field_8.load_le(s)");
  CHECK(twice.find("record3.field_0.load_le(s)") < second_read && second_read != std::string::npos);
  // LDR X4,[X3]; only the ADD W0,W4,W2 arm defines the result.
  const auto missing = fallback(MemoryCode({0xf9400064u, guard, 0x0b020080u, ret, ret}));
  CHECK(missing.find("s.load_le<64>") < missing.find("s.x0="));
  CHECK(missing.find("s.x4=") < missing.find("s.x0="));
  CHECK(missing.find("s.x0=") != std::string::npos);
  // CBZ X1 can bypass both ADD and STR X0,[X3].
  const auto skipped = fallback(MemoryCode({0xb4000081u, add, 0xf9000060u, ret, ret}));
  CHECK(skipped.find("if(") < skipped.find("s.store_le<64>"));
  CHECK(skipped.find("s.store_le<64>") != std::string::npos);
}

void TestStatefulRestoredResults() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto nop = 0xd503201fu;
  constexpr auto save = 0xf81f0ffeu;     // STR X30,[SP,#-16]!
  constexpr auto restore = 0xf84107feu;  // LDR X30,[SP],#16
  constexpr auto add = 0x91000420u;      // ADD X0,X1,#1
  auto recover = [&](std::initializer_list<std::uint32_t> words, unsigned bits) {
    const auto bytes = MemoryCode(words);
    auto source = std::get<Source>(native::Recover<abi::Aapcs64>(bytes, target));
    CHECK(source.stateful.result_bits == bits && !source.adapter_commits_result);
    arm64::DefineFunction(source, 0);
    const auto body = CompactMemoryText(source.text);
    CHECK(body.find("voidfunction_0(RegisterState&s){effect_0(s,") != std::string::npos);
    return body;
  };
  // Each later fault must observe the successfully computed result in X0.
  auto published = [](const std::string& body, const char* assignment,
                      std::initializer_list<const char*> suffix) {
    const auto produce = body.find(assignment);
    const auto commit = body.find(";s.x0=result;");
    CHECK(produce < commit && commit == body.find(';', produce));
    CHECK(body.find("s.x0=") == body.rfind("s.x0="));
    auto prior = commit;
    for (const auto* effect : suffix) {
      const auto access = body.find(effect);
      CHECK(prior < access && access != std::string::npos);
      prior = access;
    }
    const auto finish = body.find("returnresult;");
    CHECK(prior < finish && finish != std::string::npos);
    CHECK(body.find("returns.x0;") == std::string::npos);
  };
  constexpr auto pop = "s.sp=s.sp+16ull;";
  constexpr auto sum = "constu64result=input1+1ull;";
  published(recover({save, add, restore, ret}, 64), sum, {"s.load_le<64>(", pop});
  // ADD W0,W1,#1 zero-extends before the potentially faulting LDR.
  published(recover({save, 0x11000420u, restore, ret}, 32), "constu32result=u32(input1+1u);",
            {"s.load_le<64>(", pop});
  // STP X29,X30,[SP,#-16]!; LDR X0,[X3]; NOP; LDP X29,X30,[SP]; ADD SP,SP,#16.
  const auto loaded = recover({0xa9bf7bfdu, 0xf9400060u, nop, 0xa9407bfdu, 0x910043ffu, nop, ret}, 64);
  published(loaded, "constu64result=s.load_le<64>(address3,", {"s.load_pair_le<64>(", pop});
  CHECK(loaded.find("s.load_le<64>(") == loaded.rfind("s.load_le<64>("));

  // STP X30,X2,[SP,#-16]!; ADD; LDP X30,X0,[SP],#16 replaces X0 on success.
  const auto replaced = recover({0xa9bf0bfeu, add, 0xa8c103feu, ret}, 64);
  const auto pair = replaced.find("s.load_pair_le<64>(");
  CHECK(replaced.find("s.x0=input1+1ull;") < pair && pair < replaced.find("s.x0=pair[1];"));
  CHECK(replaced.find("s.x0=pair[1];") < replaced.find("returns.x0;"));
  CHECK(replaced.find("returns.x0;") != std::string::npos);

  // LDR X8,[X3] observes the published result before the stack restore.
  const auto other = recover({save, add, 0xf9400068u, restore, ret}, 64);
  published(other, sum, {"s.load_le<64>(address3,", "s.x30=s.load_le<64>(", pop});

  // LDR W0,[X3]; STR X2,[X3,#8]. Only a successful load publishes X0.
  const auto fields = recover({0xb9400060u, 0xf9000462u, ret}, 32);
  published(fields, "constu32result=u32(record3.field_0.load_le(s));",
            {"record3.field_8.store_le(s,input2);"});
  CHECK(fields.find(".load_le(s)") == fields.rfind(".load_le(s)"));

  // ADD; STR X2,[X3]; STR W4,[X3,#8]. Neither store replaces X0.
  const auto stores = recover({add, 0xf9000062u, 0xb9000864u, ret}, 64);
  published(stores, sum, {"record3.field_0.store_le(s,input2);",
                          "record3.field_8.store_le(s,input4);"});

  // LDR X8,[X0],#8 and STR X2,[X0],#8 both change the result on success.
  for (bool load : {false, true}) {
    const auto updated = recover({add, load ? 0xf8408408u : 0xf8008402u, ret}, 64);
    const auto access = updated.find(load ? "s.load_le<64>(" : "s.store_le<64>(");
    const auto writeback = updated.rfind("s.x0=");
    CHECK(updated.find("s.x0=") < access && access < writeback);
    // The folded address is the entry base plus 1, then plus 8 on success.
    CHECK(updated.find("s.x0=address1+1ull;") < access);
    CHECK(updated.find("(address1+1ull,", access) < writeback);
    CHECK(updated.find("s.x0=address1+9ull;returns.x0;") == writeback);
    CHECK(updated.find("returnresult;") == std::string::npos);
  }

  // NZCV must see the old X0/W0 even when the result immediately returns.
  const auto adds = recover({save, restore, 0xab010000u, ret}, 64);  // ADDS X0,X0,X1
  const auto subs = recover({save, restore, 0x71000400u, ret}, 32);  // SUBS W0,W0,#1
  CHECK(adds.find("add_flags(s,input0,input1);constu64result=input0+input1;"
                  "s.x0=result;returnresult;") != std::string::npos);
  CHECK(subs.find("sub_flags(s,input0,1u);constu32result=u32(input0-1u);"
                  "s.x0=result;returnresult;") != std::string::npos);
  for (const auto* body : {&adds, &subs}) {
    CHECK(body->find("_flags(s,") == body->rfind("_flags(s,"));
    CHECK(body->find("s.x0=") == body->rfind("s.x0="));
  }

  auto joined_result = [](const std::string& body, bool entry_write) {
    const auto save_link = body.find("s.store_le<64>(");
    const auto first = body.find("s.x0=result;");
    CHECK(save_link != std::string::npos);
    if (entry_write) {
      const auto init = body.find("u64result=");
      CHECK(save_link < init && init < first && body.rfind("u64result=") == init);
      CHECK(body.find("u64result;") == std::string::npos);
    } else {
      CHECK(body.find("u32result;") < save_link && body.find("u32result=") == std::string::npos);
    }
    const auto second = body.rfind("s.x0=result;");
    const auto reload = body.find("s.load_le<64>(");
    const auto finish = body.find("returnresult;");
    CHECK(save_link < first && first < second && second < reload);
    CHECK(reload < finish && finish != std::string::npos);
    CHECK(body.find("s.x0=") == first && body.find("s.x0=", first + 1) == second);
    CHECK(body.rfind("s.x0=") == second && body.find("returns.x0;") == std::string::npos);
  };
  // CBZ X2 skips SUB X0,X1,#1 and enters the restore with the earlier ADD result.
  constexpr auto skip = 0xb4000042u;
  constexpr auto sub = 0xd1000420u;
  const auto joined = recover({save, add, skip, sub, restore, ret}, 64);
  joined_result(joined, true);
  const auto guard = joined.find("if(");
  CHECK(joined.find("result=input1+1ull;s.x0=result;") < guard);
  CHECK(guard < joined.find("result=input1-1ull;s.x0=result;"));
  CHECK(joined.find("result=input1-1ull;s.x0=result;") != std::string::npos);

  // A full diamond assigns W0 on both arms, with no incoming result.
  const auto diamond = recover({save, 0xb4000062u, 0x11000420u, 0x14000002u,
                                0x51000420u, restore, ret}, 32);
  joined_result(diamond, false);
  CHECK(diamond.find("if(") < diamond.find("s.x0=result;"));
  CHECK(diamond.find("result=u32(input1+1u);s.x0=result;") != std::string::npos);
  CHECK(diamond.find("result=u32(input1-1u);s.x0=result;") != std::string::npos);

  // ADD X8,X0,#5 also consumes the initial definition. Reuse its SSA local.
  const auto shared = recover({save, add, 0x91001408u, skip, sub, restore, ret}, 64);
  joined_result(shared, true);
  CHECK(shared.find("constu64value2=input1+1ull;u64result=value2;s.x0=result;") != std::string::npos);
  CHECK(shared.find("s.x8=value2+5ull;") < shared.find("if("));
  CHECK(shared.find("input1+1ull") == shared.rfind("input1+1ull"));

  // A W overwrite or a faulting LDR X0,[X3] cannot share the X arithmetic result.
  for (auto overwrite : {0x51000420u, 0xf9400060u}) {
    const auto mixed = recover({save, add, skip, overwrite, restore, ret}, 64);
    const auto branch = mixed.find("if(");
    CHECK(mixed.find("s.x0=input1+1ull;") < branch && branch < mixed.rfind("s.x0="));
    const auto reload = mixed.find("s.x30=s.load_le<64>(");
    CHECK(mixed.rfind("s.x0=") < reload && reload < mixed.find("returns.x0;"));
    CHECK(mixed.find("returns.x0;") != std::string::npos);
    CHECK(mixed.find("returnresult;") == std::string::npos);
  }

  // Without any full-width read of the incoming X0, the skipped ADD
  // cannot establish a result interface for the bypass.
  const auto bypass = MemoryCode({save, skip, add, restore, ret});
  const auto unknown = std::get<Source>(native::Recover<abi::Aapcs64>(bypass, target));
  CHECK(!unknown.stateful.result_bits && !unknown.adapter_commits_result);
  CHECK(unknown.text.find("return result;") == std::string::npos);

  // The bypass preserves entry X0. STR X0,[SP,#8] reads both versions.
  const auto alias = recover({save, skip, add, 0xf90007e0u, restore, ret}, 64);
  CHECK(alias.find("u64&inout0") != std::string::npos);
  CHECK(alias.find("returninout0;") != std::string::npos);
  CHECK(alias.find("returnresult;") == std::string::npos);
}

// The call is the reaching definition of X0. The link is observable on
// failure, and the result must be committed before the faulting LR restore.
void CheckStatefulCallResult(const artifact::Source& source, unsigned bits,
                             const std::string& invocation, bool commit = true) {
  CHECK(source.stateful.result_bits == bits && !source.adapter_commits_result);
  const auto body = CompactMemoryText(source.text);
  const std::string type = bits == 64 ? "u64" : "u32";
  const auto call = CompactMemoryText(invocation);
  const auto name = call.substr(0, call.find('(') + 1);
  const auto prototype = body.find(type + name);
  const auto link = body.find("s.x30=");
  const auto assignment = body.find("const" + type + "result=" + call);
  const auto invoke = body.find(call);
  CHECK(prototype < link && link < assignment && assignment < invoke && invoke != std::string::npos);
  CHECK(body.find(name, prototype + type.size() + 1) == invoke && invoke == body.rfind(name));
  CHECK(body.find(';', prototype) + 1 == link && body.find(';', link) + 1 == assignment);
  CHECK(body.find(type + "result;") == std::string::npos);
  const auto after = invoke + call.size();
  const auto restore = body.find("s.x30=s.load_le<64>(", after);
  const auto finish = body.find("returnresult;");
  CHECK(restore < finish && finish != std::string::npos);
  CHECK(body.find('}', prototype) > finish);
  if (commit) {
    CHECK(body.find("s.x0=result;") == after);
    CHECK(body.find("s.x0=") == after && body.rfind("s.x0=") == after);
  } else {
    CHECK(body.find("s.x0=") == std::string::npos);
  }
}

void TestStatefulCallResults() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto save = 0xf81f0ffeu;     // STR X30,[SP,#-16]!
  constexpr auto restore = 0xf84107feu;  // LDR X30,[SP],#16
  constexpr auto ret = 0xd65f03c0u;
  auto recover = [&](Bytes caller, Bytes leaf) {
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, caller, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, leaf, {}}};
    const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    auto source = std::get<Source>(calls.Recover(0));
    CHECK(source.text == std::get<Source>(calls.Recover(0)).text);
    return source;
  };

  // ADD X0,X4,#1 before the callee's restore already publishes X0.
  constexpr auto add = 0x91000480u;
  const auto caller = MemoryCode({save, 0x94000007u, restore, ret});  // BL 32
  for (bool commit : {false, true}) {
    const auto leaf = commit ? MemoryCode({save, restore, add, ret})
                             : MemoryCode({save, add, restore, ret});
    auto source = recover(caller, leaf);
    CHECK(source.stateful_calls.size() == 1);
    const auto& site = source.stateful_calls.front();
    CHECK(!site.tail && site.target == 1 && site.offset == 4 && site.adapter_commits_result == commit);
    CheckStatefulCallResult(source, 64, "effect_1(s, input4);", commit);
    CHECK(source.text.find("s.x30 = 8ull;") != std::string::npos);
    arm64::DefineFunction(source, 0);
    CHECK(CompactMemoryText(source.text).find("voidfunction_0(RegisterState&s){effect_0(s,s.x4);}") !=
          std::string::npos);
  }

  // Both paths reach BL after the guard. Declare its immutable result there.
  constexpr auto branch = 0xb4000042u;
  constexpr auto call = 0x94000005u;  // BL 32 from byte 12
  const auto reader = MemoryCode({0xf9400060u, ret});  // LDR X0,[X3]
  const auto joined = MemoryCode({save, branch, 0x91000448u, call, restore, ret});
  CheckStatefulCallResult(recover(joined, reader), 64, "read_1(s, address3);");

  // CBZ X2 skips BL instead. The bypass returns the preceding ADD X0,X2,#1.
  const auto bypass = MemoryCode({save, 0x91000440u, branch, call, restore, ret});
  const auto mixed = recover(bypass, reader);
  CHECK(mixed.stateful.result_bits == 64 && !mixed.adapter_commits_result);
  const auto body = CompactMemoryText(mixed.text);
  const auto invoke = body.find("s.x0=read_1(s,address3);");
  const auto link = body.find("s.x30=16ull;");
  CHECK(body.find("s.x0=input2+1ull;") < link && link < invoke);
  CHECK(body.find("read_1(s,") == body.rfind("read_1(s,"));
  CHECK(invoke < body.find("returns.x0;") && body.find("returns.x0;") != std::string::npos);
  CHECK(body.find("returnresult;") == std::string::npos);
}

void TestStatefulTailResults() {
  using namespace artifact;
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  constexpr auto ret = 0xd65f03c0u;
  constexpr auto save = 0xf81f0ffeu;     // STR X30,[SP,#-16]!
  constexpr auto restore = 0xf84107feu;  // LDR X30,[SP],#16
  constexpr auto add = 0x91000480u;      // ADD X0,X4,#1
  constexpr auto prepare = 0x91000448u;  // ADD X8,X2,#1, visible even if a reader faults
  constexpr auto select = 0xb4000042u;   // CBZ X2,.+8
  constexpr auto first = 0x14000006u;    // B 32 from byte 8
  constexpr auto second = 0x14000009u;   // B 48 from byte 12
  const auto tails = MemoryCode({prepare, select, first, second});
  const auto mixed = MemoryCode({prepare, select, first, add, ret});
  const auto reader = MemoryCode({0xf9400060u, ret});  // LDR X0,[X3]
  const auto other = MemoryCode({0xf9400080u, ret});   // LDR X0,[X4]
  // Moving the ADD before the faulting restore forces the callee to publish X0.
  const auto deferred = MemoryCode({save, restore, add, ret});
  const auto published = MemoryCode({save, add, restore, ret});
  enum class Exit { kReader, kDeferred, kPublished, kReturn };
  for (auto exit : {Exit::kReader, Exit::kDeferred, Exit::kPublished, Exit::kReturn}) {
    const bool commit = exit == Exit::kReader || exit == Exit::kDeferred;
    const auto& leaf = exit == Exit::kDeferred ? deferred :
                       exit == Exit::kPublished ? published : other;
    const Function functions[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, exit == Exit::kReturn ? mixed : tails, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, reader, {}},
        {VirtualAddress{48}, Evidence::kDefinedFunction, {}, leaf, {}}};
    const native::CallIndex calls(functions, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    for (unsigned run = 0; run < 2; ++run) {
      auto source = std::get<Source>(calls.Recover(0));
      CHECK(!source.load_result && source.stateful.result_bits == 64);
      CHECK(source.stateful.inputs == 0x1c && source.stateful.wide_inputs == 0x1c);
      CHECK(source.adapter_commits_result == commit);
      const auto body = CompactMemoryText(source.text);
      CHECK(body.find("s.x30=") == std::string::npos);
      const auto write = body.find("s.x8=input2+1ull;");
      const auto read = body.find(commit ? "returnread_1(s,address3);" : "s.x0=read_1(s,address3);");
      CHECK(write < read && read != std::string::npos);
      CHECK((body.find("s.x0=") == std::string::npos) == commit);
      CHECK((body.find("returns.x0;") == std::string::npos) == commit);
      if (exit == Exit::kReader) {
        const auto alternate = body.find("returnread_2(s,address4);");
        CHECK(write < alternate && alternate != std::string::npos);
      } else if (exit == Exit::kReturn) {
        CHECK(body.find("s.x0=input4+1ull;") != std::string::npos);
        CHECK(body.find("read_2(") == std::string::npos);
      } else {
        CHECK(source.stateful_calls.size() == 1);
        const auto& call = source.stateful_calls.front();
        CHECK(call.tail && call.offset == 12 && call.target == 2);
        CHECK(call.adapter_commits_result == commit);
        const auto alternate = body.find("returneffect_2(s,input4);");
        CHECK(write < alternate && alternate != std::string::npos);
        CHECK(body.find("s.x0=effect_2(") == std::string::npos);
      }
      arm64::DefineFunction(source, 0);
      const auto adapter = CompactMemoryText(source.text);
      const std::string entry = "voidfunction_0(RegisterState&s){";
      CHECK(adapter.find(entry + (commit ? "s.x0=" : "") + "effect_0(s,s.x2,s.x3,s.x4);}") !=
            std::string::npos);
    }
  }
}

void TestCallIndex() {
  using namespace artifact;
  // str x30,[sp,#-16]!; bl next; ldr x30,[sp],#16; ret
  constexpr std::uint8_t call[] = {0xfe, 0x0f, 0x1f, 0xf8, 3,    0, 0,    0x94,
                                   0xfe, 0x07, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
  constexpr std::uint8_t ret[] = {0xc0, 3, 0x5f, 0xd6};
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters,
                              arm64::Render};
  constexpr auto solve = native::detail::Solve<abi::Aapcs64>;
  {
    constexpr std::uint8_t gated[] = {0x5f, 0x24, 3, 0xd5, 0xc0, 3, 0x5f, 0xd6}; // bti c; ret
    constexpr std::uint8_t platform[] = {0xf2, 3, 0, 0xaa, 0xc0, 3, 0x5f, 0xd6}; // mov x18,x0; ret
    // Only a failure at the first dependency can veto the retry.
    constexpr std::uint8_t both[] = {4, 0, 0, 0x94, 7, 0, 0, 0x94, 0xc0, 3, 0x5f, 0xd6};
    for (bool first : {false, true}) {
      Function entries[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, both, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, first ? Bytes(gated) : Bytes(ret), {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, first ? Bytes(ret) : Bytes(gated), {}}};
      const native::CallIndex index(entries, native::AddressModel::kFixed, target, solve);
      const auto observe = [&] {
        RecoveryEvidence evidence;
        const auto result = index.Recover(0, nullptr, 0, {}, &evidence);
        CHECK(std::get<Failure>(result).reason == "unproven_callee");
        CHECK(std::get<Failure>(result).offset == (first ? 0u : 4u));
        CHECK(evidence.verification.dependency_blocked_before_abi == first);
      };
      auto reader = std::async(std::launch::async, observe);
      observe();
      reader.get();
    }
    for (std::size_t count : {2, 200, 201, 400, 800}) {
      std::vector<Function> entries;
      for (std::size_t i = 0; i < count; ++i)
        entries.push_back({VirtualAddress{16 * i}, Evidence::kDefinedFunction, {}, call, {}});
      RecoveryEvidence evidence;
      for (Bytes leaf : {Bytes(call), Bytes(gated), Bytes(platform), Bytes(ret)}) {
        entries.back().code = leaf;
        for (bool warm : {false, true}) {
          const native::CallIndex index(entries, native::AddressModel::kFixed, target, solve);
          if (warm) (void)index.Recover(count - 1, nullptr, 0, {}, &evidence);
          for (int pass = 0; pass < 2; ++pass) {
            const auto result = index.Recover(0, nullptr, 0, {}, &evidence);
            CHECK(evidence.verification.dependency_blocked_before_abi ==
                  (leaf.data() == call || leaf.data() == gated));
            if (leaf.data() == ret) {
              CHECK(std::holds_alternative<Source>(result));
            } else {
              CHECK(std::get<Failure>(result).reason == "unproven_callee");
              CHECK(std::get<Failure>(result).offset == 4);
              CHECK(!evidence.verification.closed);
            }
          }
        }
        if (leaf.data() == platform) {
          auto alternate = target;
          alternate.roles.platform_use = native::PlatformRegisterUse::kCallerSaved;
          const native::CallIndex index(entries, native::AddressModel::kFixed, alternate, solve);
          CHECK(std::holds_alternative<Source>(index.Recover(0, nullptr, 0, {}, &evidence)));
        }
      }
    }
  }
  {
    // Both immediates point to 16. Only the second site has an unpatched
    // relocation. A virtual image cannot interpret its section domain.
    constexpr std::uint8_t two_calls[] = {
        4, 0, 0, 0x94, 3, 0, 0, 0x94, 0xc0, 3, 0x5f, 0xd6};
    Function entries[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, two_calls, {}, {{4, {2, 32}}}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, "neighbor", ret, {}},
        {SectionOffset{2, 32}, Evidence::kDefinedFunction, "relocated", ret, {}}};
    {
      const native::CallIndex index(entries, native::AddressModel::kFixed, target, solve);
      for (int pass = 0; pass < 2; ++pass) {
        RecoveryEvidence evidence;
        auto result = index.Recover(0, nullptr, 0, {}, &evidence);
        CHECK(std::get<Failure>(result).reason == "invalid_call_fixup");
        const auto& calls = evidence.summary.calls;
        CHECK(evidence.summary.open_control && calls.size() == 2);
        CHECK(calls[0].function == 1 && calls[0].symbol == "neighbor");
        CHECK(!calls[1].function && !calls[1].address && !calls[1].section_target);
        CHECK(calls[1].symbol.empty() && !native::ProjectBinding(calls[1]));
      }
    }
    entries[0].start = SectionOffset{1, 0};
    entries[1].start = SectionOffset{1, 16};
    const native::CallIndex sections(entries, native::AddressModel::kSections, target, solve);
    RecoveryEvidence evidence;
    (void)sections.Recover(0, nullptr, 0, {}, &evidence);
    const auto& calls = evidence.summary.calls;
    CHECK(calls.size() == 2 && calls[0].function == 1 && calls[1].function == 2);
    const auto binding = native::ProjectBinding(calls[1]);
    CHECK(binding && binding->address == ir::AddressProof::kRelocation);
  }
  // The root solver runs last. Inspect the incoming contract before the
  // root's own stack accesses add a second source of possible faults.
  static thread_local ir::CallContract incoming;
  constexpr auto observe_completion = [](const native::Flow& flow, const native::Target& machine,
                                         native::detail::CallEffects& effects) {
    incoming = effects.guarantees;
    return native::detail::Solve<abi::Aapcs64>(flow, machine, effects);
  };
  using Guarantee = ir::CallGuarantee;
  {
    // The same virtual addresses in independent images have independent
    // proofs. A plain return excludes both kinds of abrupt completion.
    const Function pair[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, ret, {}}};
    const native::CallIndex plain(pair, native::AddressModel::kFixed, target, observe_completion);
    // Inject a language-level may-throw fact at a leaf. This tests the
    // opposite exclusion without pretending that a machine load throws.
    constexpr auto language = [](const native::Flow& flow, const native::Target& machine,
                                 native::detail::CallEffects& effects) {
      incoming = effects.guarantees;
      if (flow.calls.empty())
        effects.guarantees.Intersect(ir::CallContract::FromCompletion(ir::Completion::kMayThrow));
      return native::detail::Solve<abi::Aapcs64>(flow, machine, effects);
    };
    const native::CallIndex throwing(pair, native::AddressModel::kFixed, target, language);
    for (unsigned run = 0; run < 2; ++run) {
      CHECK(std::holds_alternative<Source>(plain.Recover(0)));
      CHECK(incoming.NoAbruptExit());
      CHECK(incoming.Proves(Guarantee::kNoMemoryRead) && incoming.Proves(Guarantee::kNoMemoryWrite));
      CHECK(incoming.Proves(Guarantee::kTerminates));
      CHECK(std::holds_alternative<Source>(throwing.Recover(0)));
      CHECK(!incoming.Proves(Guarantee::kNoThrow) && incoming.Proves(Guarantee::kNoFault));
    }
  }
  auto isolated = native::Recover<abi::Aapcs64>(call, target);
  CHECK(std::get<Failure>(isolated).reason == "unresolved_call");
  // Only the X3 load precedes the call. A private-write proof does not
  // preserve incoming X4, even when the particular leaf just returns.
  constexpr std::uint8_t around[] = {
      0xfe, 0x0f, 0x1f, 0xf8, 0x60, 0, 0x40, 0xf9, 4, 0, 0, 0x94,
      0x80, 0, 0x40, 0xf9, 0xfe, 0x07, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
  {
    Function pair[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, around, {}},
        {VirtualAddress{24}, Evidence::kDefinedFunction, {}, ret, {}}};
    const native::CallIndex index(pair, native::AddressModel::kFixed, target, solve);
    for (unsigned run = 0; run < 2; ++run) {
      const auto caller = std::get<Source>(index.Recover(0));
      CHECK(caller.addresses.reads == (1u << 3) && !caller.addresses.writes);
      CHECK(caller.text.find("load_le<64>(address3,") != std::string::npos);
      CHECK(caller.text.find("load_le<64>(s.x4,") != std::string::npos);
    }
  }
  {
    constexpr unsigned x3 = 1u << 3;
    constexpr std::uint8_t jump[] = {4, 0, 0, 0x14};  // B .+16
    constexpr std::uint8_t load[] = {0x60, 0, 0x40, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    // A local store is a write even if it cannot alias caller memory.
    // STR X0,[SP,#-16]!; ADD SP,SP,#16; RET
    constexpr std::uint8_t spill_only[] = {
        0xe0, 0x0f, 0x1f, 0xf8, 0xff, 0x43, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    // CBNZ X0,.; RET. The return is reachable but not inevitable.
    constexpr std::uint8_t spin[] = {0, 0, 0, 0xb5, 0xc0, 3, 0x5f, 0xd6};
    // ADD X0,X0,#1; RET. Preserve the packed scalar input as well.
    constexpr std::uint8_t increment[] = {0, 4, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    auto check_body = [&](Bytes code, bool reads, bool writes, bool finite) {
      const Function pair[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, code, {}}};
      const native::CallIndex index(pair, native::AddressModel::kFixed, target, observe_completion);
      for (unsigned run = 0; run < 2; ++run) {
        CHECK(std::holds_alternative<Source>(index.Recover(0)));
        CHECK(incoming.Proves(Guarantee::kNoMemoryRead) == !reads);
        CHECK(incoming.Proves(Guarantee::kNoMemoryWrite) == !writes);
        CHECK(incoming.Proves(Guarantee::kTerminates) == finite);
      }
    };
    check_body(spill_only, false, true, false);
    check_body(load, true, false, false);
    check_body(spin, false, false, false);
    check_body(increment, false, false, true);
    {
      const Function chain[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, jump, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, load, {}}};
      for (unsigned first : {0u, 1u, 2u}) {
        const native::CallIndex index(chain, native::AddressModel::kFixed, target, observe_completion);
        CHECK(std::holds_alternative<Source>(index.Recover(first)));
        for (unsigned run = 0; run < 2; ++run) {
          CHECK(std::holds_alternative<Source>(index.Recover(0)));
          CHECK(incoming.Proves(Guarantee::kNoThrow) && !incoming.Proves(Guarantee::kNoFault));
          CHECK(!incoming.Proves(Guarantee::kNoMemoryRead) && incoming.Proves(Guarantee::kNoMemoryWrite));
        }
      }
    }
    // LDR X0,[X3,X4]; RET. Only X3 is the address base.
    constexpr std::uint8_t indexed[] = {0x60, 0x68, 0x64, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    auto recover_leaf = [&](Bytes code) {
      return std::get<Source>(native::Recover<abi::Aapcs64>(code, target));
    };
    // ADD W9,W0,W8; EOR X10,X9,X1; MUL X0,X9,X10; RET
    constexpr std::uint8_t connected_state[] = {
        9, 0, 8, 0x0b, 0x2a, 1, 1, 0xca, 0x20, 0x7d, 0x0a, 0x9b, 0xc0, 3, 0x5f, 0xd6};
    const auto state = recover_leaf(connected_state);
    CHECK(!state.scalar.result_bits && !state.extra_outputs);
    CHECK(state.text.find("const u32 value1 = ") != std::string::npos);
    CHECK(state.text.find("s.x9 = value1;") != std::string::npos);
    CHECK(state.text.find("const u64 value2 = ") != std::string::npos);
    CHECK(state.text.find("s.x10 = value2;") != std::string::npos);
    CHECK(state.text.find("s.x0 = u64(value1) * value2;") != std::string::npos);
    // LDR X2,[X3]; MUL X0,X2,X2; RET. Commit the successful load
    // immediately, then use the local for both multiplication operands.
    constexpr std::uint8_t loaded_product[] = {
        0x62, 0, 0x40, 0xf9, 0x40, 0x7c, 2, 0x9b, 0xc0, 3, 0x5f, 0xd6};
    const auto product = recover_leaf(loaded_product);
    CHECK(product.load_result == 0 && product.load_bits == 64);
    CHECK(!product.scalar.result_bits && !product.extra_outputs && !product.memory_parameters.scalar_inputs);
    const auto loaded = CompactMemoryText(product.text);
    const auto declaration = loaded.find("constu64");
    const auto assignment = loaded.find("=s.load_le<64>(");
    CHECK(declaration < assignment && assignment != std::string::npos);
    const auto value_name = loaded.substr(declaration + 8, assignment - declaration - 8);
    CHECK(!value_name.empty() && loaded.find("s.x0=") == std::string::npos);
    const auto publication = loaded.find(";s.x2=" + value_name + ";");
    CHECK(publication != std::string::npos && publication == loaded.find(';', assignment));
    CHECK(loaded.find("s.x2=") == loaded.rfind("s.x2="));
    CHECK(loaded.find(value_name + "*" + value_name, publication) != std::string::npos);
    // SUB SP,#16; STR X1,[SP]; LDR X2,[SP]; MUL X0,X2,X2; ADD SP,#16; RET.
    constexpr std::uint8_t stack_product[] = {
        0xff, 0x43, 0, 0xd1, 0xe1, 3, 0, 0xf9, 0xe2, 3, 0x40, 0xf9,
        0x40, 0x7c, 2, 0x9b, 0xff, 0x43, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    const auto local = recover_leaf(stack_product);
    CHECK(local.frame_slots.size() == 1 && local.frame_slots.front().offset == -16);
    CHECK(local.text.find("const auto stack_16_address = ") != std::string::npos);
    CHECK(local.text.find("const u64 stack_16_value3 = s.load_le<64>(stack_16_address,") !=
          std::string::npos);
    CHECK(local.text.find("s.x2 = stack_16_value3;") != std::string::npos);
    CHECK(local.stateful.inputs == 2 && local.adapter_commits_result);
    CHECK(local.text.find("u64 result;") == std::string::npos);
    CHECK(local.text.find("s.sp = s.sp + 16ull;\n  return stack_16_value3 * stack_16_value3;") !=
          std::string::npos);
    constexpr std::uint8_t stack_load[] = {
        0xff, 0x43, 0, 0xd1, 0xe1, 3, 0, 0xf9, 0xe0, 3, 0x40, 0xf9,
        0xff, 0x43, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    const auto faulting = recover_leaf(stack_load);
    const auto load_site = faulting.text.find("const u64 result = s.load_le<64>(");
    const auto cleanup = faulting.text.find("s.sp = s.sp + 16ull;\n  return result;");
    CHECK(load_site < cleanup && cleanup != std::string::npos);

    // Save X1 and X4 in adjacent slots. CBZ X3 selects which one feeds X2.
    constexpr std::uint8_t stack_phi[] = {
        0xff, 0x43, 0, 0xd1, 0xe1, 3, 0, 0xf9, 0xe4, 7, 0, 0xf9,
        0x63, 0, 0, 0xb4, 0xe2, 3, 0x40, 0xf9, 2, 0, 0, 0x14,
        0xe2, 7, 0x40, 0xf9, 0x40, 0x7c, 2, 0x9b, 0xff, 0x43, 0, 0x91,
        0xc0, 3, 0x5f, 0xd6};
    const auto merged = recover_leaf(stack_phi);
    CHECK(merged.frame_slots.size() == 2);
    CHECK(merged.text.find("value5 = s.load_le<64>(stack_16_address,") != std::string::npos);
    CHECK(merged.text.find("value5 = s.load_le<64>(stack_8_address,") != std::string::npos);
    CHECK(merged.stateful.inputs == 0x1a && merged.adapter_commits_result);
    CHECK(merged.text.find("s.sp = s.sp + 16ull;\n  return value5 * value5;") != std::string::npos);
    CHECK(merged.text.find("u64 result;") == std::string::npos);
    CHECK(merged.text.find("stack_16_value") == std::string::npos);
    CHECK(merged.text.find("stack_8_value") == std::string::npos);
    // LDR X2,[X3]; STR X2,[X4]; RET. Commit X2 before the faulting store.
    constexpr std::uint8_t copy_word[] = {
        0x62, 0, 0x40, 0xf9, 0x82, 0, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    const auto copied_word = recover_leaf(copy_word);
    CHECK(!copied_word.load_result && !copied_word.store_input && !copied_word.store_bits);
    CHECK(copied_word.text.find("const u64 value1 = s.load_le<64>(") != std::string::npos);
    CHECK(copied_word.text.find("s.x2 = value1;\n  s.store_le<64>(address4, value1,") !=
          std::string::npos);
    const auto direct = recover_leaf(load);
    CHECK(direct.load_result == 0 && direct.addresses.reads == x3);
    CHECK(direct.text.find("return s.load_le<64>(address3,") != std::string::npos);
    CHECK(direct.text.find("s.x0 =") == std::string::npos);
    // LDR W0,[X3,#4]; RET also returns through X0.
    constexpr std::uint8_t word_load[] = {0x60, 4, 0x40, 0xb9, 0xc0, 3, 0x5f, 0xd6};
    const auto narrow = recover_leaf(word_load);
    CHECK(narrow.load_result == 0 && narrow.addresses.reads == x3);
    CHECK(narrow.text.find("load_le<32>(") != std::string::npos);
    CHECK(narrow.text.find("s.x0 =") == std::string::npos);

    // LDR X0,[X3,W4,UXTW #3] and LDR X0,[X3,W4,SXTW #3].
    constexpr std::uint8_t uxtw[] = {0x60, 0x58, 0x64, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t sxtw[] = {0x60, 0xd8, 0x64, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    auto check_index = [&](Bytes code, unsigned width, bool sign, unsigned stride) {
      const auto leaf = recover_leaf(code);
      CheckEntryLoad(leaf.text, 64, stride == 8);
      CHECK(leaf.load_result == 0 && leaf.indexed_accesses.size() == 1);
      const auto& access = leaf.indexed_accesses.front();
      CHECK(access.base == 3 && access.element_bits == 64);
      CHECK(access.index.input == 4 && access.index.width == width);
      CHECK(access.index.sign == sign && access.index.coefficient == stride);
      CHECK(leaf.text.find("address3") != std::string::npos);
      CHECK(leaf.text.find("index4") != std::string::npos);
      CHECK(leaf.text.find("s.x4") == std::string::npos);
    };
    check_index(indexed, 64, false, 1);
    check_index(uxtw, 32, false, 8);
    check_index(sxtw, 32, true, 8);

    // Each remains a valid stateful function, without a direct load result.
    constexpr std::uint8_t same[] = {0x60, 0x68, 0x63, 0xf8, 0xc0, 3, 0x5f, 0xd6};  // [X3,X3]
    constexpr std::uint8_t non_abi[] = {0x60, 0x68, 0x68, 0xf8, 0xc0, 3, 0x5f, 0xd6};  // [X3,X8]
    constexpr std::uint8_t zero[] = {0x60, 0x68, 0x7f, 0xf8, 0xc0, 3, 0x5f, 0xd6};  // [X3,XZR]
    constexpr std::uint8_t pair_load[] = {0x60, 4, 0x40, 0xa9, 0xc0, 3, 0x5f, 0xd6};  // LDP X0,X1
    constexpr std::uint8_t post[] = {0x60, 0x84, 0x40, 0xf8, 0xc0, 3, 0x5f, 0xd6};  // [X3],#8
    constexpr std::uint8_t other[] = {0x61, 0, 0x40, 0xf9, 0xc0, 3, 0x5f, 0xd6};  // LDR X1
    constexpr std::uint8_t fence[] = {
        0x60, 0, 0x40, 0xf9, 0xbf, 0x3b, 3, 0xd5, 0xc0, 3, 0x5f, 0xd6};  // DMB ISH
    constexpr std::uint8_t flags[] = {
        0x3f, 0, 0, 0xf1, 0x60, 0, 0x40, 0xf9, 0xc0, 3, 0x5f, 0xd6};  // CMP X1,#0
    for (auto code : {Bytes{same}, Bytes{non_abi}, Bytes{zero}, Bytes{pair_load},
                      Bytes{post}, Bytes{other}, Bytes{fence}, Bytes{flags}})
      CHECK(!recover_leaf(code).load_result);

    auto forwarded = [](const Source& source, unsigned reads, unsigned index_mask) {
      const auto& facts = source.forwarded_addresses;
      CHECK(facts.reads == reads && !facts.writes && facts.indexed == index_mask);
      CHECK(!source.addresses.Registers() && !source.addresses.indexed);
    };
    // A recursive reader can prove a local X3 access. A caller must not
    // acquire an entry-specific signature merely by warming either member.
    {
      // LDR X0,[X3]; CBZ X0,return; B partner; return: RET
      constexpr std::uint8_t reader[] = {
          0x60, 0, 0x40, 0xf9, 0x40, 0, 0, 0xb4, 2, 0, 0, 0x14, 0xc0, 3, 0x5f, 0xd6};
      constexpr std::uint8_t partner[] = {0xfc, 0xff, 0xff, 0x17};  // B reader
      const Function chain[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, reader, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, partner, {}}};
      for (unsigned first : {0u, 1u, 2u}) {
        const native::CallIndex index(chain, native::AddressModel::kFixed, target, observe_completion);
        CHECK(std::holds_alternative<Source>(index.Recover(first)));
        const auto caller = std::get<Source>(index.Recover(0));
        CHECK(incoming.Proves(Guarantee::kNoThrow) && !incoming.Proves(Guarantee::kNoFault));
        forwarded(caller, 0, 0);
        CHECK(std::get<Source>(index.Recover(1)).addresses.reads == x3);
        const auto warm = std::get<Source>(index.Recover(0));
        forwarded(warm, 0, 0);
        CHECK(warm.text == caller.text);
      }
      // Replace the load with NOP. A finite return witness in this
      // component still does not prove termination of the recursive arm.
      auto pure = std::to_array(chain);
      auto loop = std::to_array(reader);
      loop[0] = 0x1f;
      loop[1] = 0x20;
      loop[2] = 0x03;
      loop[3] = 0xd5;
      pure[1].code = loop;
      for (unsigned first : {0u, 1u, 2u}) {
        const native::CallIndex cycle(pure, native::AddressModel::kFixed, target, observe_completion);
        artifact::RecoveryEvidence evidence;
        CHECK(std::holds_alternative<Source>(cycle.Recover(first, nullptr, 0, {}, &evidence)));
        const auto verify_member = [](const artifact::EntryGuarantees& entry) {
          return entry.return_convention && entry.preserves_caller_frame &&
                 entry.no_fault && entry.no_throw && entry.no_memory_read &&
                 entry.no_memory_write && !entry.terminates && !entry.no_normal_return;
        };
        if (first) CHECK(verify_member(evidence.summary.entry_guarantees));
        for (unsigned member : {1u, 2u}) {
          CHECK(std::holds_alternative<Source>(cycle.Recover(member, nullptr, 0, {}, &evidence)));
          CHECK(verify_member(evidence.summary.entry_guarantees));
        }
        CHECK(std::holds_alternative<Source>(cycle.Recover(0, nullptr, 0, {}, &evidence)));
        // The caller's own stack save and reload can fault.
        const auto caller = evidence.summary.entry_guarantees;
        CHECK(caller.return_convention && caller.no_throw && !caller.no_fault &&
              !caller.no_memory_read && !caller.no_memory_write && !caller.terminates);
        CHECK(incoming.NoAbruptExit() && !incoming.Proves(Guarantee::kTerminates));
        CHECK(incoming.Proves(Guarantee::kNoMemoryRead) && incoming.Proves(Guarantee::kNoMemoryWrite));
      }
      // The load in one member can fault. Give only the other member a
      // possible language throw. Neither exclusion survives the cycle.
      constexpr auto mixed = [](const native::Flow& flow, const native::Target& machine,
                                native::detail::CallEffects& effects) {
        incoming = effects.guarantees;
        if (flow.graph.size() == 1 && flow.graph[0].operation->op == Op::kTailCall)
          effects.guarantees.Intersect(ir::CallContract::FromCompletion(ir::Completion::kMayThrow));
        return native::detail::Solve<abi::Aapcs64>(flow, machine, effects);
      };
      for (unsigned first : {0u, 1u, 2u}) {
        const native::CallIndex cycle(chain, native::AddressModel::kFixed, target, mixed);
        CHECK(std::holds_alternative<Source>(cycle.Recover(first)));
        for (unsigned run = 0; run < 2; ++run) {
          CHECK(std::holds_alternative<Source>(cycle.Recover(0)));
          CHECK(incoming.Opaque());
        }
      }
      const native::CallIndex shared(chain, native::AddressModel::kFixed, target, observe_completion);
      auto observe = [&](unsigned entry) {
        CHECK(std::holds_alternative<Source>(shared.Recover(entry)));
        forwarded(std::get<Source>(shared.Recover(0)), 0, 0);
        CHECK(incoming.Proves(Guarantee::kNoThrow) && !incoming.Proves(Guarantee::kNoFault));
      };
      auto concurrent = std::async(std::launch::async, observe, 2);
      observe(1);
      concurrent.get();
      observe(0);

      // Same addresses, different image. With the backedge removed the
      // local access becomes available to the caller. Replacing the base
      // case instead revokes the component's finite return witness.
      auto revised = std::to_array(chain);
      revised[2].code = ret;
      const native::CallIndex acyclic(revised, native::AddressModel::kFixed, target, solve);
      forwarded(std::get<Source>(acyclic.Recover(0)), x3, 0);
      constexpr std::uint8_t endless[] = {0x60, 0, 0x40, 0xf9, 3, 0, 0, 0x14};
      auto invalid = std::to_array(chain);
      invalid[1].code = endless;
      const native::CallIndex divergent(invalid, native::AddressModel::kFixed, target, solve);
      for (unsigned entry : {2u, 0u, 1u, 0u})
        CHECK(std::get<Failure>(divergent.Recover(entry)).reason == "unproven_callee");
      observe(1);
    }
    // Exercise both BL -> B and B -> BL so each transfer directly calls
    // the leaf and also consumes a transitive summary.
    for (bool indexed_load : {false, true}) {
      for (bool tail_first : {false, true}) {
        for (bool warm : {false, true}) {
          const Function chain[] = {
              {VirtualAddress{0}, Evidence::kDefinedFunction, {},
               tail_first ? Bytes{jump} : Bytes{call}, {}},
              {VirtualAddress{16}, Evidence::kDefinedFunction, {},
               tail_first ? Bytes{call} : Bytes{jump}, {}},
              {VirtualAddress{32}, Evidence::kDefinedFunction, {},
               indexed_load ? Bytes{indexed} : Bytes{load}, {}}};
          const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
          const unsigned mask = indexed_load ? x3 : 0;
          auto recover = [&](unsigned slot) { return std::get<Source>(index.Recover(slot)); };
          auto check_wrapper = [&] {
            const auto wrapper = recover(1);
            forwarded(wrapper, x3, mask);
            CHECK(wrapper.indexed_accesses.empty() && !wrapper.scalar.result_bits);
            if (tail_first) {
              CHECK(!wrapper.load_result);
              CheckStatefulCallResult(wrapper, 64, indexed_load ? "read_2(s, address3, index4);"
                                                               : "read_2(s, address3);");
            } else {
              CHECK(wrapper.load_result == 0 && wrapper.load_bits == 64);
              const auto invocation = indexed_load ? "return read_2(s, address3, index4);"
                                                   : "return read_2(s, address3);";
              CHECK(wrapper.text.find(invocation) != std::string::npos);
              CHECK(wrapper.text.find("s.x0 =") == std::string::npos);
            }
          };
          if (warm) check_wrapper();
          auto outer = [&] {
            const auto caller = recover(0);
            forwarded(caller, x3, mask);
            CHECK(!caller.load_result);
            if (!tail_first) {
              CHECK(!caller.adapter_commits_result);
              CHECK(caller.stateful.inputs == (indexed_load ? 24u : 8u));
              CHECK(caller.stateful_roles.addresses == x3);
              CHECK(caller.stateful_roles.indices == (indexed_load ? 16u : 0u));
              CheckStatefulCallResult(caller, 64, indexed_load ? "read_1(s, address3, index4);"
                                                              : "read_1(s, address3);");
            }
          };
          auto reader = std::async(std::launch::async, outer);
          outer();
          reader.get();
          outer();
          check_wrapper();
          const auto leaf = recover(2);
          CHECK(leaf.addresses.reads == x3 && leaf.addresses.indexed == mask);
          CHECK(!leaf.forwarded_addresses.Registers());
          CHECK(leaf.load_result == 0);
        }
      }
    }

    // LDRSB W0,[X3,W4,SXTW]; RET. Preserve the signed index and W result
    // through one or two bare tails without inventing local memory accesses.
    constexpr std::uint8_t signed_load[] = {0x60, 0xc8, 0xe4, 0x38, 0xc0, 3, 0x5f, 0xd6};
    for (bool outer_tail : {false, true}) {
      for (bool warm : {false, true}) {
        const Function chain[] = {
            {VirtualAddress{0}, Evidence::kDefinedFunction, {},
             outer_tail ? Bytes{jump} : Bytes{call}, {}},
            {VirtualAddress{16}, Evidence::kDefinedFunction, {}, jump, {}},
            {VirtualAddress{32}, Evidence::kDefinedFunction, {}, signed_load, {}}};
        const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
        auto check_tail = [&](unsigned site) {
          auto source = std::get<Source>(index.Recover(site));
          forwarded(source, x3, x3);
          CHECK(source.load_result == 0 && source.load_bits == 32);
          CHECK(source.indexed_accesses.empty() && !source.scalar.result_bits);
          CHECK(!source.computation.result_bits && !source.extra_outputs);
          const auto next = "read_" + std::to_string(site + 1);
          CHECK(source.text.find("return " + next + "(s, address3, index4);") != std::string::npos);
          CHECK(source.text.find("s.x0 =") == std::string::npos);
          arm64::DefineFunction(source, site);
          const auto name = "read_" + std::to_string(site);
          CHECK(source.text.find("u32 " + name + "(RegisterState& s, const u64 address3, "
                                "const std::int32_t index4)") != std::string::npos);
          CHECK(source.text.find("s.x0 = " + name + "(s, s.x3, std::int32_t(s.x4));") !=
                std::string::npos);
        };
        if (warm) check_tail(1);
        for (unsigned run = 0; run < 2; ++run) {
          if (outer_tail) {
            check_tail(0);
          } else {
            const auto caller = std::get<Source>(index.Recover(0));
            CHECK(!caller.load_result);
            CHECK(caller.text.find("u32 read_1(RegisterState&, u64, std::int32_t);") !=
                  std::string::npos);
            CHECK(caller.stateful.ParameterBits(4) == 32);
            CheckStatefulCallResult(caller, 32, "read_1(s, address3, std::int32_t(index4));");
          }
          check_tail(1);
        }
      }
    }

    // X3 is prepared by the wrapper. Its effective base can still name an
    // input even when an offset prevents forwarding the exact entry address.
    auto check_copy = [&](Bytes code, unsigned reads, unsigned bases) {
      const Function pair[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, load, {}}};
      const native::CallIndex index(pair, native::AddressModel::kFixed, target, solve);
      for (unsigned run = 0; run < 2; ++run) {
        auto wrapper = std::get<Source>(index.Recover(0));
        forwarded(wrapper, reads, 0);
        CHECK(!wrapper.load_result);
        CHECK(wrapper.stateful.result_bits == 64 && wrapper.adapter_commits_result);
        CHECK(wrapper.text.find("return read_1(s, ") != std::string::npos);
        CHECK(wrapper.text.find("s.x0 =") == std::string::npos);
        CHECK(wrapper.stateful_roles.addresses == bases);
        CHECK((wrapper.stateful.wide_inputs & bases) == bases);
        arm64::DefineFunction(wrapper, 0);
        CHECK((wrapper.text.find("const u64 address1") != std::string::npos) == bool(bases & (1u << 1)));
        CHECK((wrapper.text.find("const u64 address3") != std::string::npos) == bool(bases & x3));
        CHECK(wrapper.text.find("s.x30 = ") == std::string::npos);
        CHECK(wrapper.text.find("return s.x0;") == std::string::npos);
        CHECK(wrapper.text.find("s.x0 = effect_0(s, ") != std::string::npos);
      }
    };
    constexpr std::uint8_t copy[] = {0xe3, 3, 1, 0xaa, 7, 0, 0, 0x14};  // MOV X3,X1
    constexpr std::uint8_t word[] = {0xe3, 3, 1, 0x2a, 7, 0, 0, 0x14};  // MOV W3,W1
    constexpr std::uint8_t offset[] = {0x23, 0x20, 0, 0x91, 7, 0, 0, 0x14};  // ADD X3,X1,#8
    check_copy(copy, 1u << 1, 1u << 1);
    check_copy(word, 0, 0);
    check_copy(offset, 0, 1u << 1);
    constexpr std::uint8_t adjusted[] = {0x63, 0x20, 0, 0x91, 7, 0, 0, 0x14};  // ADD X3,X3,#8
    check_copy(adjusted, 0, x3);

    // The indirect target solve happens before the direct callee's summary
    // is known. Retain the copy only if it precedes the clobbering BLR.
    for (bool direct_first : {false, true}) {
      constexpr std::uint8_t before[] = {
          0xfe, 0x0f, 0x1f, 0xf8, 0xe3, 3, 1, 0xaa, 6, 0, 0, 0x94,
          9, 5, 0x80, 0xd2, 0x20, 1, 0x3f, 0xd6,
          0xfe, 7, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
      constexpr std::uint8_t after[] = {
          0xfe, 0x0f, 0x1f, 0xf8, 9, 5, 0x80, 0xd2, 0x20, 1, 0x3f, 0xd6,
          0xe3, 3, 1, 0xaa, 4, 0, 0, 0x94,
          0xfe, 7, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
      const Function mixed[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, direct_first ? Bytes{before} : Bytes{after}, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, indexed, {}},
          {VirtualAddress{40}, Evidence::kDefinedFunction, {}, ret, {}}};
      const native::CallIndex index(mixed, native::AddressModel::kFixed, target, solve);
      const auto mask = direct_first ? 1u << 1 : 0u;
      forwarded(std::get<Source>(index.Recover(0)), mask, mask);
      // The prepass also has to capture a writeback-only definition before
      // it knows the reader signature. A preceding BLR kills the entry base.
      auto code = direct_first ? std::to_array(before) : std::to_array(after);
      constexpr std::uint8_t advance[] = {0x68, 0x84, 0x40, 0xf8};  // LDR X8,[X3],#8
      std::ranges::copy(advance, code.begin() + (direct_first ? 4 : 12));
      const Function writebacks[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, Bytes{code}, {}}, mixed[1], mixed[2]};
      const native::CallIndex adjusted_calls(writebacks, native::AddressModel::kFixed, target, solve);
      for (unsigned run = 0; run < 2; ++run) {
        const auto source = std::get<Source>(adjusted_calls.Recover(0));
        CHECK(!source.forwarded_addresses.Registers());
        CHECK(source.address_arguments.size() == (direct_first ? 1u : 0u));
        if (direct_first) {
          const auto& arg = source.address_arguments.front();
          CHECK(arg.offset == 8 && arg.base == 3 && arg.argument == 3 && arg.displacement == 8);
          CHECK(!arg.index.width && arg.read && arg.indexed && !arg.write);
        }
      }
    }

    // CBZ X0,taken; MOV X3,X1; B join; taken: MOV X3,X1; join: B leaf.
    // Distinct definitions agree until the taken arm copies X2 instead.
    std::uint8_t diamond[] = {
        0x60, 0, 0, 0xb4, 0xe3, 3, 1, 0xaa, 2, 0, 0, 0x14,
        0xe3, 3, 1, 0xaa, 4, 0, 0, 0x14};
    check_copy(diamond, 1u << 1, 1u << 1);
    diamond[14] = 2;
    check_copy(diamond, 0, 0);

    // MOV X3,#1 kills the incoming base even if one edge skips the write.
    constexpr std::uint8_t replace[] = {0x23, 0, 0x80, 0xd2, 3, 0, 0, 0x14};
    constexpr std::uint8_t conditional[] = {
        0x41, 0, 0, 0xb4, 0x23, 0, 0x80, 0xd2, 2, 0, 0, 0x14};
    for (auto code : {Bytes{replace}, Bytes{conditional}}) {
      const Function pair[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, load, {}}};
      const native::CallIndex index(pair, native::AddressModel::kFixed, target, solve);
      forwarded(std::get<Source>(index.Recover(0)), 0, 0);
    }

    // Even a prior call to a bare RET ends the ABI proof for incoming X3.
    constexpr std::uint8_t twice[] = {
        0xfe, 0x0f, 0x1f, 0xf8, 5, 0, 0, 0x94, 6, 0, 0, 0x94,
        0xfe, 7, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    const Function calls[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, twice, {}},
        {VirtualAddress{24}, Evidence::kDefinedFunction, {}, ret, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, load, {}}};
    const native::CallIndex prior(calls, native::AddressModel::kFixed, target, solve);
    forwarded(std::get<Source>(prior.Recover(0)), 0, 0);

    // The leaf reads entry X3. The caller's LDR after BL and MOV X3,#1
    // must use the current register, never the forwarded address alias.
    constexpr std::uint8_t after[] = {
        0xfe, 0x0f, 0x1f, 0xf8, 5, 0, 0, 0x94, 0x23, 0, 0x80, 0xd2,
        0x60, 0, 0x40, 0xf9, 0xfe, 7, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    const Function pair[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, after, {}},
        {VirtualAddress{24}, Evidence::kDefinedFunction, {}, load, {}}};
    const native::CallIndex aliases(pair, native::AddressModel::kFixed, target, solve);
    const auto caller = std::get<Source>(aliases.Recover(0));
    forwarded(caller, x3, 0);
    CHECK(caller.text.find("s.x3 = 1ull;\n  const u64 result = s.load_le<64>(1ull,") != std::string::npos);
    CHECK(caller.stateful.result_bits == 64 && !caller.adapter_commits_result);
    const auto address_load = caller.text.find("result = s.load_le<64>(1ull,");
    CHECK(caller.text.find(";\n  s.x0 = result;", address_load) == caller.text.find(';', address_load));
    const auto read = caller.text.find("read_1(s, address3)");
    CHECK(read < address_load && read == caller.text.rfind("read_1(s, address3)"));
    CHECK(caller.text.find("result = read_1(") == std::string::npos);
    CHECK(caller.text.find("address3") == caller.text.rfind("address3"));
    CHECK(caller.text.find("load_le<64>(address3") == std::string::npos);

    auto store_leaf = [&](std::uint32_t word) {
      const std::uint8_t code[] = {
          static_cast<std::uint8_t>(word), static_cast<std::uint8_t>(word >> 8),
          static_cast<std::uint8_t>(word >> 16), static_cast<std::uint8_t>(word >> 24),
          0xc0, 3, 0x5f, 0xd6};
      return recover_leaf(code);
    };
    // STRB, STRH, STR W1 and STR X1 all take the value from ABI slot 1.
    for (unsigned size = 0; size < 4; ++size) {
      const auto leaf = store_leaf(0x39000061u | (size << 30));
      CHECK(leaf.store_input == 1 && leaf.store_bits == (8u << size));
      CHECK(!leaf.load_result && leaf.addresses.writes == x3 && !leaf.addresses.reads);
      CHECK(leaf.text.find("input1") != std::string::npos);
      if (size == 3)
        CHECK(leaf.text.find("s.store_le<64>(address3, input1,") != std::string::npos);
    }
    // STR X1,[X3,X2] and STR X1,[X3,W2,UXTW #3].
    for (bool extended : {false, true}) {
      const auto leaf = store_leaf(extended ? 0xf8225861u : 0xf8226861u);
      CHECK(leaf.store_input == 1 && leaf.store_bits == 64 && !leaf.load_result);
      CHECK(leaf.addresses.writes == x3 && leaf.addresses.indexed == x3);
      CHECK(leaf.indexed_accesses.size() == 1);
      const auto& access = leaf.indexed_accesses.front();
      CHECK(access.base == 3 && access.element_bits == 64 && access.index.input == 2);
      CHECK(access.index.width == (extended ? 32 : 64) && !access.index.sign);
      CHECK(access.index.coefficient == (extended ? 8u : 1u));
      CHECK(leaf.text.find("address3") != std::string::npos);
      CHECK(leaf.text.find("index2") != std::string::npos);
      CHECK(leaf.text.find("input1") != std::string::npos);
    }
    const auto base_value = store_leaf(0xf9000063u);  // STR X3,[X3]
    CHECK(base_value.store_input == 3 && base_value.store_bits == 64);
    CHECK(base_value.text.find("s.store_le<64>(address3, address3,") != std::string::npos);
    CHECK(base_value.text.find("input3") == std::string::npos);
    CHECK(base_value.text.find("s.x3") == std::string::npos);

    auto check_index_value = [&](std::uint32_t word, unsigned bits, unsigned width) {
      const auto leaf = store_leaf(word);
      CHECK(leaf.store_input == 1 && leaf.store_bits == bits);
      CHECK(leaf.indexed_accesses.size() == 1);
      const auto& term = leaf.indexed_accesses.front().index;
      CHECK(term.input == 1 && term.width == width);
      CHECK(leaf.text.find("address3") != std::string::npos);
      const auto first = leaf.text.find("index1");
      CHECK(first != std::string::npos && leaf.text.find("index1", first + 1) != std::string::npos);
      CHECK(leaf.text.find("input1") == std::string::npos);
      CHECK(leaf.text.find("s.x1") == std::string::npos);
    };
    check_index_value(0xf8216861u, 64, 64);  // STR X1,[X3,X1]
    check_index_value(0xf8215861u, 64, 32);  // STR X1,[X3,W1,UXTW #3]
    check_index_value(0x38216861u, 8, 64);   // STRB W1,[X3,X1]

    // STR XZR and STRB WZR, with and without an X2 index.
    for (bool with_index : {false, true}) {
      for (bool byte : {false, true}) {
        const auto word = (with_index ? 0x3822687fu : 0x3900007fu) | (byte ? 0u : 0xc0000000u);
        const auto leaf = store_leaf(word);
        CHECK(!leaf.store_input && leaf.store_bits == (byte ? 8u : 64u));
        CHECK(leaf.addresses.writes == x3 && leaf.addresses.indexed == (with_index ? x3 : 0));
        CHECK(leaf.text.find("address3") != std::string::npos);
        CHECK(leaf.text.find("input31") == std::string::npos);
        if (with_index) CHECK(leaf.text.find("index2") != std::string::npos);
      }
    }
    for (auto word : {
             0xf8236861u,  // STR X1,[X3,X3]
             0xf83f6861u,  // STR X1,[X3,XZR]
             0xf9000068u,  // STR X8,[X3]
             0xf9000101u,  // STR X1,[X8]
             0xf8286861u,  // STR X1,[X3,X8]
             0xf90003e1u,  // STR X1,[SP]
             0xa9000861u,  // STP X1,X2,[X3]
             0xf8008461u,  // STR X1,[X3],#8
             0xc8027c61u,  // STXR W2,X1,[X3]
             0xc89ffc61u,  // STLR X1,[X3]
             0x3d800061u,  // STR Q1,[X3]
         }) {
      const auto leaf = store_leaf(word);
      CHECK(!leaf.store_input && leaf.store_bits == 0);
    }
    // STR X1,[X3]; DMB ISH; RET
    constexpr std::uint8_t ordered_store[] = {
        0x61, 0, 0, 0xf9, 0xbf, 0x3b, 3, 0xd5, 0xc0, 3, 0x5f, 0xd6};
    const auto ordered = recover_leaf(ordered_store);
    CHECK(!ordered.store_input && ordered.store_bits == 0);

    // Reserve 32 bytes and save LR in [SP+8, SP+16). The callee writes
    // eight bytes at X3 plus its own displacement, then returns normally.
    constexpr std::uint8_t stack_writer[] = {
        0xff, 0x83, 0, 0xd1, 0xfe, 7, 0, 0xf9,  // SUB SP,SP,#32; STR X30,[SP,#8]
        0x1f, 0x20, 3, 0xd5, 0xe3, 3, 0, 0x91,  // NOP; ADD X3,SP,#offset
        4, 0, 0, 0x94, 0xfe, 7, 0x40, 0xf9,     // BL 32; LDR X30,[SP,#8]
        0xff, 0x83, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t plain[] = {0x61, 0, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t plus8[] = {0x61, 4, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t minus8[] = {0x61, 0x80, 0x1f, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    auto stack_call = [&](unsigned offset, Bytes leaf, bool accepted, bool bypass = false,
                          bool via_tail = false) {
      auto code = std::to_array(stack_writer);
      code[13] |= static_cast<std::uint8_t>(offset << 2);
      if (bypass) {
        // CBZ X2 skips the ADD, so one edge carries an unknown entry X3.
        code[8] = 0x42;
        code[9] = code[10] = 0;
        code[11] = 0xb4;
      }
      std::vector<Function> functions{
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, via_tail ? Bytes{jump} : leaf, {}}};
      if (via_tail)
        functions.push_back({VirtualAddress{48}, Evidence::kDefinedFunction, {}, leaf, {}});
      for (bool warm : {false, true}) {
        const native::CallIndex index(functions, native::AddressModel::kFixed, target, solve);
        if (warm) CHECK(std::get<Source>(index.Recover(1)).store_bits == 64);
        for (unsigned run = 0; run < 2; ++run) {
          const auto result = index.Recover(0);
          if (!accepted) {
            CHECK(std::holds_alternative<Failure>(result));
            continue;
          }
          const auto& body = std::get<Source>(result).text;
          const auto prototype = body.find("void write_1(RegisterState&, u64");
          const auto link = body.find("s.x30 = ", prototype);
          const auto invoke = body.find("write_1(s, value4, s.x1);", link);
          const auto restore = body.find("s.x30 = s.load_le<64>(", invoke);
          const auto returned = body.find("return;", invoke);
          CHECK(body.find(", s.x30,") < link);
          CHECK(prototype < link && link < invoke && invoke < restore);
          const auto address = body.find("const u64 value4 = ");
          const auto commit = body.find("s.x3 = value4;", address);
          CHECK(address < commit && commit < link);
          CHECK(restore < returned && returned != std::string::npos);
        }
      }
    };
    stack_call(0, plain, true);    // Ends exactly at the saved LR.
    stack_call(16, plain, true);   // Begins immediately after it.
    stack_call(16, plus8, true);   // Ends exactly at entry SP.
    stack_call(8, minus8, true);   // Begins exactly at active SP.
    stack_call(1, plain, false);   // Overlaps the first byte of LR.
    stack_call(15, plain, false);  // Overlaps its last byte.
    stack_call(0, plus8, false);   // Displacement targets LR itself.
    stack_call(7, minus8, false);  // One byte below active SP.
    stack_call(17, plus8, false);  // One byte beyond entry SP.
    stack_call(16, plain, false, true);
    // The wrapper must preserve the displacement for the caller's frame proof.
    stack_call(16, plus8, true, false, true);
    stack_call(8, minus8, true, false, true);
    stack_call(16, plain, false, true, true);  // One incoming edge bypasses the frame address.
    stack_call(1, plain, false, false, true);  // One byte overlaps the saved LR.
    stack_call(17, plus8, false, false, true);  // Ends one byte past entry SP.
    stack_call(0, plus8, false, false, true);   // Hits saved LR only after displacement.
    stack_call(7, minus8, false, false, true);  // Starts below SP after displacement.
    // ADD X9,X1,#1; STUR X9,[X3,#-8]; RET. X9 is a committed
    // scratch register, not an incoming slot. Retain the signed footprint
    // through both a direct call and an intermediate forwarding tail.
    constexpr std::uint8_t computed_minus8[] = {
        0x29, 4, 0, 0x91, 0x69, 0x80, 0x1f, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    for (bool via_tail : {false, true}) {
      stack_call(8, computed_minus8, true, false, via_tail);
      stack_call(16, computed_minus8, false, false, via_tail);
      stack_call(7, computed_minus8, false, false, via_tail);
    }

    // Only a direct tail can delegate an unconfined external write. The two BL
    // callers target the leaf and its tail wrapper respectively.
    constexpr std::uint8_t store[] = {0x60, 0, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t shared_base[] = {0x63, 0, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t shared_index[] = {0x61, 0x68, 0x21, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t store_zero[] = {0x7f, 0, 0, 0xf9, 0xc0, 3, 0x5f, 0xd6};
    auto to_leaf = std::to_array(call);
    auto to_tail = std::to_array(call);
    // BL at 36 targets 16 (-5 words). BL at 52 targets 0 (-13 words).
    to_leaf[4] = 0xfb;
    to_tail[4] = 0xf3;
    for (auto* code : {&to_leaf, &to_tail}) {
      (*code)[5] = (*code)[6] = 0xff;
      (*code)[7] = 0x97;
    }
    constexpr std::uint8_t back[] = {0xf0, 0xff, 0xff, 0x17};  // B from 64 to 0
    auto check_writer = [&](Bytes code, std::optional<unsigned> input, std::string arguments,
                            int displacement = 0, bool indexed_store = false) {
      const Function functions[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, jump, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, to_leaf, {}},
          {VirtualAddress{48}, Evidence::kDefinedFunction, {}, to_tail, {}},
          {VirtualAddress{64}, Evidence::kDefinedFunction, {}, back, {}}};
      for (bool warm : {false, true}) {
        const native::CallIndex index(functions, native::AddressModel::kFixed, target, solve);
        auto reject = [&](unsigned site) {
          CHECK(std::get<Failure>(index.Recover(site)).reason == "unproven_callee");
        };
        if (warm) reject(2);  // A failed BL must not poison the leaf for a subsequent B.
        auto recover_tail = [&](unsigned site, unsigned target_id) {
          const auto source = std::get<Source>(index.Recover(site));
          CHECK(source.store_bits == 64 && source.store_input == input);
          CHECK(source.store_displacement == displacement && !source.load_result);
          CHECK(!source.scalar.result_bits && !source.computation.result_bits && !source.extra_outputs);
          CHECK(!source.addresses.Registers() && !source.addresses.indexed);
          CHECK(source.address_fields.empty() && source.indexed_accesses.empty());
          const auto& facts = source.forwarded_addresses;
          CHECK(!facts.reads && facts.writes == x3 && facts.indexed == (indexed_store ? x3 : 0u));
          const auto name = "write_" + std::to_string(target_id);
          const auto prototype = source.text.find("void " + name + "(RegisterState&, u64");
          const auto invoke = source.text.find(name + "(s, address3" + arguments + ");");
          CHECK(prototype < invoke && invoke != std::string::npos);
          return source.text;
        };
        auto concurrent = std::async(std::launch::async, recover_tail, 0, 1);
        const auto body = recover_tail(0, 1);
        CHECK(concurrent.get() == body);
        reject(2);
        reject(3);
        CHECK(std::get<Source>(index.Recover(1)).store_bits == 64);
        CHECK(recover_tail(0, 1) == body);
        recover_tail(4, 0);
      }
    };
    check_writer(store, 0, ", input0");
    check_writer(plus8, 1, ", input1", 8);
    check_writer(minus8, 1, ", input1", -8);
    check_writer(shared_base, 3, "");                  // STR X3,[X3]
    check_writer(shared_index, 1, ", index1", 0, true);  // STR X1,[X3,X1]
    check_writer(store_zero, std::nullopt, "");         // STR XZR,[X3]

    // An argument adjustment still permits a stateful tail invocation,
    // but the wrapper is no longer an unchanged single-store helper.
    constexpr std::uint8_t change_base[] = {0x63, 0x20, 0, 0x91, 3, 0, 0, 0x14};
    constexpr std::uint8_t change_data[] = {0, 4, 0, 0x91, 3, 0, 0, 0x14};
    for (auto code : {Bytes{change_base}, Bytes{change_data}}) {
      const Function functions[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, store, {}}};
      const native::CallIndex index(functions, native::AddressModel::kFixed, target, solve);
      for (unsigned run = 0; run < 2; ++run) {
        const auto wrapper = std::get<Source>(index.Recover(0));
        CHECK(!wrapper.store_bits && !wrapper.store_input);
        CHECK(wrapper.text.find("write_1(s, ") != std::string::npos);
      }
    }

    // A pair, writeback, or additional barrier exceeds the single-store contract.
    constexpr std::uint8_t pair_store[] = {0x61, 8, 0, 0xa9, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t post_store[] = {0x61, 0x84, 0, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    for (auto code : {Bytes{pair_store}, Bytes{post_store}, Bytes{ordered_store}}) {
      const Function writer[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, jump, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, code, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, to_leaf, {}},
          {VirtualAddress{48}, Evidence::kDefinedFunction, {}, to_tail, {}}};
      const native::CallIndex index(writer, native::AddressModel::kFixed, target, solve);
      for (unsigned run = 0; run < 2; ++run) {
        const auto result = index.Recover(0);
        CHECK(std::holds_alternative<Source>(result));
        const auto& source = std::get<Source>(result);
        CHECK(!source.store_bits && !source.store_input && !source.stateful.result_bits);
        CHECK(source.text.find("return function_1(s);") != std::string::npos);
        for (unsigned site : {2, 3})
          CHECK(std::get<Failure>(index.Recover(site)).reason == "unproven_callee");
      }
    }
  }
  // Two simultaneous readers must see the same scalar proof on the cold
  // and cached paths. A bare tail can forward the contract through a chain.
  constexpr std::uint8_t tail[] = {4, 0, 0, 0x14};  // b .+16
  constexpr std::uint8_t sum[] = {0, 0, 1, 0x0b, 0xc0, 3, 0x5f, 0xd6};
  {
    // Save LR; BL sum; ADD X2,X0,X1; restore LR; RET.
    constexpr std::uint8_t consume[] = {
        0xfe, 0x0f, 0x1f, 0xf8, 5, 0, 0, 0x94, 2, 0, 1, 0x8b,
        0xfe, 0x07, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    const Function pair[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, consume, {}},
        {VirtualAddress{24}, Evidence::kDefinedFunction, {}, sum, {}}};
    const native::CallIndex index(pair, native::AddressModel::kFixed, target, solve);
    const auto caller = std::get<Source>(index.Recover(0));
    CHECK(caller.stateful.inputs == 3 && caller.stateful.wide_inputs == 2);
    CHECK(!caller.adapter_commits_result);
    CHECK(caller.text.find("call_result2 = scalar_1(input0, u32(input1));\n  s.x0 = call_result2;") !=
          std::string::npos);
    CHECK(caller.text.find("s.x2 = u64(call_result2) + input1;") != std::string::npos);
    CHECK(caller.text.find("return call_result2;") != std::string::npos);
    CHECK(caller.text.find("return u32(s.x0);") == std::string::npos);
    CHECK(caller.text.find("= scalar_1(") == caller.text.rfind("= scalar_1("));

    // The index extension and the architectural destination independently
    // determine the reader signature. LDRSB W0 still returns a 32-bit value.
    constexpr std::uint8_t word[] = {0x60, 0x58, 0x64, 0xb8, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t signed_byte[] = {0x60, 0xc8, 0xe4, 0x38, 0xc0, 3, 0x5f, 0xd6};
    constexpr std::uint8_t wide[] = {0x60, 0xd8, 0x64, 0xf8, 0xc0, 3, 0x5f, 0xd6};
    auto check_reader = [&](Bytes code, std::string result, std::string index_type) {
      const Function functions[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, consume, {}},
          {VirtualAddress{24}, Evidence::kDefinedFunction, {}, code, {}}};
      const auto signature = result + " read_1(RegisterState&, u64, " + index_type + ");";
      const auto definition = result + " read_1(RegisterState& s, const u64 address3, const " +
                              index_type + " index4)";
      const auto invocation = "read_1(s, s.x3, " + index_type + "(s.x4));";
      for (bool warm : {false, true}) {
        const native::CallIndex readers(functions, native::AddressModel::kFixed, target, solve);
        auto leaf = [&] {
          auto source = std::get<Source>(readers.Recover(1));
          CHECK(source.load_result == 0 && source.indexed_accesses.size() == 1);
          const auto& term = source.indexed_accesses.front().index;
          CHECK(term.input == 4 && term.width == 32 && term.sign == (index_type == "std::int32_t"));
          arm64::DefineFunction(source, 1);
          CHECK(source.text.find(definition) != std::string::npos);
          CHECK(source.text.find("s.x0 = " + invocation) != std::string::npos);
        };
        if (warm) leaf();
        const auto caller_source = std::get<Source>(readers.Recover(0));
        CHECK(!caller_source.stateful.result_bits);
        const auto& body = caller_source.text;
        CHECK(body.find(signature) != std::string::npos);
        CHECK(body.find("const " + result + " call_result2 = " + invocation + "\n  s.x0 = call_result2;") !=
              std::string::npos);
        const auto operand = result == "u32" ? "u64(call_result2)" : "call_result2";
        CHECK(body.find(std::string("s.x2 = ") + operand + " + s.x1;") != std::string::npos);
        leaf();
        CHECK(std::get<Source>(readers.Recover(0)).text == body);
      }
    };
    check_reader(word, "u32", "u32");
    check_reader(signed_byte, "u32", "std::int32_t");
    check_reader(wide, "u64", "std::int32_t");
  }
  for (bool warm : {false, true}) {
    Function chain[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, sum, {}}};
    const native::CallIndex index(chain, native::AddressModel::kFixed,
                                  target, solve);
    if (warm) CHECK(std::get<Source>(index.Recover(2)).scalar.inputs == 3);
    auto caller = [&] { return std::get<Source>(index.Recover(0)); };
    auto reader = std::async(std::launch::async, caller);
    const auto cold = caller();
    CHECK(!cold.scalar.result_bits);
    CHECK(cold.stateful.inputs == 3 && !cold.stateful.wide_inputs);
    CheckStatefulCallResult(cold, 32, "scalar_1(input0, input1);");
    CHECK(cold.text == reader.get().text && cold.text == caller().text);
    const auto forward = std::get<Source>(index.Recover(1));
    CHECK(forward.scalar.inputs == 3 && !forward.scalar.wide_inputs);
    CHECK(forward.scalar.result_bits == 32 && forward.scalar.result_register == 0);
    CHECK(forward.text.find("return scalar_2(input0, input1);") !=
          std::string::npos);
  }
  // add x0,x2,#1; b sum. Only W0 reaches sum, so the entry X0 is
  // killed and both upstream readers must request W1 and W2.
  constexpr std::uint8_t prepared[] = {0x40, 4, 0, 0x91, 3, 0, 0, 0x14};
  for (bool warm : {false, true}) {
    Function chain[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, prepared, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, sum, {}}};
    const native::CallIndex index(chain, native::AddressModel::kFixed,
                                  target, solve);
    if (warm) CHECK(std::get<Source>(index.Recover(1)).scalar.inputs == 6);
    auto caller = [&] { return std::get<Source>(index.Recover(0)); };
    auto reader = std::async(std::launch::async, caller);
    const auto first = caller();
    CHECK(first.text == reader.get().text && first.text == caller().text);
    CHECK(first.stateful.inputs == 6 && !first.stateful.wide_inputs);
    CheckStatefulCallResult(first, 32, "scalar_1(input1, input2);");
    const auto wrapper = std::get<Source>(index.Recover(1));
    CHECK(wrapper.scalar.inputs == 6 && !wrapper.scalar.wide_inputs);
    CHECK(wrapper.scalar.result_bits == 32);
    CHECK(wrapper.text.find("return scalar_2(u32(result), input1);") !=
          std::string::npos);
  }
  // AND X0,X0,#mask; RET. An all-ones logical immediate is reserved,
  // so use ADD X0,X0,#1 for the full-width leaf.
  constexpr std::uint8_t full[] = {0, 4, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
  for (unsigned bits = 1; bits <= 64; ++bits) {
    const unsigned bucket = ExpectedInputBucket(bits);
    const unsigned parameter = bucket == 1 ? 8 : bucket;
    const std::string type = parameter < 32 ? "std::uint" + std::to_string(parameter) + "_t"
                                          : parameter == 32 ? "u32" : "u64";
    const auto header = "u64 scalar_2(" + type + (parameter < 32 ? " low0)" : " input0)");
    const auto argument = [&](const std::string& value) {
      return parameter < 32 ? type + "(u32(" + value + "))"
                            : parameter == 32 ? "u32(" + value + ")" : value;
    };
    const std::uint8_t masked[] = {
        0, static_cast<std::uint8_t>((bits - 1) << 2), 0x40, 0x92, 0xc0, 3, 0x5f, 0xd6};
    // Shift the highest demanded bit across the W/X boundary. Wider
    // masks already reach the high word, so forward via ADD X0,X2,#1.
    for (unsigned demand = std::max(32u, bits); demand <= std::max(33u, bits); ++demand) {
      const bool wide = demand > 32;
      const auto distance = static_cast<std::uint8_t>(demand - bits);
      const std::uint8_t shifted[] = {
          0x40, 0xfc, static_cast<std::uint8_t>(0x40 | distance), 0xd3, 3, 0, 0, 0x14};
      for (bool warm : {false, true}) {
        Function chain[] = {
            {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
            {VirtualAddress{16}, Evidence::kDefinedFunction, {},
             distance ? Bytes{shifted} : Bytes{prepared}, {}},
            {VirtualAddress{32}, Evidence::kDefinedFunction, {},
             bits == 64 ? Bytes{full} : Bytes{masked}, {}}};
        const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
        auto recover = [&](unsigned slot) {
          auto result = index.Recover(slot);
          if (const auto* failure = std::get_if<artifact::Failure>(&result)) {
            std::cerr << "slot " << slot << " offset " << failure->offset << " "
                      << failure->reason << '\n';
            CHECK(false);
          }
          return std::get<Source>(std::move(result));
        };
        auto check_leaf = [&] {
          auto leaf = recover(2);
          CHECK(leaf.scalar.inputs == 1 && leaf.scalar.wide_inputs == (bits > 32 ? 1u : 0u));
          CHECK(leaf.scalar.DemandWidth(0) == bits);
          CHECK(leaf.scalar.RequiredWidth(0) == bucket);
          CHECK(leaf.scalar.ParameterBits(0) == parameter);
          const auto body = leaf.text;
          arm64::DefineFunction(leaf, 2);
          const auto prologue = parameter < 32 ? "  const u32 input0 = low0;\n" : "";
          CHECK(leaf.text.find(header + " {\n" + prologue + body) != std::string::npos);
          CHECK(leaf.text.find("s.x0 = scalar_2(" + argument("s.x0") + ");") != std::string::npos);
        };
        if (warm) check_leaf();
        auto caller = [&] {
          const auto outer = recover(0);
          const auto wrapper = recover(1);
          CHECK(wrapper.scalar.inputs == 4 && wrapper.scalar.wide_inputs == (wide ? 4u : 0u));
          CHECK(wrapper.scalar.result_bits == 64 && wrapper.scalar.result_register == 0);
          CHECK(wrapper.scalar.DemandWidth(2) == demand);
          CHECK(wrapper.scalar.RequiredWidth(2) == (wide ? 64u : 32u));
          CHECK(wrapper.scalar.ParameterBits(2) == (wide ? 64u : 32u));
          CHECK(wrapper.text.find(header + ";") != std::string::npos);
          CHECK(wrapper.text.find("return scalar_2(" + argument("result") + ");") !=
                std::string::npos);
          return outer;
        };
        auto reader = std::async(std::launch::async, caller);
        const auto first = caller();
        CHECK(first.text == reader.get().text && first.text == caller().text);
        CHECK(first.stateful.inputs == 4 && first.stateful.wide_inputs == (wide ? 4u : 0u));
        CheckStatefulCallResult(first, 64, "scalar_1(input2);");
        check_leaf();
      }
    }
  }
  // A second published result must preserve the leaf's precise input demand
  // through both the cached summary and a concurrent cold recovery.
  auto masked_chain = [&](Bytes wrapper_code, Bytes leaf_code, unsigned output,
                          unsigned leaf_input, unsigned leaf_width, unsigned input,
                          unsigned width, const char* invocation) {
    auto signature = [&](const Source& source, unsigned slot, unsigned required) {
      const auto& facts = source.computation;
      CHECK(!source.scalar.result_bits && source.extra_outputs == (1u << output));
      CHECK(facts.result_register == 0 && facts.result_bits == 64);
      CHECK(facts.inputs == (1u << slot) && facts.DemandWidth(slot) == required);
      CHECK(facts.RequiredWidth(slot) == ExpectedInputBucket(required));
      CHECK(facts.ParameterBits(slot) == (required <= 8 ? 8u : ExpectedInputBucket(required)));
      CHECK(facts.wide_inputs == (required > 32 ? 1u << slot : 0u));
    };
    for (bool warm : {false, true}) {
      Function chain[] = {
          {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
          {VirtualAddress{16}, Evidence::kDefinedFunction, {}, wrapper_code, {}},
          {VirtualAddress{32}, Evidence::kDefinedFunction, {}, leaf_code, {}}};
      const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
      auto recover = [&](unsigned slot) { return std::get<Source>(index.Recover(slot)); };
      if (warm) signature(recover(2), leaf_input, leaf_width);
      auto caller = [&] { return recover(0); };
      auto reader = std::async(std::launch::async, caller);
      const auto first = caller();
      CHECK(first.text == reader.get().text && first.text == caller().text);
      CheckStatefulCallResult(first, 64, invocation);
      const auto& caller_signature = first.stateful;
      CHECK(caller_signature.inputs == (1u << input));
      CHECK(caller_signature.wide_inputs == (width > 32 ? 1u << input : 0u));
      signature(recover(2), leaf_input, leaf_width);
      signature(recover(1), input, width);
    }
  };
  // AND X0,X0,#mask; ADD X1,X0,#1; RET. Both outputs depend on exactly
  // the masked bits. LSR moves the highest required X2 bit across bit 31.
  for (unsigned bits : {1u, 2u, 5u, 6u, 8u, 9u, 13u, 16u, 17u, 23u, 31u}) {
    const std::uint8_t leaf[] = {
        0, static_cast<std::uint8_t>((bits - 1) << 2), 0x40, 0x92,
        1, 4, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
    for (unsigned width : {32u, 33u}) {
      const auto distance = static_cast<std::uint8_t>(0x40 | (width - bits));
      const std::uint8_t shifted[] = {0x40, 0xfc, distance, 0xd3, 3, 0, 0, 0x14};
      masked_chain(shifted, leaf, 1, 0, bits, 2, width, "compute_1(input2, s.x1);");
    }
  }

  // AND X0,X7,#255; ADD X17,X0,#1; RET. Forward the highest packed slot.
  constexpr std::uint8_t low_byte[] = {
      0xe0, 0x1c, 0x40, 0x92, 0x11, 4, 0, 0x91, 0xc0, 3, 0x5f, 0xd6};
  masked_chain(tail, low_byte, 17, 7, 8, 7, 8, "compute_1(std::uint8_t(input7), s.x17);");

  // Sparse input, high output bits and reverse definition order.
  // ADD X17,X7,#1; ADD W9,W17,#2; ADD X0,X17,X9; RET.
  constexpr std::uint8_t sparse_outputs[] = {
      0xf1, 4, 0, 0x91, 0x29, 0x0a, 0, 0x11, 0x20, 2, 9, 0x8b, 0xc0, 3, 0x5f, 0xd6};
  // A multi-result signature must not consume independent effect facts.
  // Withdraw each subset at the leaf, then observe the tail and its caller.
  static thread_local unsigned withdrawn;
  constexpr auto observe_multiple = [](const native::Flow& flow, const native::Target& machine,
                                       native::detail::CallEffects& effects) {
    incoming = effects.guarantees;
    auto result = native::detail::Solve<abi::Aapcs64>(flow, machine, effects);
    if (flow.calls.empty()) {
      if (withdrawn & 1) effects.guarantees.Revoke(Guarantee::kNoMemoryRead);
      if (withdrawn & 2) effects.guarantees.Revoke(Guarantee::kNoMemoryWrite);
      if (withdrawn & 4) effects.guarantees.Revoke(Guarantee::kTerminates);
    }
    return result;
  };
  for (unsigned mask = 0; mask != 8; ++mask) {
    const Function chain[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, sparse_outputs, {}}};
    const native::CallIndex index(chain, native::AddressModel::kFixed, target, observe_multiple);
    auto check = [&] {
      withdrawn = mask;
      const auto caller = std::get<Source>(index.Recover(0));
      CHECK(incoming.NoAbruptExit());
      CHECK(incoming.Proves(Guarantee::kNoMemoryRead) == !(mask & 1));
      CHECK(incoming.Proves(Guarantee::kNoMemoryWrite) == !(mask & 2));
      CHECK(incoming.Proves(Guarantee::kTerminates) == !(mask & 4));
      CheckStatefulCallResult(caller, 64, "compute_1(input7, s.x9, s.x17);");
      return caller.text;
    };
    auto reader = std::async(std::launch::async, check);
    const auto first = check();
    CHECK(first == reader.get() && first == check());
  }
  {
    Function chain[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, tail, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, sparse_outputs, {}}};
    const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
    const auto leaf = std::get<Source>(index.Recover(2));
    CHECK(leaf.computation.inputs == 128 && leaf.computation.wide_inputs == 128);
    CHECK(leaf.extra_outputs == ((1u << 9) | (1u << 17)));
    const auto wrapper = std::get<Source>(index.Recover(1));
    CHECK(wrapper.extra_outputs == leaf.extra_outputs);
    CHECK(wrapper.text.find("return compute_2(input7, output9, output17);") != std::string::npos);
    const auto caller = std::get<Source>(index.Recover(0));
    CHECK(caller.stateful.wide_inputs == 128);
    CheckStatefulCallResult(caller, 64, "compute_1(input7, s.x9, s.x17);");
  }
  // Increment W1 or X1, then add the updated register to W0 or X0.
  // X1 is both a by-value input and the storage for a separate output.
  struct ComputationCase {
    std::uint8_t increment, add;
    unsigned bits, wide;
  };
  constexpr ComputationCase computations[] = {
      {0x11, 0x0b, 32, 0}, {0x11, 0x8b, 64, 1},
      {0x91, 0x0b, 32, 2}, {0x91, 0x8b, 64, 3}};
  for (const auto& test : computations) {
    const std::uint8_t update[] = {0x21, 4, 0, test.increment, 0, 0, 1, test.add,
                                   0xc0, 3, 0x5f, 0xd6};
    auto exported = [&](const Source& source) {
      CHECK(!source.scalar.result_bits && source.extra_outputs == (1u << 1));
      CHECK(source.computation.result_register == 0 &&
            source.computation.result_bits == test.bits);
      CHECK(source.computation.inputs == 3 && source.computation.wide_inputs == test.wide);
    };
    auto state_only = [](const Source& source) {
      CHECK(!source.scalar.result_bits && !source.computation.result_bits &&
            !source.extra_outputs);
    };
    for (bool bare : {true, false}) {
      for (bool warm : {false, true}) {
        Function chain[] = {
            {VirtualAddress{0}, Evidence::kDefinedFunction, {}, call, {}},
            {VirtualAddress{16}, Evidence::kDefinedFunction, {},
             bare ? Bytes{tail} : Bytes{prepared}, {}},
            {VirtualAddress{32}, Evidence::kDefinedFunction, {}, update, {}}};
        const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
        if (warm) exported(std::get<Source>(index.Recover(2)));
        auto caller = [&] {
          auto source = std::get<Source>(index.Recover(0));
          state_only(source);
          CHECK(source.stateful.inputs == (bare ? 3u : 6u));
          CHECK(source.stateful.wide_inputs ==
                (bare ? test.wide : (test.wide & 2) | ((test.wide & 1) << 2)));
          return source;
        };
        auto reader = std::async(std::launch::async, caller);
        const auto first = caller();
        CHECK(first.text == reader.get().text && first.text == caller().text);
        exported(std::get<Source>(index.Recover(2)));
        const auto wrapper = std::get<Source>(index.Recover(1));
        if (bare) {
          exported(wrapper);
          CHECK(wrapper.text.find("return compute_2(input0, input1, output1);") !=
                std::string::npos);
          CheckStatefulCallResult(first, test.bits, "compute_1(input0, input1, s.x1);");
        } else {
          // The prepared X0 replaces input0. Demand on the worker's first
          // argument determines how much of input2 reaches the helper.
          const bool wide0 = test.wide & 1;
          const bool wide1 = test.wide & 2;
          CHECK(!wrapper.scalar.result_bits && wrapper.extra_outputs == 2);
          CHECK(wrapper.computation.result_register == 0 &&
                wrapper.computation.result_bits == test.bits);
          CHECK(wrapper.computation.inputs == 6);
          CHECK(wrapper.computation.wide_inputs == ((wide1 ? 2u : 0u) | (wide0 ? 4u : 0u)));
          const auto invoke = wrapper.text.find(
              wide0 ? "return compute_2(result, input1, output1);"
                    : "return compute_2(u32(result), input1, output1);");
          CHECK(invoke != std::string::npos && wrapper.text.find("input2") < invoke);
          CheckStatefulCallResult(first, test.bits, "compute_1(input1, input2, s.x1);");
          CHECK(first.text.find("function_1(s);") == std::string::npos);
        }
      }
    }
  }
  {
    // X1 = X2 + 1 is dead because the worker replaces X1 without reading it.
    // The worker still consumes X0, so killing only unread X0 would miss this.
    constexpr std::uint8_t prepare[] = {0x41, 4, 0, 0x91, 3, 0, 0, 0x14};
    constexpr std::uint8_t replace[] = {1, 0x10, 0, 0x91, 0x20, 0, 0, 0xca,
                                         0xc0, 3, 0x5f, 0xd6};
    Function chain[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, prepare, {}},
        {VirtualAddress{16}, Evidence::kDefinedFunction, {}, replace, {}}};
    const native::CallIndex index(chain, native::AddressModel::kFixed, target, solve);
    const auto wrapper = std::get<Source>(index.Recover(0));
    CHECK(wrapper.computation.inputs == 1 && wrapper.computation.wide_inputs == 1);
    CHECK(wrapper.extra_outputs == 2 && !wrapper.scalar.result_bits);
    CHECK(wrapper.text.find("input2") == std::string::npos);
    CHECK(wrapper.text.find("u64 result") == std::string::npos);
    CHECK(wrapper.text.find("return compute_1(input0, output1);") != std::string::npos);
  }
  // Same caller and private-write result, different completion proofs.
  // A cleanup target after RET is not reachable through ordinary flow.
  constexpr std::uint8_t protected_call[] = {
      0xfe, 0x0f, 0x1f, 0xf8, 7,    0, 0,    0x94, 0xfe, 7, 0x41, 0xf8,
      0xc0, 3,    0x5f, 0xd6, 0xfe, 7, 0x41, 0xf8, 0xc0, 3, 0x5f, 0xd6};
  constexpr std::uint8_t read[] = {0, 0, 0x40, 0xf9, 0xc0, 3, 0x5f, 0xd6};
  for (bool fault : {false, true}) {
    for (bool warm : {false, true}) {
      Function pair[] = {{VirtualAddress{0},
                          Evidence::kDefinedFunction,
                          {},
                          protected_call,
                          {}},
                         {VirtualAddress{32},
                          Evidence::kDefinedFunction,
                          {},
                          fault ? Bytes{read} : Bytes{ret},
                          {}}};
      pair[0].exceptions = std::make_shared<const ExceptionTable>(
          ExceptionTable{{{4, 8, 16}}, true, {{4, 8, 31, 16, {{30, -16}}}}});
      const native::CallIndex index(pair, native::AddressModel::kFixed, target,
                                    solve);
      auto leaf = [&] {
        return std::holds_alternative<Source>(index.Recover(1));
      };
      if (warm) CHECK(leaf());
      auto caller = [&] {
        auto result = index.Recover(0);
        if (!fault) return std::holds_alternative<Source>(result);
        auto* error = std::get_if<Failure>(&result);
        return error && error->offset == 4 &&
               error->reason == "unmodeled_exception_cleanup";
      };
      auto reader = std::async(std::launch::async, caller);
      CHECK(caller());
      CHECK(reader.get());
      CHECK(leaf());
      CHECK(caller());
    }
  }
  std::vector<Function> functions;
  for (unsigned i = 0; i < 4096; ++i)
    functions.push_back(
        {VirtualAddress{16u * i}, Evidence::kDefinedFunction, {}, call, {}});
  functions.push_back(
      {VirtualAddress{65536}, Evidence::kDefinedFunction, {}, ret, {}});
  {
    const native::CallIndex index(functions, native::AddressModel::kFixed,
                                  target, solve);
    auto run = [&] { return std::get<Source>(index.Recover(0)).text; };
    auto reader = std::async(std::launch::async, run);
    auto result = run();
    CHECK(reader.get() == result &&
          result.find("function_1(s)") != std::string::npos);
    CHECK(run() == result);
  }
  // Close the 4097-member component with a conditional return and a tail
  // edge back to address zero. Both readers start at different members.
  for (bool base_case : {true, false}) {
    std::array<std::uint8_t, 12> last{0x40, 0,    0,    0xb4, 0xff, 0xbf,
                                      0xff, 0x17, 0xc0, 3,    0x5f, 0xd6};
    if (!base_case) {
      // NOP removes the only reachable return independent of the cycle.
      last[0] = 0x1f;
      last[1] = 0x20;
      last[2] = 0x03;
      last[3] = 0xd5;
    }
    functions.back().code = last;
    const native::CallIndex index(functions, native::AddressModel::kFixed,
                                  target, solve);
    auto check = [&](std::size_t entry) {
      const auto result = index.Recover(entry);
      if (base_case)
        CHECK(std::holds_alternative<Source>(result));
      else
        CHECK(std::get<Failure>(result).reason == "unproven_callee");
    };
    auto reader = std::async(std::launch::async, check, 2048);
    check(0);
    reader.get();
    check(4096);
    check(0);
  }
  {
    // BL self, then BL leaf. The failure belongs to the recursive call
    // regardless of whether the leaf was already proven.
    constexpr std::uint8_t recursive[] = {
        0xfe, 0x0f, 0x1f, 0xf8, 0xff, 0xff, 0xff, 0x97, 6,    0,
        0,    0x94, 0xfe, 7,    0x41, 0xf8, 0xc0, 3,    0x5f, 0xd6};
    const Function pair[] = {
        {VirtualAddress{0}, Evidence::kDefinedFunction, {}, recursive, {}},
        {VirtualAddress{32}, Evidence::kDefinedFunction, {}, ret, {}}};
    const native::CallIndex index(pair, native::AddressModel::kFixed, target,
                                  solve);
    for (int pass = 0; pass < 2; ++pass) {
      auto failure = std::get<Failure>(index.Recover(0));
      CHECK(failure.reason == "unproven_callee" && failure.offset == 4);
      CHECK(std::holds_alternative<Source>(index.Recover(1)));
    }
  }
  functions.resize(2);
  functions.back().code = ret;
  auto rejected = [&](bool fixed) {
    native::CallIndex index(
        functions,
        fixed ? native::AddressModel::kFixed : native::AddressModel::kSections,
        target, solve);
    return std::get<Failure>(index.Recover(0)).reason;
  };
  CHECK(rejected(false) == "unverified_call_address");
  functions.push_back(functions.back());
  CHECK(rejected(true) == "unresolved_call_target");
  functions.pop_back();
  functions.front().start = VirtualAddress{UINT64_MAX - 19};
  CHECK(rejected(true) == "unresolved_call_target");
  functions.front().start = VirtualAddress{UINT64_MAX - 15};
  CHECK(rejected(true) == "unverified_call_address");
  auto backwards = std::to_array(call);
  backwards[4] = 0xfe;
  backwards[5] = backwards[6] = 0xff;
  backwards[7] = 0x97;
  functions.front().start = VirtualAddress{0};
  functions.front().code = backwards;
  CHECK(rejected(true) == "call_address_overflow");
}

void TestRanges() {
  std::vector<std::uint8_t> input(64);
  input[0] = 127;
  input[1] = 'E';
  input[2] = 'L';
  input[3] = 'F';
  input[4] = 2;
  input[5] = 1;
  input[6] = 1;
  input[16] = 1;
  input[18] = 183;
  input[20] = 1;
  input[52] = 64;
  input[58] = 64;
  input[60] = 1;
  for (unsigned i = 40; i < 48; ++i) input[i] = 255;
  for (unsigned n = 0; n <= 64; ++n) {
    const auto result = elf::Parse(artifact::Bytes(input).first(n));
    CHECK(std::holds_alternative<elf::Error>(result));
  }
  for (unsigned size : {200, 201, 402, 804, 1608}) {
    std::vector<std::uint8_t> code;
    for (unsigned i = 1; i < size; ++i)
      code.insert(code.end(), {0x00, 0x04, 0x00, 0x91});
    code.insert(code.end(), {0xc0, 0x03, 0x5f, 0xd6});
    const auto result = native::Recover<abi::Aapcs64>(
        code,
        {*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render});
    CHECK(std::get<native::Source>(result).instructions == size);
  }
}
// Batch mode for the independent XML inventory. The driver owns expected
// profiles and feature boundaries. This side only reports the actual lift.
int ProbeProfiles() {
  std::string profile, prior;
  native::Decoder decode;
  std::uint32_t word;
  while (std::cin >> profile) {
    if (!(std::cin >> word)) return 1;
    if (profile != prior) {
      auto selected = arm64::SelectDecoder(profile);
      if (!selected) {
        std::cerr << "invalid test profile " << profile << '\n';
        return 1;
      }
      decode = std::move(*selected);
      prior = profile;
    }
    const auto result = decode(word, 0);
    if (const auto* fail = std::get_if<native::Failure>(&result)) {
      std::cout << fail->reason << '\n';
      continue;
    }
    const auto op = std::get<native::Operation>(result).op;
    std::cout << (op == Op::kNop ? "nop"
                  : op == Op::kPrefetch ? "prefetch"
                  : op == Op::kRangePrefetch ? "range_prefetch"
                  : "accepted") << '\n';
  }
  return std::cin.eof() && std::cout ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--probe-profiles")
    return ProbeProfiles();
  if (argc != 1) return 1;
  ProcedureSlots();
  CheckStatementIsolation();
  CallbackPaths();
  CallViews();
  for (unsigned imm = 0; imm <= 0xffff; ++imm) {
    for (const bool breakpoint : {false, true}) {
      const auto word = breakpoint ? 0xd4200000u | (imm << 5) : imm;
      const auto decoded = arm64::Baseline(word, 4);
      const auto* op = std::get_if<native::Operation>(&decoded);
      const auto expected = breakpoint ? Op::kSoftwareBreakpoint
                                       : Op::kUndefinedInstruction;
      CHECK(op && op->op == expected && op->value == imm);
      CHECK(native::LocalPath(op->op) == ir::NormalPath::kTerminal);
      const auto effect = native::ProjectEffects(*op);
      CHECK(effect.abrupt == ir::Completion::kAlwaysFault && effect.Observable());
      CHECK(!effect.Normal().Observable() && !effect.BeforeAbrupt().Observable());
      CHECK(!effect.FaultAt(0) && op->PreservesRegisterFile());
    }
    CHECK(std::holds_alternative<native::Failure>(
        arm64::Baseline(0xd4200001u | (imm << 5), 4)));
    CHECK(std::holds_alternative<native::Failure>(
        arm64::Baseline(0x10000 | imm, 4)));
  }
  for (unsigned low = 1; low < 32; ++low)
    CHECK(std::holds_alternative<native::Failure>(
        arm64::Baseline(0xd43fffe0u | low, 4)));
  {
    using namespace std::literals;
    const std::array gates{"rcpc"sv, "rcpc3"sv, "rcpc2"sv, "bti"sv, "pauth-lr"sv};
    auto combined = arm64::ReplayDecoder("arm64+bti+pauth", gates);
    CHECK(combined && combined->first == "arm64+rcpc3+pauth-lr+bti");
    auto reverse = gates;
    std::ranges::reverse(reverse);
    auto alternate = arm64::ReplayDecoder("arm64", reverse);
    CHECK(alternate && alternate->first == combined->first);
    CHECK(!arm64::ReplayDecoder("arm64+bti+bti", gates));
    CHECK(!arm64::ReplayDecoder("arm64", std::array{"bad"sv}));
    CHECK(!arm64::ReplayDecoder("arm64", {}));
    CHECK(!arm64::SelectDecoder("arm64+rcpc+rcpc3"));
  }
  const auto scalable = arm64::SelectDecoder("arm64+sve");
  CHECK(scalable.has_value());
  for (unsigned size = 0; size < 4; ++size) {
    for (unsigned mul = 0; mul < 16; ++mul) {
      for (unsigned pattern = 0; pattern < 32; ++pattern) {
        for (unsigned rd = 0; rd < 32; ++rd) {
          const auto w = 0x0420e000u | (size << 22) | (mul << 16) | (pattern << 5) | rd;
          CHECK(std::get<native::Failure>(arm64::Baseline(w, 0)).reason == "requires_sve");
          const auto decoded = (*scalable)(w, 0);
          const auto* op = std::get_if<native::Operation>(&decoded);
          CHECK(op && op->op == Op::kScalableElementCount && op->dst == rd && op->bits == 64);
          CHECK(op->element_bits == (8u << size) && op->value == pattern && op->displacement == mul + 1);
          CHECK(arm64::MatchesScalableCount(w, *op) && !native::OpenStep{}.MatchesBoundary(*op));
          CHECK(!arm64::MatchesScalableCount(w ^ 32, *op) && !arm64::MatchesScalableCount(w ^ 1, *op));
          CHECK(!op->flags && !op->AdjustsStack());
          const auto effects = native::ProjectEffects(*op);
          CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
          CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
          CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().memory.Accesses());
        }
      }
    }
  }
  for (int scale = -32; scale <= 31; ++scale) {
    for (unsigned rd = 0; rd < 32; ++rd) {
      const auto w = 0x04bf5000u | ((static_cast<unsigned>(scale) & 63) << 5) | rd;
      CHECK(std::get<native::Failure>(arm64::Baseline(w, 0)).reason == "requires_sve");
      const auto decoded = (*scalable)(w, 0);
      const auto* op = std::get_if<native::Operation>(&decoded);
      CHECK(op && op->op == Op::kScalableElementCount && op->dst == rd && op->bits == 64);
      CHECK(op->element_bits == 8 && op->value == 31 && op->displacement == scale);
      CHECK(arm64::MatchesScalableCount(w, *op) && !arm64::MatchesScalableCount(w ^ 1024, *op));
      auto changed = *op;
      changed.displacement = INT64_MIN;
      CHECK(!arm64::MatchesScalableCount(w, changed));
      CHECK(!op->flags && !op->AdjustsStack());
      const auto effects = native::ProjectEffects(*op);
      CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault &&
            effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
    }
  }
  for (const auto [opcode, width] : {std::pair{0x04205000u, 8u}, std::pair{0x04605000u, 64u}}) {
    for (int scale = -32; scale < 32; ++scale) {
      for (unsigned rn = 0; rn < 32; ++rn) {
        for (unsigned rd = 0; rd < 32; ++rd) {
          const auto w = opcode | (rn << 16) | ((static_cast<unsigned>(scale) & 63) << 5) | rd;
          CHECK(std::get<native::Failure>(arm64::Baseline(w, 0)).reason == "requires_sve");
          const auto decoded = (*scalable)(w, 0);
          const auto* op = std::get_if<native::Operation>(&decoded);
          CHECK(op && op->op == Op::kScalableLengthAdd && op->bits == 64);
          CHECK(op->dst == rd && op->left == rn && op->left_stack == (rn == 31));
          CHECK(op->destination_stack == (rd == 31) && op->AdjustsStack() == (rd == 31));
          CHECK(op->value == 31 && op->element_bits == width && op->displacement == scale && !op->flags);
          CHECK(arm64::MatchesScalableCount(w, *op) == (rd != 31));
          CHECK(!arm64::MatchesScalableCount(w ^ (1u << 16), *op));
          auto changed = *op;
          changed.left_stack = !op->left_stack;
          CHECK(!arm64::MatchesScalableCount(w, changed));
          changed = *op;
          changed.destination_stack = !op->destination_stack;
          CHECK(!arm64::MatchesScalableCount(w, changed));
          const auto effects = native::ProjectEffects(*op);
          CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault &&
                effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
        }
      }
    }
  }
  for (unsigned size = 0; size < 4; ++size) {
    for (auto [opcode, direction] : {std::pair{0x0430e000u, 1}, std::pair{0x0430e400u, -1}}) {
      for (int scale = 1; scale <= 16; ++scale) {
        for (unsigned pattern = 0; pattern < 32; ++pattern) {
          for (unsigned reg = 0; reg < 32; ++reg) {
            const auto w = opcode | (size << 22) | (static_cast<unsigned>(scale - 1) << 16) |
                           (pattern << 5) | reg;
            CHECK(std::get<native::Failure>(arm64::Baseline(w, 0)).reason == "requires_sve");
            const auto decoded = (*scalable)(w, 0);
            const auto* op = std::get_if<native::Operation>(&decoded);
            CHECK(op && op->op == Op::kScalableLengthAdd && op->bits == 64);
            CHECK(op->dst == reg && op->left == reg && !op->AdjustsStack() && !op->left_stack);
            CHECK(op->element_bits == (8u << size) && op->value == pattern &&
                  op->displacement == direction * scale && !op->flags);
            CHECK(arm64::MatchesScalableCount(w, *op) && !arm64::MatchesScalableCount(w ^ 1024, *op));
            auto changed = *op;
            changed.left ^= 1;
            CHECK(!arm64::MatchesScalableCount(w, changed));
            const auto effects = native::ProjectEffects(*op);
            CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault &&
                  effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
          }
        }
      }
    }
  }
  for (unsigned kind = 0; kind < 4; ++kind) {
    for (unsigned wide = 0; wide < 2; ++wide) {
      for (unsigned size = 0; size < 4; ++size) {
        for (unsigned left : {0u, 30u, 31u}) {
          const auto word = 0x2520040fu | (size << 22) | (30u << 16) | (wide << 12) |
                            ((kind >> 1) << 11) | (left << 5) | ((kind & 1) << 4);
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
          const auto decoded = (*scalable)(word, 0);
          const auto* op = std::get_if<native::Operation>(&decoded);
          CHECK(op && op->ScalableWhile() && op->dst == 15 && op->left == left && op->right == 30);
          CHECK(op->op == ((kind & 1) ? Op::kScalableWhileLessEqual : Op::kScalableWhileLess));
          CHECK(op->unsigned_integer == (kind >= 2) && op->bits == (wide ? 64u : 32u));
          CHECK(op->element_bits == (8u << size) && op->flags && !op->GeneralData());
          CHECK(!op->HasFixedDataResult() && !op->ReadsScalablePredicates());
          const auto reads = native::DescribeScalarReads(*op, arm64::kRegisters);
          const auto mask = (1u << 30) | (left == 0 ? 1u : 0u);
          CHECK(reads && reads->registers == mask && reads->wide == (wide ? mask : 0) && !reads->flags);
          const auto effects = native::ProjectEffects(*op);
          CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
          CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
          CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().other);
          CHECK(effects.Normal().other);
        }
      }
    }
  }
  for (unsigned bit : {10u, 13u, 14u, 15u, 21u}) {
    const auto decoded = (*scalable)(0x25200400u ^ (1u << bit), 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    CHECK(!op || !op->ScalableWhile());
  }
  // The adjacent Z-register forms are not scalar register updates.
  for (auto w : {0x0470c000u, 0x0470c400u}) {
    const auto decoded = (*scalable)(w, 0);
    CHECK(std::holds_alternative<native::Failure>(decoded));
  }
  for (unsigned pd = 0; pd < 16; ++pd) {
    const auto check_predicate = [&](std::uint32_t word, unsigned width,
                                     unsigned pattern, bool set_flags) {
      CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
      const auto decoded = (*scalable)(word, 0);
      const auto* op = std::get_if<native::Operation>(&decoded);
      CHECK(op && op->op == Op::kScalablePredicateInit && op->dst == pd && op->bits == 0);
      CHECK(op->data_view == native::RegisterView::kScalablePredicate);
      CHECK(!op->NoDataResult() && !op->HasFixedDataResult() && !op->GeneralData() &&
            !op->PreservesRegisterFile());
      CHECK(op->element_bits == width && op->value == pattern && !op->AdjustsStack());
      CHECK(op->flags == set_flags);
      const auto effects = native::ProjectEffects(*op);
      CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
      CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
      CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().memory.Accesses());
      CHECK(effects.Normal().other == set_flags && !effects.BeforeAbrupt().other);
    };
    check_predicate(0x2518e400u | pd, 0, 0, false);
    for (bool set_flags : {false, true})
      for (unsigned size = 0; size < 4; ++size)
        for (unsigned pattern = 0; pattern < 32; ++pattern) {
          const auto opcode = set_flags ? 0x2519e000u : 0x2518e000u;
          check_predicate(opcode | (size << 22) | (pattern << 5) | pd, 8u << size, pattern, set_flags);
        }
  }
  // PN and unused encodings around PTRUE/PTRUES/PFALSE are not P initializers.
  for (auto w : {0x25207810u, 0x2518e010u, 0x2519e010u, 0x2518e410u,
                 0x2558e400u, 0x2598e400u, 0x25d8e400u})
    CHECK(std::holds_alternative<native::Failure>((*scalable)(w, 0)));
  for (unsigned pg = 0; pg < 16; ++pg) {
    for (unsigned pn = 0; pn < 16; ++pn) {
      const auto check_inputs = [&](std::uint32_t word, unsigned width, bool test) {
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
        const auto decoded = (*scalable)(word, 0);
        const auto* op = std::get_if<native::Operation>(&decoded);
        CHECK(op && op->ReadsScalablePredicates() && op->left == pg && op->right == pn);
        CHECK(op->left_view == native::RegisterView::kScalablePredicate && op->element_bits == width);
        CHECK(op->op == (test ? Op::kScalablePredicateTest : Op::kScalablePredicateCount));
        CHECK(op->flags == test && op->HasFixedDataResult() != test && !op->AdjustsStack());
        CHECK(op->dst == (word & 31) && op->bits == (test ? 0u : 64u));
        const auto effects = native::ProjectEffects(*op);
        CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
        CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
        CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().memory.Accesses());
        CHECK(effects.Normal().other == test && !effects.BeforeAbrupt().other);
      };
      const auto inputs = (pg << 10) | (pn << 5);
      check_inputs(0x2550c000u | inputs, 8, true);
      for (unsigned size = 0; size < 4; ++size)
        for (unsigned rd = 0; rd < 32; ++rd)
          check_inputs(0x25208000u | (size << 22) | inputs | rd, 8u << size, false);
    }
  }
  for (auto w : {0x25208200u, 0x2550c001u, 0x2550c010u, 0x2550c200u})
    CHECK(std::holds_alternative<native::Failure>((*scalable)(w, 0)));
  using Logic = native::PredicateLogic;
  for (const auto [base, action] : {
           std::pair{0x25004000u, Logic::kAnd}, std::pair{0x25004010u, Logic::kBitClear},
           std::pair{0x25004200u, Logic::kXor}, std::pair{0x25004210u, Logic::kSelect},
           std::pair{0x25804000u, Logic::kOr}, std::pair{0x25804010u, Logic::kOrNot},
           std::pair{0x25804200u, Logic::kNor}, std::pair{0x25804210u, Logic::kNand}}) {
    for (bool set_flags : {false, true}) {
      const auto form = base | (static_cast<unsigned>(set_flags) << 22);
      for (unsigned packed = 0; packed < (1u << 16); ++packed) {
        const auto pd = packed & 15, pn = (packed >> 4) & 15;
        const auto pg = (packed >> 8) & 15, pm = (packed >> 12) & 15;
        const auto word = form | (pm << 16) | (pg << 10) | (pn << 5) | pd;
        const auto decoded = (*scalable)(word, 0);
        if (action == Logic::kSelect && set_flags) {
          CHECK(std::get<native::Failure>(decoded).reason == "unknown_encoding");
          continue;
        }
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
        const auto* op = std::get_if<native::Operation>(&decoded);
        CHECK(op && op->op == Op::kScalablePredicateLogic && op->predicate_logic == action);
        CHECK(op->dst == pd && op->left == pg && op->right == pn && op->extra == pm);
        CHECK(op->bits == 0 && op->element_bits == 8 && op->flags == set_flags);
        CHECK(op->data_view == native::RegisterView::kScalablePredicate &&
              op->left_view == native::RegisterView::kScalablePredicate &&
              !op->HasFixedDataResult() && !op->AdjustsStack());
        if (packed == 0) {
          const auto effects = native::ProjectEffects(*op);
          CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
          CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
          CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().memory.Accesses());
          CHECK(effects.Normal().other == set_flags && !effects.BeforeAbrupt().other);
        }
      }
    }
  }
  using Order = native::LanePermutation::Order;
  for (unsigned size = 0; size < 4; ++size) {
    for (unsigned pn = 0; pn < 16; ++pn) {
      for (unsigned pd = 0; pd < 16; ++pd) {
        const auto word = 0x05344000u | (size << 22) | (pn << 5) | pd;
        CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
        const auto decoded = (*scalable)(word, 0);
        const auto* op = std::get_if<native::Operation>(&decoded);
        CHECK(op && op->op == Op::kScalablePredicateReverse && op->PermutesScalablePredicates());
        CHECK(op->dst == pd && op->left == pn && op->element_bits == (8u << size));
        CHECK(!op->flags && !op->HasFixedDataResult() && op->ReadsScalableLength());
        CHECK(op->Permutation().order == Order::kReverse);
        const auto effects = native::ProjectEffects(*op);
        CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
        CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
        CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().memory.Accesses());
      }
    }
  }
  for (auto word : {0x05344010u, 0x05344200u, 0x05344400u, 0x05354000u}) {
    const auto decoded = (*scalable)(word, 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    CHECK(!op || op->op != Op::kScalablePredicateReverse);
  }
  for (const auto [base, order] : {std::pair{0x05204000u, Order::kZip},
                                  std::pair{0x05204800u, Order::kUnzip},
                                  std::pair{0x05205000u, Order::kTranspose}}) {
    for (unsigned part = 0; part < 2; ++part) {
      for (unsigned size = 0; size < 4; ++size) {
        const auto form = base | (part << 10) | (size << 22);
        for (unsigned packed = 0; packed < (1u << 12); ++packed) {
          const auto pd = packed & 15, pn = (packed >> 4) & 15, pm = packed >> 8;
          const auto word = form | (pm << 16) | (pn << 5) | pd;
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
          const auto decoded = (*scalable)(word, 0);
          const auto* op = std::get_if<native::Operation>(&decoded);
          CHECK(op && op->PermutesScalablePredicates() && op->ReadsScalableLength());
          CHECK(op->bits == 0 && op->element_bits == (8u << size) && !op->flags);
          CHECK(op->dst == pd && op->left == pn && op->right == pm);
          CHECK(op->left_view == native::RegisterView::kScalablePredicate && !op->HasFixedDataResult());
          const auto map = op->Permutation();
          CHECK(map.order == order && map.offset == part);
          if (packed == 0) {
            const auto effects = native::ProjectEffects(*op);
            CHECK(effects.Observable() && effects.abrupt == ir::Completion::kMayFault);
            CHECK(effects.Normal().reads_execution_state && !effects.Normal().memory.Accesses());
            CHECK(effects.BeforeAbrupt().reads_execution_state && !effects.BeforeAbrupt().memory.Accesses());
          }
        }
      }
    }
  }
  for (auto w : {0x05204010u, 0x05205010u, 0x05344400u}) {
    const auto decoded = (*scalable)(w, 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    CHECK(!op || !op->PermutesScalablePredicates());
  }
  for (bool load : {true, false}) {
    const auto base = load ? 0x85800000u : 0xe5800000u;
    for (int offset = -256; offset < 256; ++offset) {
      const auto imm = static_cast<unsigned>(offset) & 511;
      const auto form = base | ((imm >> 3) << 16) | ((imm & 7) << 10);
      for (unsigned rn = 0; rn < 32; ++rn) {
        for (unsigned pt = 0; pt < 16; ++pt) {
          const auto word = form | (rn << 5) | pt;
          CHECK(std::get<native::Failure>(arm64::Baseline(word, 0)).reason == "requires_sve");
          const auto decoded = (*scalable)(word, 0);
          const auto* op = std::get_if<native::Operation>(&decoded);
          CHECK(op && op->ScalablePredicateMemory() && op->ReadsScalableLength());
          CHECK(op->op == (load ? Op::kLoadScalablePredicate : Op::kStoreScalablePredicate));
          CHECK(op->dst == pt && op->left == rn && op->displacement == offset);
          CHECK(op->data_view == native::RegisterView::kScalablePredicate && !op->HasFixedDataResult());
          CHECK(op->memory.mode == native::AddressMode::kRuntimeScaled && op->memory.stack == (rn == 31));
          CHECK(!op->memory.Writeback() && !op->AdjustsStack() && !op->flags);
          if (pt == 0) {
            const auto envelope = op->RuntimeAccessEnvelope();
            CHECK(bool(envelope) == (rn != 31));
            if (envelope) {
              // Enumerate all legal lengths independently of the endpoint calculation.
              std::int64_t first = INT64_MAX, last = INT64_MIN;
              for (int bytes = 2; bytes <= 32; bytes += 2) {
                const std::int64_t start = offset * bytes;
                CHECK(envelope->Contains({start, start + bytes}));
                first = std::min(first, start);
                last = std::max(last, start + bytes);
              }
              CHECK(envelope->begin == first && envelope->end == last);
            }
            const auto effects = native::ProjectEffects(*op);
            for (const auto phase : {effects.Normal(), effects.BeforeAbrupt()}) {
              CHECK(phase.reads_execution_state && phase.memory.Reads() == load && phase.memory.Writes() != load);
              CHECK(phase.memory.sequence.count_is_runtime && phase.memory.sequence.step_bytes == 1);
              CHECK(!phase.memory.sequence.Bytes() && !phase.memory.sequence.At(0));
            }
            CHECK(effects.abrupt == ir::Completion::kMayFault && !effects.FaultAt(0));
          }
        }
      }
    }
  }
  {
    native::ScaledByteLimits unknown{};
    CHECK(!unknown.Envelope(0));
    native::ScaledByteLimits invalid{4, 2};
    CHECK(!invalid.Envelope(1));
    native::ScaledByteLimits valid{2, 32};
    CHECK(!valid.Envelope(INT64_MIN) && !valid.Envelope(INT64_MAX));
    CHECK(!valid.Envelope(1)->Translated(INT64_MAX));
    CHECK(!valid.Envelope(-1)->Translated(INT64_MIN));
  }
  for (auto w : {0x85800010u, 0xe5800010u, 0x85804000u, 0xe5804000u}) {
    const auto decoded = (*scalable)(w, 0);
    const auto* op = std::get_if<native::Operation>(&decoded);
    CHECK(!op || !op->ScalablePredicateMemory());
  }
  TestSystemAccess();
  TestSystemExceptions();
  TestScalarAddressing();
  TestMemoryControls();
  TestAccessPrivilege();
  TestGuardedStores();
  TestAuthenticatedBranches();
  TestAtomicBlocks();
  TestCheckedPointers();
  TestAllocationTags();
  TestLinkAuthentication();
  TestAuthenticatedLoads();
  TestPointerRegisters();
  TestCheckedAtomics();
  TestBulkTransfers();
  TestLscp();
  TestRcpc3();
  TestOpcodeEffects();
  TestVectorMemoryEffects();
  TestScalarLane();
  TestScalarSaturation();
  TestSharedReturnPath();
  TestFoldedRegisterCopies();
  TestTakenEdgeEvidence();
  TestOpenOperandEvidence();
  TestOpenLoopLayouts();
  TestOpenControlReplay();
  TestProjectedGuardOwnership();
  TestJoinOwnership();
  TestRegisterExitEdges();
  TestSelectInputs();
  TestScalarBindings();
  TestPackedInputs();
  TestScalarComputation();
  TestScalarInlining();
  TestScalarRuns();
  TestScalarInterface();
  TestScalarBitDemand();
  TestVariableShiftDemand();
  TestShiftCountMerge();
  TestScalarPredicateDemand();
  TestLiveScalarRequirements();
  TestCommonScalarReturn();
  TestFeasibleScalarReturns();
  TestScalarEdgeFacts();
  TestChainedScalarFacts();
  TestPartialScalarTransfers();
  TestScalarJoinMasks();
  TestJoinedScalarComputation();
  TestScalarTailContract();
  TestFrameSlots();
  TestIndexedBaseIdentity();
  TestSpilledAddressInputs();
  TestScalarLoadBindings();
  TestLoadResultDemand();
  TestScalarStoreBindings();
  TestScalarMemoryAddresses();
  TestJoinedScalarLoads();
  TestScalarMemoryContinuity();
  TestScalarRunsAcrossEffects();
  TestStackAddressBindings();
  TestAddressCallArguments();
  TestAddressCallResult();
  TestObservableScalarCallResult();
  TestScalarCallArguments();
  TestJoinedBindings();
  TestStateScalarInlining();
  TestJoinedScalarInlining();
  TestConditionalScalarResult();
  TestScalarShiftSelection();
  TestMultiPhiSelection();
  TestStatePhiSelection();
  TestLocalPhiSelection();
  TestScalarSelectionGap();
  TestLocalDeclarations();
  TestPermutationShape();
  TestDataRanges();
  TestChecksums();
  TestMatrixOperands();
  TestWidenShifts();
  TestIndexedRegisters();
  TestPrefetch();
  TestMixedScalarConversions();
  TestUnprivilegedTransfers();
  TestHalfMatrix();
  TestHalfDot();
  TestBFloatDot();
  TestBFloatProducts();
  TestBFloatConversions();
  TestFloat8Products();
  TestFloat8();
  TestAbsoluteExtrema();
  TestPackedLookup();
  TestFloatingAtomics();
  TestAtomicPairs();
  TestTagSelection();
  TestTaggedOffset();
  TestTagMask();
  TestPointerSlotWithReusedBase();
  TestConditionalFrameReplay();
  TestAbsorbingOperands();
  TestPartialRegisterProofs();
  TestPointerDifference();
  TestScalarIdentityWrites();
  TestDiscardedResults();
  TestDecoder();
  TestZeroTestValue();
  TestSharedFlagResult();
  TestPhysicalCallInputs();
  TestReplyPlacement();
  TestComparisonInputs();
  TestReadingComparison();
  TestSharedComparison();
  TestBranchFlagInputs();
  TestArithmeticFlagBounds();
  TestTranslatedSubtraction();
  TestLogicalFlagBounds();
  TestCancellingRegisterReads();
  TestFlagEncodings();
  TestRanges();
  TestScalarReaderChains();
  TestClosedExitContract();
  TestLeafFrameOrigin();
  TestFrameReadIdentity();
  TestPrivateFrameCallResult();
  TestPrivateFrameIntegerUse();
  TestReorderedComparisonScope();
  TestLoopComparisonScope();
  TestLoopPublications();
  TestLoopResultPredicate();
  TestObservedScalarUpdates();
  TestPackedWordProjection();
  TestPairLoadScopes();
  TestMemoryLoopEntry();
  TestPairComponentIdentity();
  TestPairStoreIdentity();
  TestStatefulCopyNames();
  TestPrivateStatefulCopies();
  TestScalarWriterChains();
  TestMultiRegisterMemoryChains();
  TestEntryScalarFields();
  TestLoadedScalarArrays();
  TestConsecutiveMemoryReads();
  TestOneSidedMemoryUpdates();
  TestMemoryLoops();
  TestMemoryReturns();
  TestScheduledMemoryJoins();
  TestStatefulRestoredResults();
  TestStatefulCallResults();
  TestStatefulTailResults();
  TestCallIndex();
  TestCleanupOwnership();
  constexpr native::RegisterRoles roles{4, 5, 6, 8, 9, 10, 8};
  static_assert(roles.Valid());
  auto scratch = roles;
  scratch.platform_use = native::PlatformRegisterUse::kCallerSaved;
  const auto reserved_checks = abi::Aapcs64::EnvironmentReturn(roles);
  const auto scratch_checks = abi::Aapcs64::EnvironmentReturn(scratch);
  CHECK((reserved_checks.general ^ scratch_checks.general) == (1u << roles.platform));
  CHECK(scratch_checks.general == (roles.PreservedMask() | (1u << roles.link)));
  CHECK(reserved_checks.vector_low64 == scratch_checks.vector_low64);
  auto stack = abi::Aapcs64::Entry();
  native::Operation ret{Op::kReturn, 64, 0, roles.link};
  CHECK(abi::Aapcs64::Transfer(ret, roles, stack).empty());
  ret.bits = 32;
  CHECK(abi::Aapcs64::Transfer(ret, roles, stack) == "nonstandard_return");
  native::Operation load{Op::kLoad, 64};
  load.memory.stack = true;
  load.memory.bits = 64;
  load.displacement = INT64_MAX;
  CHECK(abi::Aapcs64::Transfer(load, roles, stack) == "stack_range_overflow");
  stack.offset = INT64_MIN;
  load.memory.mode = native::AddressMode::kPreIndex;
  load.displacement = -16;
  CHECK(abi::Aapcs64::Transfer(load, roles, stack) == "stack_offset_overflow");
  CHECK(stack.offset == INT64_MIN);
  auto invalid = roles;
  invalid.platform = roles.link;
  CHECK(!invalid.Valid());
  invalid = roles;
  invalid.first_preserved = roles.zero;
  CHECK(!invalid.Valid());
}
