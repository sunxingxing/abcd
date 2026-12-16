// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generator_delegate_cleanup.h"

#include <algorithm>
#include <array>
#include <set>

#include "abcd/abc/string_entity.h"
#include "abcd/analysis/coroutine.h"
#include "../analysis/capture_flow.h"
#include "../analysis/completion_relation_inputs.h"
#include "close_completion.h"
#include "method_timing.h"
#include "register_copy_facts.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = FunctionEmitError;

void Require(bool condition) {
  if (!condition) throw Error::kKind;
}
template<class T, class E> const T& Proof(const std::variant<T, E>& result) {
  if (const auto* proof = std::get_if<T>(&result)) return *proof;
  const auto& error = std::get<E>(result);
  if constexpr (std::is_same_v<E, Error>) throw error;
  else if constexpr (std::is_same_v<E, abc::MetadataError>) throw error;
  else if constexpr (std::is_same_v<E, AwaitRegionFailure>) {
    throw error.kind == AwaitRegionError::kResourceLimit ? Error::kResourceLimit : Error::kKind;
  } else {
    throw error.kind == CompletionRelationError::kResourceLimit ? Error::kResourceLimit : Error::kKind;
  }
}

struct Corridor {
  explicit Corridor(std::pmr::memory_resource* memory) : exits(memory) {}
  std::optional<ExceptionNodeId> read, call, await;
  std::pmr::vector<CompletionExit> exits;
  void Set(std::optional<ExceptionNodeId>& role, ExceptionNodeId before) {
    Require(!role || *role == before);
    role = before;
  }
};

struct CloseSites {
  Corridor corridor;
  std::optional<AwaitRegion> awaited;
  std::array<RegisterTransportRead, 2> receivers;
};

class CleanupProof {
 public:
  CleanupProof(const abc::MethodBody& body, const abc::FrameLayout& frame, const GeneratorNames& names,
      const ExceptionFlow& flow, const ExceptionDispatch& dispatch, const ExceptionSsa& ssa,
      std::span<DelegateModeFact> constants, const DelegateOpenReturns& open, abc::CodeOffset handler,
      ExternalExceptionPolicy policy)
      : body_(body), frame_(frame), names_(names), flow_(flow), dispatch_(dispatch), ssa_(ssa),
        constants_(constants), open_(open), handler_(handler), policy_(policy) {}

  DelegateCleanup Prove();

 private:
  const SemanticInstruction& Site(ExceptionNodeId id) const {
    return flow_.instructions[flow_.nodes[id.value].instruction.value];
  }
  ExceptionNodeId Target(CompletionEdge edge) const {
    return flow_.nodes[edge.source.value].successors[edge.successor].target;
  }
  bool IsReturnName(abc::PoolIndex name);
  Corridor Scan(const DelegateReturnPort&, const AwaitRegion* = nullptr, std::optional<ExceptionNodeId> = {});
  CloseSites Describe(const DelegateReturnPort&);
  AwaitRegion ProveAwait(abc::CodeOffset);
  void ProvePort(const DelegateReturnPort&, const CloseSites&, std::span<std::uint8_t> covered,
      std::pmr::vector<CompletionEdge>& replaced);
  void Mark(std::span<std::uint8_t> covered, abc::CodeOffset pc) const;
  void RecordReplacedExceptions(ExceptionNodeId, std::pmr::vector<CompletionEdge>&) const;

  const abc::MethodBody& body_;
  const abc::FrameLayout& frame_;
  const GeneratorNames& names_;
  const ExceptionFlow& flow_;
  const ExceptionDispatch& dispatch_;
  const ExceptionSsa& ssa_;
  std::span<DelegateModeFact> constants_;
  const DelegateOpenReturns& open_;
  abc::CodeOffset handler_;
  ExternalExceptionPolicy policy_;
  RawEventArena arena_;
  std::optional<CompletionRelationInputs> inputs_;
};

