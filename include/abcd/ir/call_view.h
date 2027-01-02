// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "abcd/ir/call_contract.h"
#include "abcd/ir/control_flow.h"

namespace abcd::ir {
// Positions are relative to the owning method and its current graph.
// Rewrites keep the original evaluation position, not a global address.
struct CallSite {
  std::size_t position, origin;
};
enum class TargetSource : std::uint8_t { kImplicit, kDirect, kIndirect };
enum class CallTransfer : std::uint8_t { kOrdinary, kTail };
// One dynamic outcome, independent of the set of possible effects. A
// propagated event still needs the caller's handler/cleanup projection.
enum class CallOutcome : std::uint8_t { kNormal, kThrow, kFault, kNoReturn };
enum class CallRoute : std::uint8_t { kResume, kForward, kUnwind, kFault, kStop, kHostStop, kRedirect };
constexpr CallRoute RouteCall(CallTransfer transfer, CallOutcome outcome) {
  switch (outcome) {
    case CallOutcome::kNormal:
      return transfer == CallTransfer::kOrdinary ? CallRoute::kResume : CallRoute::kForward;
    case CallOutcome::kThrow: return CallRoute::kUnwind;
    case CallOutcome::kFault: return CallRoute::kFault;
    case CallOutcome::kNoReturn: return CallRoute::kStop;
  }
  return CallRoute::kStop;
}
// A lowering supplies its own routing witnesses. Validate all outcomes,
// even those not exercised by a particular callback or execution trace.
struct CallRoutes {
  CallRoute normal, exception, fault, stopped;
  constexpr bool Matches(CallTransfer transfer) const {
    return normal == RouteCall(transfer, CallOutcome::kNormal) &&
           exception == RouteCall(transfer, CallOutcome::kThrow) &&
           fault == RouteCall(transfer, CallOutcome::kFault) &&
           stopped == RouteCall(transfer, CallOutcome::kNoReturn);
  }
};
// An open environment can explicitly stop observation or hand control
// elsewhere. Neither event is a semantic property of the callee. These
// alternatives never become edges in CallView::PossibleRoute.
enum class ReplyCase : std::uint8_t { kAtContinuation, kElsewhere, kStopped, kThrow, kFault, kNoReturn };
struct ReplyTrace {
  CallRoute route;
  bool status_read, destination_read, redirected;

  constexpr bool operator==(const ReplyTrace&) const = default;
};

// Compare the lowering's observable trace to the source protocol for
// each partition of a fresh dynamic reply. Exiting to the host and
// diverging both lack a local successor, but have different traces.
template<class Observe>
constexpr bool VerifyCallReplies(Observe&& observe, bool local_successor = true) {
  using enum ReplyCase;
  const auto abrupt = [&](ReplyCase reply, CallOutcome outcome) {
    return observe(reply) == ReplyTrace{RouteCall(CallTransfer::kOrdinary, outcome), false, false, false};
  };
  // At the end of a bounded projection even a sequential destination
  // must be handed off. Never invent a local successor outside its domain.
  const auto sequential = local_successor ? CallRoute::kResume : CallRoute::kRedirect;
  return observe(kAtContinuation) == ReplyTrace{sequential, true, true, !local_successor} &&
         observe(kElsewhere) == ReplyTrace{CallRoute::kRedirect, true, true, true} &&
         observe(kStopped) == ReplyTrace{CallRoute::kHostStop, true, false, false} &&
         abrupt(kThrow, CallOutcome::kThrow) && abrupt(kFault, CallOutcome::kFault) &&
         abrupt(kNoReturn, CallOutcome::kNoReturn);
}

enum class TargetOwner : std::uint8_t { kUnknown, kInternal, kExternal };

// Independent of transfer encoding and ownership of the first hop.
// A local veneer can forward to a symbol whose implementation is unknown.
enum class Implementation : std::uint8_t { kUnknown, kLocalEntry, kPreemptible };

// A proven first hop may defer implementation selection to another stage.
// A definition names a candidate, a resolver produces a value at runtime.
enum class CallIndirection : std::uint8_t { kNone, kImport, kDefinition, kResolver };

// A resolved first hop is not an exhaustive set of implementations.
// These facts carry no effect, termination or calling-convention guarantees.
enum class AddressProof : std::uint8_t { kUnknown, kEncoded, kRelocation, kDataFlow, kConditionalDataFlow };
struct CallBinding {
  TargetSource source;
  AddressProof address = AddressProof::kUnknown;
  TargetOwner first_hop = TargetOwner::kUnknown;
  TargetOwner linkage = TargetOwner::kUnknown;
  Implementation implementation = Implementation::kUnknown;
  CallIndirection indirection = CallIndirection::kNone;

  constexpr bool ExactTransfer() const {
    return address == AddressProof::kEncoded || address == AddressProof::kRelocation ||
           address == AddressProof::kDataFlow;
  }
  constexpr bool ExactLocalEntry() const {
    return ExactTransfer() && first_hop == TargetOwner::kInternal &&
           linkage != TargetOwner::kExternal && indirection == CallIndirection::kNone &&
           implementation == Implementation::kLocalEntry;
  }
  constexpr bool ReadsTarget() const { return source == TargetSource::kIndirect; }
};

// The target records retain their own identities and binding domains.
// An empty, closed set differs from an unresolved lookup. In particular,
// observing one address never establishes that it is the only possibility.
template<class Target>
struct CallTargets {
  std::span<const Target> entries{};
  TargetEvidence evidence = TargetEvidence::kUnresolved;
  constexpr bool NeedsFallback() const { return evidence != TargetEvidence::kExhaustive; }
  constexpr const Target* Unique() const {
    return !NeedsFallback() && entries.size() == 1 ? entries.data() : nullptr;
  }

