// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_REGISTER_COPY_FACTS_H_
#define ABCD_SOURCE_REGISTER_COPY_FACTS_H_

#include "abcd/abc/method_body.h"
#include "abcd/abc/frame_layout.h"
#include "abcd/analysis/completion_relation.h"

namespace abcd::analysis {
class ExceptionSsa;
struct ExceptionFlow;
struct NormalFlow;
}

namespace abcd::source {
// A selected scalar copy is redundant when its locations hold the same VM
// value on every incoming normal, resume and exception path. An empty result
// supplies no evidence. The unchanged decoded body remains caller-owned.
[[nodiscard]] std::vector<std::uint8_t> ProveRedundantRegisterCopies(
    const abc::MethodBody&, abc::ProfileId, std::uint32_t registers,
    std::span<const std::uint8_t> selected);
// Borrow the unchanged original block and phase adjacency. Before exception
// edges, saved resume effects, and Commit writes come from the original owner.
// When supplied, preserved is an instruction mask. A write outside it may be
// omitted by projection, so it cannot establish a new equivalence class.
[[nodiscard]] std::vector<std::uint8_t> ProveRedundantRegisterCopies(
    const analysis::NormalFlow&, const analysis::ExceptionFlow&,
    std::uint32_t registers, std::span<const std::uint8_t> selected,
    std::span<const std::uint8_t> preserved = {});

struct AsyncStateCopies {
  abc::RegisterId state;
  std::vector<std::uint8_t> removed;
  // Bits index the encoded operands proved to read the initial async state,
  // or to establish its initial store. Ordinary uses of reused slots remain.
  std::vector<std::uint8_t> operands;
  // Present only when the original raw graph was walked, including selected
  // catch and suspend/resume edges, with all reachable effects understood.
  std::vector<std::uint8_t> unreachable;
};
[[nodiscard]] std::optional<AsyncStateCopies> ProveAsyncStateCopies(
    const abc::MethodBody&, abc::ProfileId, const abc::FrameLayout&,
    std::size_t enter, abc::RegisterId state);
// Reuse the original capture topology and its verified SSA. The caller owns
// the unchanged method, allocator occurrence and exact frame layout.
[[nodiscard]] std::optional<AsyncStateCopies> ProveAsyncStateCopies(
    const abc::MethodBody&, const abc::FrameLayout&, std::size_t enter,
    abc::RegisterId state, const analysis::ExceptionFlow&,
    const analysis::ExceptionSsa&);

// Instruction indices in the unchanged body and a register read at the
// consumer. The caller owns route entry, exit and projection validation.
struct RegisterValueTransport {
  std::size_t definition, first, end, consumer;
  abc::RegisterId result;
};
struct RegisterTransportFailure {
  abc::CodeOffset pc;
};
// Identify pure carriers of the specified definition within each disjoint
// route. Only the caller can decide whether their source-visible uses survive.
[[nodiscard]] std::variant<std::vector<std::uint8_t>, RegisterTransportFailure>
ProveRegisterValueTransport(const abc::MethodBody&, const abc::FrameLayout&,
    const analysis::ExceptionFlow&, const analysis::ExceptionSsa&,
    std::span<const RegisterValueTransport>);

struct RegisterTransportRead {
  analysis::ExceptionNodeId before;
  analysis::ScalarSlot slot;
};
enum class GeneratorOriginKind : std::uint8_t { kUnseen, kUnknown, kGenerator, kUndefined, kTrue, kResolution };
struct GeneratorOrigin {
  GeneratorOriginKind kind = GeneratorOriginKind::kUnseen;
  // Only a resolution carries an instruction identity. Two undefined or
  // true constants agree even when their original definitions differ.
  analysis::InstructionId resolution{};
  bool operator==(const GeneratorOrigin&) const = default;
};
// Classify original reads through the shared copy/phi solver. A resolution
// fact identifies its exact native result. It supplies no control proof.
[[nodiscard]] std::vector<GeneratorOrigin> ProveGeneratorOrigins(
    const abc::MethodBody&, const abc::FrameLayout&, const analysis::ExceptionFlow&,
    const analysis::ExceptionSsa&, std::size_t creation);

// Each answer identifies the unique iterator acquisition carried by the
// read through scalar copies and phis on all original incoming edges.
[[nodiscard]] std::vector<std::optional<abc::CodeOffset>> ProveIteratorAcquisitions(
    const abc::MethodBody&, const abc::FrameLayout&, const analysis::ExceptionFlow&,
    const analysis::ExceptionSsa&, std::span<const RegisterTransportRead>);

// Query the same pure-copy and phi relation after crossing one original edge.
// The caller proves which slots carry the value on that edge. The half-open
// instruction range limits this query, and grants no ownership of a later
// escape or re-entry. An empty element supplies no transport proof.
// If requested, replace reachable_exits with the raw edges leaving this
// interval and caller exits, even when no register reads are requested.
[[nodiscard]] std::vector<std::optional<analysis::SsaValueId>> ProveRegisterValueTransport(
    const abc::MethodBody&, const abc::FrameLayout&,
    const analysis::ExceptionFlow&, const analysis::ExceptionSsa&,
    analysis::CompletionEdge entry, std::span<const analysis::ScalarSlot> carriers,
    std::size_t first, std::size_t end, std::span<const RegisterTransportRead>,
    std::vector<analysis::CompletionExit>* reachable_exits = nullptr);
}  // namespace abcd::source

#endif  // ABCD_SOURCE_REGISTER_COPY_FACTS_H_