bool CleanupProof::IsReturnName(abc::PoolIndex name) {
  const auto reference = abc::ResolvePoolReference(names_.file, names_.header, names_.index, names_.method,
      name, abc::PoolEntityKind::kString);
  const auto result = abc::ReadStringEntity(names_.file, names_.header, Proof(reference).offset);
  return Proof(result) == u"return";
}

Corridor CleanupProof::Scan(const DelegateReturnPort& port, const AwaitRegion* awaited,
    std::optional<ExceptionNodeId> catcher) {
  // Discover the raw cut before the pending payload is consumed. Replay
  // independently checks feasibility, result, and exceptions at that cut.
  const auto& delegate = open_.delegate;
  const auto inside = [&](ExceptionNodeId id) {
    const auto index = flow_.nodes[id.value].instruction.value;
    return delegate.begin <= index && index < delegate.end;
  };
  const auto entry = Target(port.edge);
  Require(inside(entry));
  std::pmr::vector<std::uint8_t> visited(flow_.nodes.size(), arena_.Resource());
  constexpr std::uint8_t kReached = 1, kPayloadRead = 2;
  if (delegate.origin.execution == YieldExecution::kSynchronous) {
    for (const auto& exit : port.exits) {
      if (port.Classify(flow_, exit) != DelegateExitKind::kForwardedReturn) continue;
      const auto commit = std::get<CompletionCallerExit>(exit).source;
      const auto before = OriginalNode(flow_, flow_.nodes[commit.value].instruction.value, ExceptionPhase::kBefore);
      Require(inside(before));
      visited[before.value] |= kPayloadRead;
    }
  } else {
    for (const auto& use : port.transported) {
      Require(inside(use.before));
      visited[use.before.value] |= kPayloadRead;
    }
  }
  Corridor corridor(arena_.Resource());
  std::pmr::vector<ExceptionNodeId> queue(arena_.Resource());
  queue.push_back(entry);
  visited[entry.value] |= kReached;
  for (std::size_t i = 0; i < queue.size(); ++i) {
    const auto id = queue[i];
    const auto& node = flow_.nodes[id.value];
    const auto& instruction = Site(id);
    if (node.phase == ExceptionPhase::kBefore) {
      if (const auto* read = std::get_if<NamedRead>(&instruction.operation);
          read && read->lookup == PropertyLookup::kObject && IsReturnName(read->name))
        corridor.Set(corridor.read, id);
      if (const auto* call = std::get_if<ReceiverCall>(&instruction.operation); call && call->Count() == 0)
        corridor.Set(corridor.call, id);
      if (node.exception && !node.exception->target) corridor.exits.emplace_back(CompletionCallerExit{id});
    }
    for (std::uint8_t j = 0; j < node.successor_count; ++j) {
      const auto& edge = node.successors[j];
      const auto target = edge.target;
      const bool within = inside(target);
      const bool exception_exit = edge.kind == ExceptionArcKind::kException && target != catcher;
      const bool payload = within && (visited[target.value] & kPayloadRead);
      bool coroutine_exit = false;
      if (within && !exception_exit && !payload && flow_.nodes[target.value].phase == ExceptionPhase::kBefore) {
        const auto& op = Site(target);
        const auto& decoded = body_.instructions[flow_.nodes[target.value].instruction.value].decoded;
        const auto certified = awaited && std::ranges::find(*awaited->instructions, op.pc) != awaited->instructions->end();
        coroutine_exit = !certified && ObserveCoroutine(body_.instructions[flow_.nodes[target.value].instruction.value],
            frame_.registers);
        if (coroutine_exit) {
          const auto lifted = LiftCoroutineInstruction(decoded, frame_.registers);
          if (const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
              transfer && transfer->kind == CoroutineTransferKind::kAwait)
            corridor.Set(corridor.await, target);
        }
      }
      if (!within || exception_exit || payload || coroutine_exit) {
        corridor.exits.emplace_back(CompletionEdge{id, j});
        continue;
      }
      auto& flags = visited[target.value];
      if (!(flags & kReached)) {
        flags |= kReached;
        queue.push_back(target);
      }
    }
  }
  return corridor;
}

