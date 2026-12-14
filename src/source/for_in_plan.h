// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FOR_IN_PLAN_H_
#define ABCD_SOURCE_FOR_IN_PLAN_H_

#include "abcd/source/for_in_failure.h"
#include <memory>

namespace abcd::source {
enum class ForInExecution : std::uint8_t { kRepeat, kOnce };
struct ForInLoop {
  analysis::OpId acquisition, advance, decision;
  analysis::ValueId enumerator, key;
  analysis::UseId object;
  analysis::WorkBlockId header, body, exit;
  analysis::EdgeId body_edge, done_edge;
  ForInExecution execution = ForInExecution::kRepeat;
  bool operator==(const ForInLoop&) const = default;
};
struct ForInKeyUse {
  std::uint32_t loop;
  analysis::UseId use;
  bool operator==(const ForInKeyUse&) const = default;
};
struct ForInForwarding {
  analysis::OpId acquisition;
  analysis::WorkBlockId handler;
  analysis::ValueId exception;
  bool operator==(const ForInForwarding&) const = default;
};
enum class ForInRole : std::uint8_t { kEnumerator, kNextResult, kDoneTest, kDecision };
struct ForInMember {
  std::uint32_t loop;
  ForInRole role;
  bool operator==(const ForInMember&) const = default;
};
// Raw protocol evidence, NOT a syntax/activation/publication certificate.
// Key uses retain their original stores and scope. A later tree projection
// must prove the chosen native binding, RHS scope and each dynamic activation.
struct ForInPlan {
  analysis::IrRevision revision;
  analysis::CfgRevision cfg_revision;
  // The protocol proof already solved the graph's copy/phi equations.
  // Keep just that immutable map alive after the evaluation plan retires.
  std::shared_ptr<const std::vector<analysis::ValueId>> canonical;
  std::vector<ForInLoop> loops; // acquisition order
  std::vector<ForInKeyUse> keys; // original UseId order
  std::vector<ForInForwarding> forwarding;
  // Dense occurrence indexes; absence means ordinary source planning. These
  // retain protocol identity, never a source SymbolId or expression identity.
  std::vector<std::optional<ForInMember>> operations, values, uses;
  // Implicit step prefixes execute even on exhaustion and on a failed getnext.
  // A copy may read the current header value without a separate source write.
  std::vector<std::optional<analysis::ValueId>> step_transports; // OpId indexed.
  std::vector<std::uint8_t> step_prefixes; // OpId indexed.
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
// Requires verified availability, effects and original input correspondence.
// O((V+E+U) log V), including shared SCC identities and natural-loop discovery.
// No mutation, symbol allocation, tree admission or catch simplification.
[[nodiscard]] std::variant<ForInPlan, ForInFailure> BuildForInPlan(
    const analysis::ValueProgram&);
[[nodiscard]] std::variant<std::uint64_t, ForInFailure> VerifyForInPlan(
    const analysis::ValueProgram&, const ForInPlan&);

// The raw graph is immutable throughout a phased evaluation. Candidates
// share its enumeration facts. They still check their own event and tree
// correspondence, and unrelated or changed graphs have no cached proof.
class ScopedForInPlan {
 public:
  explicit ScopedForInPlan(const analysis::ValueProgram& graph);
  ~ScopedForInPlan();
  ScopedForInPlan(const ScopedForInPlan&) = delete;
  ScopedForInPlan& operator=(const ScopedForInPlan&) = delete;

  [[nodiscard]] static const ForInPlan* Checked(const analysis::ValueProgram&);
  [[nodiscard]] static std::variant<std::shared_ptr<const ForInPlan>, ForInFailure> Share(
      const analysis::ValueProgram&);

 private:
  [[nodiscard]] bool Matches(const analysis::ValueProgram&) const;
  inline static thread_local ScopedForInPlan* active_ = nullptr;
  const analysis::ValueProgram& graph_;
  const analysis::IrRevision revision_;
  const analysis::CfgRevision cfg_revision_;
  ScopedForInPlan* previous_;
  std::shared_ptr<const ForInPlan> proof_;
};
}  // namespace abcd::source
#endif