  // Project every entry once, even after the intersection becomes empty:
  // the caller may also be emitting the selected guards. An opaque contract
  // participates in the meet. nullopt excludes an arm from the guard and
  // necessarily reopens the fallback, even for an exhaustive input set.
  template<class Project>
  constexpr CallAlternatives Evaluate(Project&& project) const {
    return *Fold<false>(project);
  }

  // An emitted guard must still justify every arm. Missing evidence
  // invalidates the whole projection, even after the meet became opaque.
  template<class Verify>
  constexpr std::optional<CallAlternatives> VerifyGuards(Verify&& verify) const {
    if (entries.empty() || evidence == TargetEvidence::kUnresolved) return std::nullopt;
    return Fold<true>(verify);
  }

 private:
  template<bool RequireAll, class Project>
  constexpr std::optional<CallAlternatives> Fold(Project& project) const {
    if (evidence == TargetEvidence::kUnresolved) return CallAlternatives{{}, evidence};
    auto scope = evidence;
    CallContract common;
    bool selected = false;
    for (const auto& entry : entries) {
      const std::optional<CallContract> facts = project(entry);
      if (!facts) {
        if constexpr (RequireAll) return std::nullopt;
        scope = TargetEvidence::kCandidates;
        continue;
      }
      if (selected) common.Intersect(*facts);
      else common = *facts;
      selected = true;
    }
    return CallAlternatives{common, scope};
  }
};

// Non-owning projection of a known invocation. The operand provider keeps
// typed roles, implicit inputs and repeated occurrences. Resolution, ABI
// and effect proofs live outside the instruction and can change separately.
template<class Inputs, class Phase>
struct CallView {
  CallSite site;
  TargetSource source;
  CallTransfer transfer;
  // Borrow a persistent operand table by const reference or store a small
  // non-owning projection by value. Never reference a temporary projection.
  Inputs inputs;
  EffectView<Phase> effects;
  // Closed evidence for the entire invocation, including acquisition.
  // Never substitute a target contract or a conditional guard here.
  CallContract completion{};

  // The instruction alone does not supply a resolver or a binding environment.
  constexpr CallBinding Unresolved() const { return {source}; }

  // Verify by occurrence, never by a set of operand identities.
  template<class Match>
  constexpr bool MatchReads(std::uint32_t count, Match match) const {
    return MatchWithUnitStrideSuffix(count, 0, match);
  }

  // The observer proves its own non-wrapping range. The input provider
  // independently limits the shortcut to a uniform argument suffix.
  // Compare each prefix occurrence and the first pair in the overlap.
  template<class Match>
  constexpr bool MatchWithUnitStrideSuffix(std::uint32_t count, std::uint32_t observed_suffix,
                                            Match&& match) const {
    if (count != inputs.Count() || observed_suffix > count || source != inputs.TargetKind())
      return false;
    const auto indirect = source == TargetSource::kIndirect;
    if (indirect && !count) return false;
    const auto available = observed_suffix ? inputs.UnitStrideSuffix() : 0u;
    if (available > count - unsigned(indirect)) return false;
    const auto suffix = observed_suffix < available ? observed_suffix : available;
    const auto checks = suffix ? count - suffix + 1 : count;
    for (std::uint32_t ordinal = 0; ordinal < checks; ++ordinal) {
      const auto operand = inputs.At(ordinal);
      if (!operand || inputs.IsTarget(*operand) != (indirect && ordinal == 0) ||
          !match(ordinal, *operand)) return false;
    }
    return true;
  }

  // Project only this invocation. Never prune a stop using the absence
  // of a throw/fault edge or infer non-return from a tail transfer.
  constexpr std::optional<CallRoute> PossibleRoute(CallOutcome outcome) const {
    const auto paths = PathsFor(effects.abrupt);
    switch (outcome) {
      case CallOutcome::kNormal:
        if (!completion.MayReturnNormally(effects.abrupt)) return {};
        break;
      case CallOutcome::kThrow:
        if (!paths.language_throw || completion.Proves(CallGuarantee::kNoThrow)) return {};
        break;
      case CallOutcome::kFault:
        if (!paths.machine_fault || completion.Proves(CallGuarantee::kNoFault)) return {};
        break;
      // Even a finite computation can stop without replying.
      case CallOutcome::kNoReturn: break;
      default: return {};
    }
    return RouteCall(transfer, outcome);
  }
  constexpr bool HasLocalContinuation() const {
    return PossibleRoute(CallOutcome::kNormal) == CallRoute::kResume;
  }
  constexpr NormalPath NormalControl() const {
    return HasLocalContinuation() ? NormalPath::kFallthrough : NormalPath::kTerminal;
  }
  constexpr bool MatchesTransfer(std::size_t origin, TargetSource kind, bool tail) const {
    return site.origin == origin && source == kind && tail == (transfer == CallTransfer::kTail);
  }
  // Open and guarded lowerings have to handle a possible normal reply.
  // A forwarded reply has no local successor but is still a real outcome.
  constexpr bool MatchesReturningTransfer(std::size_t origin, TargetSource kind, bool tail) const {
    return MatchesTransfer(origin, kind, tail) &&
           PossibleRoute(CallOutcome::kNormal) == (tail ? CallRoute::kForward : CallRoute::kResume);
  }
};
}  // namespace abcd::ir