AwaitRegion CleanupProof::ProveAwait(abc::CodeOffset at) {
  const auto instruction = std::ranges::lower_bound(body_.instructions, at, {}, &abc::BodyInstruction::offset);
  Require(instruction != body_.instructions.end() && instruction->offset == at);
  std::pmr::vector<std::uint8_t> skipped(body_.instructions.size(), 1, arena_.Resource());
  skipped[instruction - body_.instructions.begin()] = 0;
  const auto found = FindAwaitRegions(body_, names_.header.profile, frame_.registers, {}, skipped);
  const auto& regions = Proof(found);
  Require(regions.size() == 1 && regions.front().instructions &&
      regions.front().state == open_.delegate.origin.state);
  return regions.front();
}

void CleanupProof::Mark(std::span<std::uint8_t> covered, abc::CodeOffset pc) const {
  const auto first = body_.instructions.begin() + open_.delegate.begin;
  const auto end = first + covered.size();
  const auto at = std::lower_bound(first, end, pc, [](const auto& site, auto offset) { return site.offset < offset; });
  if (at != end && at->offset == pc) covered[at - first] = 1;
}

void CleanupProof::RecordReplacedExceptions(ExceptionNodeId before, std::pmr::vector<CompletionEdge>& replaced) const {
  const auto& delegate = open_.delegate;
  const auto& source = flow_.nodes[before.value];
  const auto at = source.instruction.value;
  if (source.phase != ExceptionPhase::kBefore || at <= delegate.begin || at >= delegate.end) return;
  if (std::ranges::binary_search(open_.members, at)) return;
  for (std::uint8_t i = 0; i < source.successor_count; ++i) {
    const auto& edge = source.successors[i];
    if (edge.kind != ExceptionArcKind::kException) continue;
    const auto target = flow_.nodes[edge.target.value].instruction.value;
    if (target < delegate.begin || target >= delegate.end) replaced.push_back({before, i});
  }
}

CloseSites CleanupProof::Describe(const DelegateReturnPort& port) {
  const auto prefix = Scan(port);
  const bool asynchronous = open_.delegate.origin.execution == YieldExecution::kAsynchronous;
  Require(prefix.read && asynchronous == prefix.await.has_value());
  std::optional<AwaitRegion> awaited;
  if (prefix.await) awaited = ProveAwait(Site(*prefix.await).pc);
  std::optional<ExceptionNodeId> catcher;
  const auto& getter = flow_.nodes[prefix.read->value];
  for (const auto& edge : std::span(getter.successors).first(getter.successor_count))
    if (edge.kind == ExceptionArcKind::kException) catcher = edge.target;
  auto corridor = Scan(port, awaited ? &*awaited : nullptr, catcher);
  Require(corridor.read == prefix.read && corridor.call && !corridor.await);
  const auto& lookup = std::get<NamedRead>(Site(*corridor.read).operation);
  const auto& invoke = std::get<ReceiverCall>(Site(*corridor.call).operation);
  const std::array reads{RegisterTransportRead{*corridor.read,
     lookup.receiver ? ScalarSlot{*lookup.receiver} : ScalarSlot{Accumulator{}}},
     RegisterTransportRead{*corridor.call, invoke.receiver}};
  corridor.await = prefix.await;
  return {std::move(corridor), awaited, reads};
}

