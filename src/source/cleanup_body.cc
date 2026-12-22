// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cleanup_body.h"
#include "abcd/source/source_contract.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
std::variant<std::vector<EnvironmentCleanupSite>, CleanupError> CleanupBody::Sites(
    std::optional<abc::CodeOffset> before) const {
  const auto count = proof_.Pops().size() + proof_.Handlers().size() + proof_.Moves().size();
  std::vector<EnvironmentCleanupSite> sites;
  sites.reserve(count);
  const auto pc = [&](analysis::InstructionId instruction) {
    return original_.instructions[instruction.value].offset;
  };
  for (const auto& pop : proof_.Pops())
    sites.push_back({pc(pop.instruction), CleanupInstructionKind::kPop, pc(pop.allocation)});
  for (const auto& handler : proof_.Handlers())
    sites.push_back({pc(handler.rethrow), CleanupInstructionKind::kRethrow, {}});
  for (const auto move : proof_.Moves())
    sites.push_back({pc(move), CleanupInstructionKind::kMove, {}});
  if (before) std::erase_if(sites, [&](const auto& site) { return site.pc >= *before; });
  std::sort(sites.begin(), sites.end(), [](const auto& a, const auto& b) { return a.pc < b.pc; });
  return sites;
}

std::variant<CleanupBody, CleanupFailure> CleanupBody::Project(abc::MethodBody& body,
    abc::ProfileId profile, const abc::FrameLayout& frame,
    const CleanupCaptureContext* captures) {
  using Error = CleanupError;
  try {
    const auto copy = [&]<class T>(std::vector<T>& to, const std::vector<T>& from) {
      to.reserve(from.size());
      to.assign(from.begin(),from.end());
    };
    auto built = EnvironmentCleanup::Build(body,profile,frame,captures);
    // A protected lexical allocation can fail before it commits the frame.
    // Only source projection excludes that resource edge. Reprove every pop,
    // handler and rethrow from scratch with all language exceptions retained.
    if constexpr (kSourceResourceFailures == ResourceFailureScope::kExcluded) {
      const auto* failure = std::get_if<CleanupFailure>(&built);
      const auto* join = failure ? std::get_if<analysis::EnvironmentFlowFailure>(failure) : nullptr;
      if (join && join->kind == analysis::EnvironmentFlowError::kAmbiguousJoin) {
        auto retry = EnvironmentCleanup::Build(body,profile,frame,captures,HandlerUse::kProveCleanup,
            analysis::LexicalAllocationFailures::kExcluded);
        if (std::holds_alternative<EnvironmentCleanup>(retry)) built = std::move(retry);
      }
    }
    auto* proof = std::get_if<EnvironmentCleanup>(&built);
    if (!proof) return std::get<CleanupFailure>(std::move(built));
    abc::MethodBody original;
    copy(original.instructions,body.instructions);
    copy(original.tries,body.tries);
    copy(original.handlers,body.handlers);
    std::vector<std::optional<CleanupInstructionKind>> kinds;
    kinds.resize(body.instructions.size());
    for (const auto& pop : proof->Pops()) {
      if (pop.instruction.value >= kinds.size() || kinds[pop.instruction.value]) throw Error::kHandler;
      kinds[pop.instruction.value] = CleanupInstructionKind::kPop;
    }
    for (const auto move : proof->Moves()) {
      if (move.value >= kinds.size() || kinds[move.value]) throw Error::kHandler;
      kinds[move.value] = CleanupInstructionKind::kMove;
    }
    for (const auto& handler : proof->Handlers()) {
      if (handler.rethrow.value >= kinds.size() || kinds[handler.rethrow.value]) throw Error::kHandler;
      kinds[handler.rethrow.value] = CleanupInstructionKind::kRethrow;
    }
    CleanupBody result{std::move(original),std::move(*proof),std::move(kinds),{},{}};
    body.tries = std::vector<abc::TryRegion>{};
    body.handlers = std::vector<abc::CatchHandler>{};
    return result;
  } catch (Error error) { return CleanupFailure{error};
  } catch (const std::bad_alloc&) { return CleanupFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return CleanupFailure{Error::kResourceLimit}; }
}
}  // namespace abcd::source