void CleanupProof::ProvePort(const DelegateReturnPort& port, const CloseSites& sites,
    std::span<std::uint8_t> covered, std::pmr::vector<CompletionEdge>& replaced) {
  const auto& corridor = sites.corridor;
  const auto profile = names_.header.profile;
  const auto registers = frame_.registers;
  if (!inputs_) {
    inputs_.emplace(body_, profile, registers, flow_, ssa_, CompletionReplay::kCapture, policy_);
  }
  auto query = CloseOutcomeQuery{*corridor.read, *corridor.call, policy_, {}, corridor.await, sites.awaited ? &*sites.awaited : nullptr};
  const std::array entries{CompletionEntry{port.edge,
      {PendingCompletionKind::kReturn, CompletionEntryPayload{0}, CompletionCaller{}}}};
  const auto analyze = [&] {
    return AnalyzeCloseOutcomeRelation(body_, profile, registers, flow_, ssa_, query, entries,
        corridor.exits, CompletionReplay::kCapture, &*inputs_);
  };
  std::pmr::vector<CompletionEdge> preserving(arena_.Resource());
  std::pmr::vector<CompletionEdge> close_failures(arena_.Resource());
  {
    const auto result = analyze();
    for (const auto& row : Proof(result).leaving) {
      Require(!ClosePriorityMismatch(entries.front().pending, row));
      const auto* edge = std::get_if<CompletionEdge>(&row.exit);
      Require(edge);
      auto& found = row.pending == entries.front().pending ? preserving : close_failures;
      found.push_back(*edge);
    }
  }
  std::ranges::sort(preserving);
  preserving.erase(std::ranges::unique(preserving).begin(), preserving.end());
  std::ranges::sort(close_failures);
  close_failures.erase(std::ranges::unique(close_failures).begin(), close_failures.end());
  Require(!preserving.empty());
  std::pmr::vector<abc::CodeOffset> members(arena_.Resource());
  std::pmr::vector<CompletionExit> rejections(arena_.Resource());
  std::optional<abc::CodeOffset> completion, settlement;
  // The tail validator assumes the original RETURN port's transported
  // values. Equivalent arrivals at the same Before share one tail proof;
  // replay still checks each physical edge with its own closed environment.
  std::pmr::set<ExceptionNodeId> checked_tails(arena_.Resource());
  for (const auto exit : preserving) {
    if (!checked_tails.insert(Target(exit)).second) continue;
    if (open_.delegate.origin.execution == YieldExecution::kSynchronous) {
      // The corridor ends at a RETURN whose exact operand was transported
      // from this port. No settlement or implicit wait follows.
      const auto target = Target(exit);
      Require(std::ranges::binary_search(port.transported, target, {}, &DelegateReturnPort::Use::before));
      const auto pc = Site(target).pc;
      Require(!completion || *completion == pc);
      completion = pc;
      members.push_back(pc);
      continue;
    }
    const auto result = ProveDelegateReturnTail(body_, open_.delegate.begin, open_.delegate.end,
        open_.delegate.origin.state, frame_, names_, flow_, dispatch_, ssa_, constants_, port, exit);
    const auto& tail = Proof(result);
    Require(!completion || (*completion == tail.completion && *settlement == tail.settlement));
    completion = tail.completion;
    settlement = tail.settlement;
    members.insert(members.end(), tail.members.begin(), tail.members.end());
    rejections.insert(rejections.end(), tail.rejections.begin(), tail.rejections.end());
  }
  std::ranges::sort(members);
  members.erase(std::ranges::unique(members).begin(), members.end());
  std::ranges::sort(rejections);
  rejections.erase(std::ranges::unique(rejections).begin(), rejections.end());
  std::optional<AwaitRegion> pending_await;
  if (port.pending_await) {
    for (const auto pc : members) {
      const auto at = std::ranges::lower_bound(body_.instructions, pc, {}, &abc::BodyInstruction::offset);
      Require(at != body_.instructions.end() && at->offset == pc);
      const auto lifted = LiftCoroutineInstruction(at->decoded, frame_.registers);
      if (const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
          transfer && transfer->kind == CoroutineTransferKind::kAwait) {
        Require(!pending_await);
        pending_await = ProveAwait(pc);
      }
    }
    Require(pending_await.has_value());
  }
  const CapturedReturnTail tail{preserving, members, rejections,
      pending_await ? &*pending_await : nullptr, *completion, handler_, close_failures};
  query.captured_return = &tail;
  const auto result = analyze();
  const auto& relation = Proof(result);
  for (const auto& row : relation.leaving) Require(!ClosePriorityMismatch(entries.front().pending, row));
  (void)Proof(VerifyCloseOutcomeRelation(body_, profile, registers, flow_, ssa_, query, entries, corridor.exits,
      relation, CompletionReplay::kCapture, &*inputs_));
  for (const auto& event : relation.events) {
    const auto& site = Site(event.node);
    const auto in_await = sites.awaited &&
        std::ranges::find(*sites.awaited->instructions, site.pc) != sites.awaited->instructions->end();
    const auto* thrown = std::get_if<ThrowOperation>(&site.operation);
    // Replay checks the explicit rethrow's outcome and payload. A certified
    // await covers its raw suspension and resume, including resume throws.
    // Any other observable operation still needs its own source placement.
    Require((event.proved && event.kind != CloseEventKind::kLexicalScopeExit) ||
        event.node == corridor.read || event.node == corridor.call ||
        (in_await && std::holds_alternative<NoOperation>(site.operation)) ||
        (thrown && thrown->kind == ThrowKind::kValue));
    Mark(covered, site.pc);
    // Replay either followed this exception or proved it infeasible at
    // this position. Raw SSA retains both kinds of original predecessor.
    RecordReplacedExceptions(event.node, replaced);
  }
  for (const auto member : relation.return_members) {
    Mark(covered, Site(member).pc);
    RecordReplacedExceptions(member, replaced);
  }
  for (const auto& edge : relation.leaving) Mark(covered, Site(std::visit([](const auto& e) { return e.source; }, edge.exit)).pc);
}

DelegateCleanup CleanupProof::Prove() {
  const auto& delegate = open_.delegate;
  Require(open_.without_method && open_.completed_method);
  const auto count = delegate.end - delegate.begin;
  DelegateCleanup result{{}, std::vector<std::uint8_t>(count)};
  for (const auto member : open_.members) result.covered[member - delegate.begin] = 1;
  const auto missing = Describe(*open_.without_method);
  const auto completed = Describe(*open_.completed_method);
  const std::array reads{missing.receivers[0], missing.receivers[1], completed.receivers[0], completed.receivers[1]};
  const auto acquisitions = ProveIteratorAcquisitions(body_, frame_, flow_, ssa_, reads);
  const auto acquisition = acquisitions.front();
  Require(acquisition && *acquisition < delegate.origin.create &&
      std::ranges::all_of(acquisitions, [&](const auto& found) { return found == acquisition; }));
  result.acquisition = *acquisition;
  std::pmr::vector<CompletionEdge> replaced(arena_.Resource());
  ProvePort(*open_.without_method, missing, result.covered, replaced);
  ProvePort(*open_.completed_method, completed, result.covered, replaced);
  std::ranges::sort(replaced);
  replaced.erase(std::ranges::unique(replaced).begin(), replaced.end());
  result.replaced_exceptions.assign(replaced.begin(), replaced.end());
  return result;
}
}  // namespace

std::variant<DelegateCleanup, FunctionEmitError, abc::MetadataError> ProveDelegateCleanup(
    const abc::MethodBody& body, const abc::FrameLayout& frame, const GeneratorNames& names,
    const ExceptionFlow& flow, const ExceptionDispatch& dispatch, const ExceptionSsa& ssa,
    std::span<DelegateModeFact> constants, const DelegateOpenReturns& open, abc::CodeOffset handler,
    ExternalExceptionPolicy policy) {
  try {
    return CleanupProof(body, frame, names, flow, dispatch, ssa, constants, open, handler, policy).Prove();
  } catch (Error error) { return error;
  } catch (abc::MetadataError error) { return error;
  } catch (const RawEventFailure& error) {
    return error.kind == RawEventError::kResourceLimit ? Error::kResourceLimit : Error::kKind;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
