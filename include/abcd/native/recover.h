// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <functional>
#include <map>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "abcd/graph/block_flow.h"
#include "abcd/ir/exception_routes.h"
#include "abcd/ir/call_contract.h"
#include "abcd/native/address_projection.h"
#include "abcd/native/control_layout.h"
namespace abcd::native {
// Physical sites, monotone during reachable discovery. A return instruction
// does not prove ABI completion. Every environment transfer is a state
// boundary, but only one form needs service-register facts.
struct FlowBoundaries {
  bool return_site = false;
  bool environment_transfer = false;
  bool needs_selector = false;
  // Non-vacuous meet over the current projection. A tail transfer
  // contributes through its own callee contract, never by fallthrough.
  bool abrupt_exit = false, other_exit = false;
  bool OnlyAbruptExits(bool abrupt_tail, std::size_t returning_tails) const {
    return (abrupt_exit || abrupt_tail) && !return_site && !returning_tails &&
           !other_exit && !environment_transfer;
  }
  ir::NormalPath Observe(const Point& point) {
    const auto& op = *point.operation;
    const auto path = point.NormalControl();
    if (op.EnvironmentTransfer()) {
      environment_transfer = true;
      needs_selector |= op.op == Op::kSupervisorCall && !op.value;
    }
    if (path != ir::NormalPath::kTerminal) return path;
    if (op.op == Op::kReturn) return_site = true;
    else if (op.op != Op::kTailCall) {
      // A terminal ordinary call has a closed no-normal-return proof.
      // Its instruction alone still has an unknown completion.
      if (op.op == Op::kCall || !ir::PathsFor(NativePhase{op, false}.Completion()).normal)
        abrupt_exit = true;
      else
        other_exit = true;
    }
    return path;
  }
};
// Decode reachable words once. Only joins and block entries need snapshots.
template <class Graph>
struct FlowStorage {
  Graph graph;
  std::vector<std::size_t> calls;
  std::uint32_t stack_indices = 0;
  std::uint32_t link_modifiers = 0;
  std::uint32_t address_bases = 0, address_definitions = 0;
  // A load defines a fresh pointer, never a copy of the entry argument.
  // Only a distinct use of that register as a base needs site-level SSA.
  std::uint32_t pointer_loads = 0;
  bool split_address_bases = false;
  // A successful pre/post-index access can define a later argument. This
  // demand alone must not force full register analysis of ordinary leaves.
  std::uint32_t address_writebacks = 0;
  // A writer can need the updated base solely for frame exclusion.
  // This demand does not authorize a derived parameter layout.
  std::uint32_t store_bases = 0;
  bool indexed_store = false;
  // A low-word copy is relevant only to a consumer of an index. Do not
  // admit it as an address definition or demand SSA for unrelated W writes.
  std::uint32_t word_definitions = 0;
  std::uint32_t ArgumentDefinitions(std::uint32_t indices) const {
    return address_definitions | address_writebacks | (word_definitions & indices);
  }
  bool derives_stack = false;
  bool unwind_frame = false;
  bool TrackBases() const {
    return derives_stack && (address_bases || unwind_frame);
  }
  bool TrackInputs() const { return split_address_bases || (address_bases & address_definitions); }
  bool TrackAddressUses() const { return TrackInputs() || indexed_store || (store_bases & address_writebacks); }
  bool NeedsRegisterFacts() const {
    return stack_indices || link_modifiers || TrackBases() || TrackAddressUses();
  }
  bool has_register_targets = false;
  bool materializes_address = false;
  bool has_register_jumps = false;
  // A failed discovery may have added paths or provisionally changed a
  // branch into a tail. Such a graph cannot be reused as an entry prefix.
  bool started_jump_expansion = false;
  bool has_authenticated_calls = false;
  FlowBoundaries boundaries;
  bool has_exit = false;
  std::size_t leaders = 1;
  std::size_t instructions = 0;
};
// Observations are ordered by instruction, before writes or call clobbers.
struct RegisterFacts {
  enum class Purpose {
    kStackIndex, kCallTarget, kFrameBase, kUnwindFrame, kAddressIndex, kLinkSite, kForwardedAddress,
    kFrameArgument, kPossibleFrameMinimum, kPossibleFrameMaximum, kFrameMinimum, kFrameMaximum,
    kFrameInteriorMinimum, kFrameInteriorMaximum, kFrameOffsetMask,
    kStoredInput, kDerivedArgument, kForwardedWord, kAddressUpdate, kEntryTarget,
    kCodeArgument, kPointerSlot, kPointerIndex, kPointerTable, kCallbackInput, kTargetLoad,
    kEntryAddress, kEntryAnchor, kTargetSource, kTableIndexUpper, kTableBaseLoad, kTableEntryBase,
    kRelativeLoad, kRelativeOperation, kRelativeBase, kRelativeAnchor,
    kEnvironmentConstant, kEnvironmentInput, kStopConstant, kForwardedConstant, kFrameCallbackInput,
    kIsolatedFrameCallbackInput, kPreservedTargetLoad, kPartialIndex,
    kTableBaseSource,  // Index into target_sources at the load, not the transfer.
    kTargetOneBits  // Bits set on every incoming path, never a target address.
  };
  enum class FrameExtent : std::uint8_t { kContinuous, kEndpoints, kWithInterior, kMask };
  struct Read {
    std::size_t instruction;
    std::uint64_t value;
    Purpose purpose;
    std::uint8_t argument = 0;
    // Direct constants and sealed joins of fresh definitions, independent
    // of normal-return register preservation on every incoming path.
    bool independent_target = false;
    artifact::LoadPart part = artifact::LoadPart::kSingle;  // Target load observations only.
    FrameExtent frame_extent = FrameExtent::kContinuous;  // Closed kFrameMinimum only.
  };
  std::vector<Read> reads;
  // kPartialIndex owns only integer bits, never a frame or pointer proof.
  std::vector<ir::KnownBits> partial_indices;
  // Keep load identity until the entry projection interns its prior reads.
  struct SourceLoad { std::size_t site; artifact::LoadPart part; };
  using TargetSource = std::variant<artifact::TargetSources::Input, artifact::EntryAddress, SourceLoad,
                                    artifact::TargetLoad::TableBase, artifact::TargetSources::Merge,
                                    artifact::TargetSources::Binary>;
  std::vector<TargetSource> target_sources;
  std::vector<AddressUse> address_uses;
  // kDerivedArgument and kTableEntryBase index the same owned expressions.
  // A direct argument identity still uses kForwardedAddress.
  using ArgumentExpression = artifact::EntryAddress;
  std::vector<ArgumentExpression> entry_addresses;
  // Immutable projection of reaching writes for derived and reloaded pointers.
  // Never borrow the solver arena across recovery or a call-index entry.
  struct FrameSources;
  std::shared_ptr<const FrameSources> frame_sources;
  struct FrameBases {
    std::uint32_t local = 0;
    std::uint32_t possible = 0;
  };
  // Visit inclusive base offsets. Separate endpoints may exclude an
  // untouched save. No part of a split range is a definite write.
  template<class Accept>
  bool VisitFrameOffsets(const Read& base, Accept accept) const {
    const auto first = std::bit_cast<std::int64_t>(base.value);
    if (base.purpose == Purpose::kFrameArgument) return accept(first, first);
    const bool open = base.purpose == Purpose::kPossibleFrameMinimum;
    if (!open && base.purpose != Purpose::kFrameMinimum) return false;
    const auto upper = At(base.instruction, open ? Purpose::kPossibleFrameMaximum : Purpose::kFrameMaximum,
                          base.argument);
    if (!upper) return false;
    const auto last = std::bit_cast<std::int64_t>(*upper);
    if (first > last) return false;
    if (open || base.frame_extent == FrameExtent::kContinuous) return accept(first, last);
    if (base.frame_extent == FrameExtent::kMask) {
      const auto offsets = At(base.instruction, Purpose::kFrameOffsetMask, base.argument);
      const auto span = static_cast<std::uint64_t>(last) - base.value;
      if (!offsets || !(*offsets & 1) || !span || span >= 64 || (*offsets >> span) != 1)
        return false;
      // Consume contiguous runs. The verified high bit bounds both additions.
      auto remaining = *offsets;
      while (remaining) {
        const auto start = std::countr_zero(remaining);
        const auto length = std::countr_one(remaining >> start);
        if (!accept(first + start, first + (start + length - 1))) return false;
        if (start + length == 64) break;
        remaining &= UINT64_MAX << (start + length);
      }
      return true;
    }
    if (first == last || !accept(first, first)) return false;
    if (base.frame_extent == FrameExtent::kWithInterior) {
      const auto low = At(base.instruction, Purpose::kFrameInteriorMinimum, base.argument);
      const auto high = At(base.instruction, Purpose::kFrameInteriorMaximum, base.argument);
      if (!low || !high) return false;
      const auto begin = std::bit_cast<std::int64_t>(*low);
      const auto end = std::bit_cast<std::int64_t>(*high);
      if (begin <= first || begin > end || end >= last || !accept(begin, end)) return false;
    }
    return accept(last, last);
  }
  // Open joins contribute only their known frame leaves. The caller must
  // explicitly accept unknown addresses as well as the reported interval.
  template<class Accept>
  std::optional<FrameBases> LocalFrameBases(std::size_t site, std::uint32_t mask,
                                            Accept accept) const {
    FrameBases found;
    if (!mask) return found;
    auto it = std::ranges::lower_bound(reads, site, {}, &Read::instruction);
    for (; it != reads.end() && it->instruction == site; ++it) {
      if (it->argument >= 32 || !(mask & (1u << it->argument))) continue;
      const bool open = it->purpose == Purpose::kPossibleFrameMinimum;
      if (!open && it->purpose != Purpose::kFrameArgument && it->purpose != Purpose::kFrameMinimum)
        continue;
      if (!VisitFrameOffsets(*it, [&](auto first, auto last) {
            return last < 0 && accept(it->argument, {first, last + 1}, open);
          })) return {};
      (open ? found.possible : found.local) |= 1u << it->argument;
    }
    return found;
  }
  bool MayPassFrame(std::size_t site, unsigned slot) const {
    return At(site, Purpose::kFrameArgument, slot) || At(site, Purpose::kFrameMinimum, slot) ||
           At(site, Purpose::kPossibleFrameMinimum, slot);
  }
  const Read* Find(std::size_t instruction, Purpose purpose, unsigned argument = 0) const;
  std::optional<std::uint64_t> At(std::size_t instruction,
                                  Purpose purpose, unsigned argument = 0) const {
    if (const auto* read = Find(instruction, purpose, argument)) return read->value;
    return {};
  }
  std::optional<ir::KnownBits> PartialIndex(std::size_t site, unsigned argument = 0) const {
    const auto ref = At(site, Purpose::kPartialIndex, argument);
    if (ref && *ref < partial_indices.size()) return partial_indices[*ref];
    return {};
  }
};
struct Flow : FlowStorage<std::vector<Point>> {
  // Only the final, unexecuted supervisor boundary may request a selector.
  std::optional<std::uint8_t> stop_selector{};
  // Only for sealed control flow. Resolving symbolic callees preserves
  // register reads and call clobbers. No edge changes are legal afterwards.
  std::optional<RegisterFacts> sealed_reads;
  // Query only after Resolve has bound the exact SSA target to a local
  // entry. A movable target must also be independent of prior replies.
  // The architectural target read and link write remain observable.
  bool BoundRegisterCall(const Point& point) const {
    return !has_register_jumps && !has_authenticated_calls && point.HasFrameRegisterEntry();
  }
  // Completion requires independence even at a fixed address.
  bool IndependentRegisterCall(const Point& point) const {
    return !has_register_jumps && !has_authenticated_calls &&
           point.independent_target && point.HasBoundRegisterEntry();
  }
  bool BareDirectTail() const {
    return instructions == 1 && !graph.empty() && graph.front().operation &&
           graph.front().operation->op == Op::kTailCall && graph.front().operation->PlainDirectCall();
  }
};
// Requires sealed leader identities and a validated control projection.
ScalarPlan PlanScalarJoins(const Flow& flow, const RegisterRoles& roles,
                           ScalarConvention convention,
                           std::span<const ScalarCall> tails = {},
                           std::span<const StateCall> state_calls = {},
                           const ControlLayout* layout = nullptr);
StatefulPlan PlanStatefulInterface(const Flow& flow, ControlLayout& layout,
                                   const RegisterRoles& roles, ScalarConvention convention);
void PublishIntegerUses(const Flow& flow, const ControlLayout& layout,
                        const RegisterRoles& roles, artifact::Source& source);
struct CallDomain {
  std::uint64_t start;
  bool fixed;
  bool collect_arguments = false;
  // Reading-only projection. No address or strict fact may escape this mode.
  bool conditional_forwarding = false;
  // After publishing strict facts, project all unresolved calls together.
  bool project_frame_candidate = false;
};
// Sorted, borrowed site proofs. No summaries are available during target
// discovery or when analyzing a distinct exceptional entry.
struct FrameCallProofs {
  std::span<const ScalarCall> scalars{};
  std::span<const StateCall> states{};
};
RegisterFacts ProveRegisterReads(const Flow& flow, const RegisterRoles& roles,
                                 std::optional<CallDomain> calls = {},
                                 std::uint32_t address_arguments = 0,
                                 FrameCallProofs frame_calls = {},
                                 std::uint32_t environment_registers = 0,
                                 bool entry_targets = false);
struct FrameEntry {
  std::int64_t stack_offset = 0;
  std::optional<std::uint64_t> frame_origin;
};
RegisterFacts ProveCleanupReads(const CleanupPath& path,
                                const RegisterRoles& roles, FrameEntry entry);
struct FunctionBase {
  std::size_t index;
};
using CodeBase =
    std::variant<std::monostate, artifact::VirtualAddress, FunctionBase>;
// Only the rejected root may consume this projection. The first refusal
// is immutable even if another path invalidates the whole projection.
struct ReadingLimits {
  // The component solver can also discharge a fallthrough by proving
  // that the entire suffix is unreachable after a closed invocation.
  bool defer_fallthrough = false;
  using Stops = std::vector<artifact::RecoveryEvidence::InstructionBoundary>;
  ReadingLimits() = default;
  explicit ReadingLimits(Stops& sink) : stops(&sink) {}
  Stops* stops = nullptr;
  bool resume_outside = false;
  // With a stop sink, a fully traversed graph without a local exit
  // also permits a reading. In that case no cut was observed (no first).
  bool verified = false;
  std::optional<Failure> first{};
  // A taken edge or an operand refusal can precede a feature gate.
  // Choose by physical offset independently of worklist order.
  std::optional<std::size_t> disabled_offset{};
  void Observe(Failure refusal) {
    if (!first) first = refusal;
    if (refusal.feature_disabled && (!disabled_offset || refusal.offset < *disabled_offset))
      disabled_offset = refusal.offset;
  }
};
// Only the component solver can discharge a missing local exit using a
// closed ordinary call. All other consumers require local evidence.
enum class ExitProof { kLocal, kAfterCallBinding };
std::optional<Failure> DecodeFlow(
    artifact::Bytes code, const Decoder& decode, Flow& flow, CodeBase base = {},
    std::span<const artifact::DirectCallFixup> fixups = {},
    std::span<const artifact::DataRange> embedded_data = {},
    ReadingLimits* limits = nullptr, ExitProof exit_proof = ExitProof::kLocal);

namespace detail {
std::optional<Failure> PrepareFlow(artifact::Bytes code, Flow& flow,
    std::span<const artifact::DirectCallFixup> fixups,
    std::span<const artifact::DataRange> embedded_data);
void ProveMappingReturns(const Flow& flow, const RegisterRoles& roles, unsigned status_register,
                       std::span<artifact::MappingRequest> requests);
template <class Projection>
void ObserveAddress(Projection& flow, const Operation& op) {
  if (op.NeedsStackIndex(false) && op.right < 32)
    flow.stack_indices |= std::uint32_t{1} << op.right;
  if (op.ReadsAddressBase() && op.left < 32)
    flow.address_bases |= std::uint32_t{1} << op.left;
}
template <class Graph>
std::optional<Failure> ProveRegisterTargets(FlowStorage<Graph>& flow,
                                            std::uint64_t start,
                                            const CodeBase& base,
                                            artifact::Bytes code,
                                            const Target& target);

// Extend only the newly reachable portion. Existing instruction slots never
// move. Record splits so the original fallthrough is not lost at a new join.
template <bool StopAtCall = false, class Graph>
std::optional<Failure> ExtendFlow(artifact::Bytes code, const Decoder& decode,
                                  FlowStorage<Graph>& flow,
                                  const CodeBase& base, std::size_t first,
                                  std::vector<std::size_t>* splits, ReadingLimits* limits = nullptr);

// One block worklist for all forward proofs. A state's join must only
// withdraw facts and a failed transfer must remain invalid after withdrawal.
template <bool Growing = false, class State, class Join, class Transfer,
          class Graph, class Edge = std::nullptr_t>
std::optional<Failure> Propagate(const Graph& flow, State initial, Join join,
                                 Transfer transfer, artifact::Stage stage,
                                 std::vector<std::size_t>* splits = nullptr, Edge edge = nullptr) {
  graph::BlockFlow<State> propagation(flow.leaders, {0, 0}, std::move(initial));
  auto enqueue = [&](std::size_t index,
                     const State& state) -> std::optional<Failure> {
    const auto& point = flow.graph[index];
    const auto change = propagation.Offer({point.leader, index}, state, join);
    if (!change.failure.empty())
      return Failure{point.Word(index) * 4, change.failure, stage};
    return {};
  };
  while (!propagation.Empty()) {
    auto [i, state] = propagation.Next();
    for (;; ++i) {
      const auto& point = flow.graph[i];
      const auto& operation = *point.operation;
      if (auto reason = transfer(i, operation, state); !reason.empty())
        return Failure{point.Word(i) * 4, reason, stage};
      if constexpr (Growing) {
        if (propagation.Size() < flow.leaders) {
          const auto old = propagation.Size();
          propagation.Grow(flow.leaders);
          for (auto split : *splits) {
            // The earliest cut of each old block owns the replay. Later
            // cuts meet another new entry first and receive fallthrough
            // from it. These predecessor walks are disjoint in one batch.
            auto head = split;
            do {
              --head;
            } while (head && !flow.graph[head].leader);
            const auto slot = flow.graph[head].leader;
            if (slot < old) propagation.Replay({slot, head});
          }
          splits->clear();
        }
      }
      // A growing transfer may have just resolved a jump to a tail call.
      const auto path = point.NormalControl();
      if (ir::HasTaken(path)) {
        if constexpr (std::is_same_v<Edge, std::nullptr_t>) {
          if (auto failure = enqueue(point.target, state)) return *failure;
        } else {
          // Each successor starts from the same pre-branch facts, including
          // when the two edges target the same block.
          auto taken = state;
          edge(operation, ir::FlowEdgeKind::kTaken, taken);
          if (auto failure = enqueue(point.target, taken)) return *failure;
          if (ir::HasNext(path)) edge(operation, ir::FlowEdgeKind::kFallthrough, state);
        }
      }
      if (!ir::HasNext(path)) break;
      if (flow.graph[i + 1].leader) {
        if (auto failure = enqueue(i + 1, state)) return *failure;
        break;
      }
    }
  }
  return {};
}
// May-write intervals never establish initialization. A join or loop
// replay can widen their union or permanently revoke the entry origin.
struct ParameterWrites {
  std::uint32_t inputs = 0;
  std::vector<ParameterWriteRanges> groups;
  std::vector<ir::MemoryRange>& Ranges(unsigned slot);
  void Observe(std::size_t site, const Operation& op, std::uint32_t available,
               const RegisterFacts& reads, const RegisterRoles& roles);
  void Forward(const StateCall& call, std::size_t offset,
               std::span<const artifact::AddressArgument> arguments);
  std::vector<ParameterWriteRanges> Finish() &&;
};

// Lives only for an explicitly checked root. Ordinary solves and callees
// neither construct the site directory nor inherit its provisional data.
struct CheckedReturns {
  struct Site {
    artifact::CheckedWrite evidence;
    std::uint32_t available;
    std::span<const ParameterWriteRanges> raw_writes{};
  };
  ReturnChecks registers{};
  std::map<std::size_t, Site> sites;
  std::vector<artifact::CheckedWrite> writes;
  std::span<const std::size_t> available{};
  std::vector<std::size_t> dependencies;
  bool checks_closed_tail = false;
  std::vector<bool> pending_frames;
  std::vector<artifact::CallFrameCheck> call_frames;
  void Project(const Flow& flow, const RegisterFacts& reads, const RegisterRoles& roles, std::uint32_t inputs,
               std::span<const StateCall> calls, std::span<const artifact::AddressArgument> arguments);
};

// Demand and projection must cover exactly the same semantic operands.
// Their physical register order belongs to the environment convention.
inline void VisitMappingOperands(auto& request, auto&& visit) {
  visit(request.address);
  visit(request.length);
  if (request.action == artifact::MappingRequest::Action::kMap) {
    visit(request.protection);
    visit(request.flags);
    visit(request.descriptor);
    visit(request.file_offset);
  }
}

struct CallEffects {
  CheckedReturns* checked = nullptr;
  // Borrowed from a closed, immutable call-index record for a direct tail.
  const artifact::MappingRequest* tail_mapping = nullptr;
  ParameterWrites parameter_writes;
  bool entry_region = false;
  bool other_terminal = false;
  // Sorted, owned by SolveEntry. Only the final successful propagation
  // may export these observations. Replays overwrite earlier results.
  std::span<artifact::EntryStop> entry_stops{};
  artifact::EntryRegion::StopStatement* stop_statement = nullptr;
  std::span<const GuardedCall> dispatch{};
  std::vector<artifact::DispatchStop>* dispatch_stops = nullptr;
  // Sorted physical call sites with no private-frame guarantee.
  struct ExternalWrite {
    std::size_t site;
    // Possible argument bases, never a no-alias or frame-preservation fact.
    std::uint32_t inputs = UINT32_MAX;
    // Borrowed from the closed record for checked local ranges and diagnostics.
    std::span<const ParameterWriteRanges> raw_writes{};
    // A closed full-state adapter can prove return without a footprint.
    // This never proves that it preserves the caller's memory.
    bool state_return = false;
  };
  std::vector<ExternalWrite> external_write_sites;
  std::span<const std::size_t> checked_dependencies{};
  std::vector<ScalarCall> scalar_calls;
  std::vector<StateCall> state_calls;
  // Closed callees with no writes outside their own frame. This includes
  // scalar and opaque signatures that have no StateCall entry.
  std::size_t private_calls = 0;
  bool private_writes = true;
  // Reads may consume incoming arguments. Stack writes must stay below
  // the entry SP or the parameter write set would omit caller storage.
  bool local_stack_writes = true;
  bool has_return_path = false;
  bool local_abi_verified = false;
  // The meet starts at the empty prefix, not at an unknown callee.
  ir::CallContract guarantees = ir::CallContract::EmptyBody();
  // Attach intersects callee guarantees before the local ABI walk. Only
  // a solver that also collects local writes may publish the result.
  std::uint32_t callee_preserved_writes = 0;
  std::uint32_t preserved_writes = UINT32_MAX;
  // Owned by a separate root solve. This set only grows across visits.
  // Its members are obligations at actual return, never SSA facts.
  ReturnChecks* return_checks = nullptr;
  const artifact::ExceptionTable* table = nullptr;
  std::unique_ptr<CleanupPlan> cleanup;
  // Only protected calls need an entry. Revisited blocks can revoke it.
  std::unique_ptr<std::map<std::size_t, bool>> frames;
  bool FrameVerified(std::size_t site) const {
    if (!frames) return false;
    const auto it = frames->find(site);
    return it != frames->end() && it->second;
  }
};
std::vector<artifact::AddressArgument> ProjectAddressArguments(
    const Flow& flow, const RegisterFacts& facts, std::uint32_t inputs,
    const ControlLayout& layout, artifact::ParameterRoles& roles, ParameterWrites* writes);
// The first observation only reads a site after its mask bit is set.
// Replaying the same site during a join is not a second memory operation.
struct ParameterSites {
  std::array<std::size_t, 8> first;
  std::uint32_t seen = 0, multiple = 0;
  void Observe(unsigned base, std::size_t site, const Operation& op) {
    if (base >= first.size()) return;
    const auto bit = 1u << base;
    if (!(seen & bit)) {
      first[base] = site;
      seen |= bit;
    } else if (first[base] != site) {
      multiple |= bit;
    }
    if (op.PlainFieldPair()) multiple |= bit;
  }
};
std::vector<artifact::ParameterLayout> ProjectParameterLayouts(
    const Flow& flow, const RegisterFacts& facts, const RegisterRoles& roles, std::uint32_t inputs,
    ControlLayout& layout, const ParameterSites& sites, bool derived, bool distinct_offsets,
    std::span<const artifact::AddressArgument> arguments);
std::vector<artifact::AddressStep> PlanAddressSteps(
    const Flow& flow, const RegisterFacts& facts, const RegisterRoles& roles, ControlLayout& layout,
    std::span<const artifact::AddressArgument> arguments);
std::optional<artifact::AddressIndex> LocalIndex(const Operation& op, const RegisterRoles& roles);
std::optional<artifact::AddressIndex> PhysicalIndex(const Operation& op, const RegisterRoles& roles);
unsigned ReadingIndexStride(const Operation& op, const RegisterRoles& roles);
void PlanReadingElements(const Flow& flow, const RegisterRoles& roles, ControlLayout& layout);
void ProjectLocalAddressUses(
    const Flow& flow, const RegisterFacts& facts, const RegisterRoles& roles, ControlLayout& layout,
    std::span<const artifact::AddressArgument> arguments, unsigned result_register);
template <class Policy>
Result Solve(const Flow& flow, const Target& target, CallEffects& effects) {
  if (!target.roles.Valid())
    return Failure{0, "invalid_register_roles",
                   artifact::Stage::kCallingConvention};
  auto& calls = effects.state_calls;
  std::ranges::sort(effects.external_write_sites, {}, &CallEffects::ExternalWrite::site);
  if (!effects.cleanup && !effects.entry_region)
    effects.preserved_writes = effects.callee_preserved_writes;
  if (calls.size() > 1) std::ranges::sort(calls, {}, &StateCall::site);
  // An unbounded child must never acquire a footprint from local writes,
  // even when they use exactly the same parameter slots.
  std::size_t covered_calls = effects.private_calls;
  if (effects.scalar_calls.size() > 1)
    std::ranges::sort(effects.scalar_calls, {}, &ScalarCall::site);
  std::uint32_t forwarded = 0, index_arguments = 0, store_indices = 0;
  if (!effects.cleanup) {
    for (const auto& call : calls) {
      if (!call.preserves_caller_frame && (!call.parameter_writes.empty() || call.FixedStoreRange()) &&
          flow.graph[call.site].operation->op == Op::kTailCall)
        ++covered_calls;
      forwarded |= call.inputs.Registers() & Policy::scalar.inputs;
      if (effects.checked && call.store_bits && call.index_width && call.index_input < 32)
        index_arguments |= (1u << call.index_input) & Policy::scalar.inputs;
      // Constants need not appear in the address-copy demand filter.
      if (flow.derives_stack && call.store_index_shift && call.index_input < 32 &&
          flow.graph[call.site].operation->op == Op::kCall)
        store_indices |= (1u << call.index_input) & Policy::scalar.inputs;
      for (const auto& shape : call.parameter_layouts)
        if (shape.index.width) index_arguments |= (1u << shape.index.input) & Policy::scalar.inputs;
      for (const auto& shape : call.element_layouts)
        index_arguments |= shape.index_uses.Inputs() & Policy::scalar.inputs;
    }
  }
  const bool track_writes = flow.calls.empty() ||
      (!effects.cleanup && covered_calls == flow.calls.size());
  // Unmodified arguments need only the ABI transfer. Ask the existing
  // register solver for origins if an address argument can be redefined.
  auto copies = store_indices | ((forwarded | index_arguments) & flow.ArgumentDefinitions(index_arguments));
  // A leaf with no write footprint can consume any input address. Include
  // derived arguments in the same SSA request as the typed calls.
  const auto possible_frame_inputs = effects.checked && flow.derives_stack &&
          !effects.external_write_sites.empty()
      ? Policy::scalar.inputs & flow.ArgumentDefinitions(0) : 0u;
  copies |= possible_frame_inputs;
  // Keep raw destinations out of forwarded roles, but track unchanged
  // arguments through the same ABI joins as typed operands.
  std::uint32_t checked_destinations = 0;
  if (effects.checked)
    for (const auto& writer : effects.external_write_sites)
      if (!writer.raw_writes.empty())
        checked_destinations |= writer.inputs & Policy::scalar.inputs;
  copies |= checked_destinations & flow.ArgumentDefinitions(0);
  if (effects.tail_mapping && !flow.BareDirectTail()) {
    VisitMappingOperands(*effects.tail_mapping, [&](const auto& operand) {
      if (operand.entry_register && *operand.entry_register < 32)
        copies |= 1u << *operand.entry_register;
    });
  }
  const auto frame_calls = effects.cleanup || effects.entry_region
                               ? FrameCallProofs{} : FrameCallProofs{effects.scalar_calls, calls};
  const auto environment = flow.boundaries.needs_selector && !effects.cleanup
                               ? target.environment.registers : 0u;
  const auto local = (flow.NeedsRegisterFacts() || copies || environment) && !flow.sealed_reads
                         ? ProveRegisterReads(flow, target.roles, {}, copies, frame_calls, environment)
                         : RegisterFacts{};
  const auto& reads = flow.sealed_reads ? *flow.sealed_reads : local;
  // Cleanup edges never rejoin ordinary execution. Fold their inputs
  // while the caller converges; replay only removes available facts.
  struct LandingInput {
    std::optional<typename Policy::State> state;
    std::size_t first_call = 0;
    std::optional<std::uint64_t> frame_origin;
  };
  std::vector<LandingInput> landings;
  if (effects.cleanup) landings.resize(effects.cleanup->paths.size());
  std::optional<Failure> rejected_cleanup;
  // One stable alias per ABI input. A conflicting use anywhere (including
  // a replay after a backedge) revokes that alias for the whole method.
  const bool derived = !effects.cleanup && flow.TrackInputs();
  auto candidates = effects.cleanup || derived
                        ? 0u
                        : flow.address_bases & Policy::scalar.inputs;
  artifact::AddressInputs addresses;
  // A runtime-scaled access can prove the entry base but not a byte
  // displacement. Keep these roles out of the fixed layout planners.
  std::uint32_t runtime_bases = 0;
  ParameterSites parameter_sites;
  // One offset across all sites cannot form distinct fields for any base.
  std::optional<std::int64_t> first_offset;
  bool distinct_offsets = false;
  auto observe_offset = [&](std::int64_t offset) {
    if (!first_offset)
      first_offset = offset;
    else
      distinct_offsets |= *first_offset != offset;
  };
  if (effects.cleanup || effects.entry_region || effects.return_checks)
    effects.guarantees.Intersect(ir::CallContract::FromCompletion(ir::Completion::kImpossible));
  // Both a local fault and a closed call can end a path without an
  // ABI return. Check preservation on all returning paths in this same
  // projection. Open regions and exception handlers need separate proofs.
  const bool check_preservation_at_exit = flow.boundaries.abrupt_exit &&
      !flow.boundaries.environment_transfer && !flow.boundaries.other_exit &&
      !effects.entry_region && !effects.table && !effects.cleanup && !effects.return_checks;
  bool environment_access = false, combines_lanes = false;
  std::vector<FrameAccess> frame_accesses;
  std::vector<bool> observed;
  const auto first_frame_visit = [&](std::size_t site) {
    if (flow.leaders <= 1) return true;
    if (observed.empty()) observed.resize(flow.graph.size());
    if (observed[site]) return false;
    observed[site] = true;
    return true;
  };
  auto transfer = [&](std::size_t i, const Operation& op,
                      typename Policy::State& state) {
    using Purpose = RegisterFacts::Purpose;
    if (op.op == Op::kRegionExit) {
      if (!effects.entry_region) return std::string_view{"incomplete_control"};
      if (op.register_target && !effects.entry_stops.empty()) {
        const auto offset = flow.graph[i].Word(i) * 4;
        const auto it = std::ranges::lower_bound(effects.entry_stops, offset, {},
                                                 &artifact::EntryStop::offset);
        if (it != effects.entry_stops.end() && it->offset == offset &&
            it->kind == artifact::EntryStop::Kind::kJump) {
          auto* reg = std::get_if<artifact::RegisterDestination>(&it->destination);
          if (reg && !reg->authenticated && reg->number == op.left)
            reg->frame = Policy::CheckExitFrame(state);
        }
      }
      return std::string_view{};
    }
    if (effects.entry_region && LocalPath(op.op) == ir::NormalPath::kTerminal &&
        !SynchronousTrap(op.op))
      effects.other_terminal = true;
    const bool unknown_storage = op.UnknownStorageEffect();
    if (op.op == Op::kCall && effects.checked && !effects.checked->pending_frames.empty() &&
        effects.checked->pending_frames[i]) {
      // The ABI join requires equal incoming SP offsets. Record the first
      // visit only, and publish nothing if any later visit fails.
      const auto& roles = target.roles;
      effects.checked->call_frames.push_back({flow.graph[i].Word(i) * 4, state.offset,
          roles.ReservesPlatform() ? std::optional{roles.platform} : std::nullopt});
      effects.checked->pending_frames[i] = false;
    }
    environment_access |= unknown_storage;
    combines_lanes |= op.op == Op::kInsertLane && op.element_bits == 32;
    // Observe before ABI transfer clears caller-saved registers. A replay
    // after a join can revoke provenance at this site, not at other sites.
    StateCall* writer = nullptr;
    std::uint32_t external_slots = 0;
    bool first_writer_visit = false;
    if (track_writes && op.WritesMemory() && !op.memory.stack)
      effects.parameter_writes.Observe(i, op, state.entry_inputs, reads, target.roles);
    const auto& writers = effects.external_write_sites;
    const auto writer_site = op.op == Op::kCall && !writers.empty()
        ? std::ranges::lower_bound(writers, i, {}, &CallEffects::ExternalWrite::site)
        : writers.end();
    bool external_writer = writer_site != writers.end() && writer_site->site == i;
    RegisterFacts::FrameBases frame_bases;
    if (external_writer && possible_frame_inputs) {
      // A checked child can write through any verified local base. For a
      // closed raw writer also prove every local range, keeping the full
      // alias barrier for writes through the other arguments.
      const auto ranges = writer_site->raw_writes;
      const auto bases = reads.LocalFrameBases(i, possible_frame_inputs & writer_site->inputs,
          [&](unsigned slot, ir::MemoryRange locations, bool open) {
            if (!Policy::AllowsFrameWrites(state, locations)) return false;
            if (ranges.empty()) {
              if (!effects.entry_region || !effects.return_checks) return false;
              // Keep actual writes and reloads in the full-state region.
              // Open bases additionally require a checked child.
              if (!open && writer_site->state_return) return true;
              return std::ranges::binary_search(effects.checked_dependencies, flow.graph[i].target);
            }
            if (open) return false;
            const auto group = std::ranges::find(ranges, slot, &ParameterWriteRanges::slot);
            if (group == ranges.end() || group->bytes.empty()) return false;
            for (auto relative : group->bytes) {
              const auto written = relative.Translated(locations.begin, locations.end - 1);
              if (!written || !Policy::AllowsFrameWrites(state, *written)) return false;
            }
            return true;
          });
      if (!bases)
        return std::string_view{"unproven_callee"};
      frame_bases = *bases;
    }
    if (!calls.empty() && (op.PlainDirectCall() || flow.BoundRegisterCall(flow.graph[i]))) {
      auto call = std::ranges::lower_bound(calls, i, {}, &StateCall::site);
      if (call != calls.end() && call->site == i) {
        call->retained = (call->observed ? call->retained : forwarded | index_arguments) &
                         state.entry_inputs;
        first_writer_visit = !call->observed;
        call->observed = true;
        if ((call->store_bits || !call->parameter_writes.empty()) && op.op == Op::kCall) writer = &*call;
        if (effects.return_checks && op.op == Op::kCall && !call->preserves_caller_frame &&
            (call->normal.bits || call->store_bits) && call->inputs.writes) {
          // Separate arguments, never the alternatives of one argument.
          // An open join still needs a complete local range proof below.
          std::uint32_t frame_slots = 0;
          for (auto mask = call->inputs.writes; mask; mask &= mask - 1) {
            const auto slot = std::countr_zero(mask);
            if (reads.MayPassFrame(i, slot)) frame_slots |= 1u << slot;
          }
          if ((frame_slots && !writer) ||
              (call->store_bits && call->index_width && reads.MayPassFrame(i, call->index_input)))
            return std::string_view{"unproven_callee"};
          external_slots = call->inputs.writes & ~frame_slots;
          if (external_slots) {
            // Even one external argument can alias every live save. Keep
            // the memory barrier and check actual reloads on normal return.
            external_writer = true;
            if (!frame_slots) writer = nullptr;
            else frame_bases.local = frame_slots;
          }
        }
      }
    }
    if (candidates && op.AccessesMemory() && op.ReadsAddressBase() && op.left < 32) {
      const auto bit = candidates & (std::uint32_t{1} << op.left);
      if (!(state.entry_inputs & bit)) {
        candidates &= ~bit;
      } else {
        if (op.memory.mode == AddressMode::kRuntimeScaled) {
          runtime_bases |= bit;
        } else {
          parameter_sites.Observe(op.left, i, op);
          if (!distinct_offsets) observe_offset(op.AccessDisplacement());
        }
        if (op.ReadsMemory()) addresses.reads |= bit;
        if (op.WritesMemory()) addresses.writes |= bit;
        if (op.memory.Indexed()) addresses.indexed |= bit;
      }
    }
    const auto base =
        flow.TrackBases() && op.ReadsAddressBase()
            ? reads.At(i, Purpose::kFrameBase)
            : std::nullopt;
    const auto index = op.NeedsStackIndex(base.has_value())
                           ? reads.At(i, Purpose::kStackIndex)
                           : std::nullopt;
    bool bounded_store = false;
    if (!index && !external_writer && !effects.cleanup && op.op == Op::kStore &&
        op.memory.mode == AddressMode::kRegisterOffset &&
        (op.memory.stack ? state.offset % Policy::entry_stack_alignment == 0 : base.has_value())) {
      if (const auto bits = reads.PartialIndex(i)) {
        const auto origin = op.memory.stack ? state.offset : std::bit_cast<std::int64_t>(*base);
        const auto prior = frame_accesses.size();
        bounded_store = AddressProjection::CheckIndexedTransfer(
            op, target.roles, origin, *bits, [&](ir::MemoryRange range) {
              if (!Policy::AllowsFrameWrites(state, range)) return false;
              frame_accesses.push_back({.site = i, .range = range, .possible_store = true});
              return true;
            });
        if (!bounded_store || !first_frame_visit(i)) frame_accesses.resize(prior);
      }
    }
    if (!bounded_store && effects.checked && (external_writer || AddressProjection::CheckableAlias(
            op, target.roles, base, index, state.offset))) {
      auto [it, fresh] = effects.checked->sites.try_emplace(i, CheckedReturns::Site{
          {flow.graph[i].Word(i) * 4, external_writer}, state.entry_inputs});
      // Save identities only disappear at merges. Retain the first
      // snapshot as a conservative superset, intersecting entry identities.
      it->second.evidence.local_frame_arguments |= frame_bases.local;
      it->second.evidence.possible_frame_arguments |= frame_bases.possible;
      if (writer_site != writers.end() && writer_site->site == i)
        it->second.raw_writes = writer_site->raw_writes;
      if (fresh) Policy::DescribeSaves(state, it->second.evidence);
      else it->second.available &= state.entry_inputs;
    }
    // Fold local effects in the existing reachable transfer. The call
    // graph supplies callee effects only after their component closes.
    // A terminal machine fault closes a block but cannot justify
    // a call continuation. Recursive components refine this witness.
    if (op.op == Op::kReturn || op.op == Op::kTailCall)
      effects.has_return_path = true;
    if (!effects.guarantees.Opaque()) {
      using G = ir::CallGuarantee;
      auto& facts = effects.guarantees;
      const NativePhase phase{op, false};
      // The closed callee supplies the ordinary transfer. Authentication
      // can fault before it. No other part of the request touches data.
      if (!phase.Calls() || op.AuthenticatesTarget()) {
        const auto abrupt = phase.Completion();
        // NativePhase classifies every direct data transfer as faultable.
        // Do not classify the same arithmetic operation a second time.
        if (abrupt == ir::Completion::kImpossible) {
          if (op.Prefetch() || op.Barrier())
            facts.Intersect(ir::CallContract::FromCompletion(abrupt));
          else if (Branch(op.op) && flow.graph[i].target <= i)
            facts.Revoke(G::kTerminates);
        } else if ((abrupt == ir::Completion::kMayFault || abrupt == ir::Completion::kAlwaysFault) &&
                   !unknown_storage &&
                   !op.SystemAccess() && !op.Barrier()) {
          facts.Revoke(G::kNoFault);
          facts.Revoke(G::kTerminates);
          if (op.ReadsMemory()) facts.Revoke(G::kNoMemoryRead);
          if (op.WritesMemory()) facts.Revoke(G::kNoMemoryWrite);
        } else {
          facts.Intersect(ir::CallContract::FromCompletion(abrupt));
        }
      }
    }
    if (effects.table && op.op == Op::kCall && effects.table->verified) {
      const auto pc = flow.graph[i].Word(i) * 4;
      const auto* route = ir::ExceptionRouteAt(effects.table->routes, pc);
      if (route && route->target) {
        if (const auto* row = ir::ExceptionRouteAt(effects.table->frames, pc)) {
          if (!effects.frames)
            effects.frames = std::make_unique<std::map<std::size_t, bool>>();
          const auto origin = flow.unwind_frame
                                  ? reads.At(i, Purpose::kUnwindFrame)
                                  : std::nullopt;
          const bool verified =
              Policy::VerifyUnwind(state, target.roles, *row, origin);
          (*effects.frames)[i] = verified;
          if (effects.cleanup) {
            auto& edges = effects.cleanup->edges;
            auto edge = edges.find(i);
            if (edge != edges.end()) {
              auto& input = landings[edge->second.path->entry_slot];
              if (!input.state) {
                input.first_call = pc;
                input.frame_origin = origin;
              } else if (input.frame_origin != origin) {
                input.frame_origin.reset();
              }
              bool compatible = verified;
              if (compatible && input.state)
                compatible = Policy::Join(*input.state, state).failure.empty();
              else if (compatible)
                input.state.emplace(state);
              if (!compatible) {
                edges.erase(edge);
                rejected_cleanup =
                    Failure{pc,
                            verified ? "unmodeled_exception_cleanup"
                                     : "unverified_unwind_frame",
                            artifact::Stage::kControl};
              }
            }
          }
        }
      }
    }
    // Plain non-writeback stores disjoint from every save leave ABI state
    // unchanged. Keep the fault above and never initialize a possible slot.
    if (bounded_store) return std::string_view{};
    auto apply = [&](ir::MemoryRange* range = nullptr,
                     std::optional<std::uint64_t> link_site = {}) {
      return Policy::Transfer(op, target.roles, state, &effects.private_writes,
                              target.data_order, index, base, false, range, link_site,
                              &effects.preserved_writes, effects.return_checks, external_writer,
                              flow.graph[i].InvocationCompletion(), check_preservation_at_exit,
                              !index && !effects.cleanup && op.op == Op::kLoad && op.memory.stack &&
                                      op.memory.mode == AddressMode::kRegisterOffset
                                  ? reads.PartialIndex(i) : std::nullopt);
    };
    if (writer) {
      // Only exact pre-clobber addresses can establish a definite store.
      // A may-write must be safe over every possible incoming address.
      if (effects.cleanup || !writer->inputs.writes)
        return std::string_view{"unproven_callee"};
      const auto failure = apply();
      if (!failure.empty()) return failure;
      const bool single_store = writer->parameter_writes.empty();
      bool definite = false;
      auto check = [&](unsigned slot, std::span<const ir::MemoryRange> ranges, bool exact_index = true) {
        auto origin = reads.Find(i, Purpose::kFrameArgument, slot);
        // A single instruction can still select different frame addresses.
        // Its envelope excludes live saves but cannot initialize a slot or
        // authorize the exact-store adapter. Keep the runtime address.
        definite = single_store && exact_index && origin;
        if (!origin) origin = reads.Find(i, Purpose::kFrameMinimum, slot);
        if (!origin || ranges.empty()) return false;
        return reads.VisitFrameOffsets(*origin, [&](auto first, auto last) {
          for (const auto relative : ranges) {
            const auto written = relative.Translated(first, last);
            if (!written) return false;
            if (!(definite ? Policy::ApplyFrameStore(state, *written)
                           : Policy::AllowsFrameWrites(state, *written)))
              return false;
            if (first_writer_visit) frame_accesses.push_back({i, *written});
          }
          return true;
        });
      };
      if (single_store) {
        const auto slot = std::countr_zero(writer->inputs.writes);
        if (writer->index_width) {
          ir::KnownBits index_bits;
          if (const auto value = reads.At(i, Purpose::kForwardedConstant, writer->index_input))
            index_bits = ir::KnownBits::Exact(*value);
          else if (const auto bits = reads.PartialIndex(i, writer->index_input))
            index_bits = *bits;
          else
            return std::string_view{"unproven_callee"};
          const auto accept = [&](std::int64_t low, std::int64_t high, bool exact) {
            const auto first = writer->FixedStoreRange(low);
            const auto last = writer->FixedStoreRange(high);
            if (!first || !last || low > high) return false;
            const ir::MemoryRange envelope{first->begin, last->end};
            return check(slot, {&envelope, 1}, exact);
          };
          if (!writer->store_index_shift || !AddressProjection::CheckIndexOffsets(
                  index_bits, writer->index_width, writer->signed_index, *writer->store_index_shift, accept))
            return std::string_view{"unproven_callee"};
        } else {
          const auto single = writer->FixedStoreRange();
          if (!single || !check(slot, {&*single, 1})) return std::string_view{"unproven_callee"};
        }
      } else {
        std::uint32_t covered = 0;
        for (const auto& group : writer->parameter_writes) {
          if (group.slot >= 32 || group.bytes.empty())
            return std::string_view{"unproven_callee"};
          const auto bit = 1u << group.slot;
          if (!(external_slots & bit) && !check(group.slot, group.bytes))
            return std::string_view{"unproven_callee"};
          covered |= bit;
        }
        if (covered != writer->inputs.writes) return std::string_view{"unproven_callee"};
      }
      // Replays validate the same sealed origins. A rejected visit never
      // reaches planning. A checked external alias has no such witness.
      if (first_writer_visit && !external_writer)
        frame_accesses.back().complete_call_footprint = true;
      writer->frame_store = definite;
      return std::string_view{};
    }
    if (op.ReadsLinkSite()) return apply(nullptr, reads.At(i, Purpose::kLinkSite));
    if (effects.cleanup || !op.AccessesMemory() || (!op.memory.stack && !base))
      return apply();
    ir::MemoryRange range{};
    auto failure = apply(&range);
    if (op.memory.stack && op.WritesMemory())
      effects.local_stack_writes &= range.begin < range.end && range.end <= 0;
    if (range.begin < 0) {
      // Sealed address facts and equal SP at joins make the footprint stable.
      // Recheck the ABI on replay, but record each memory site only once.
      if (!first_frame_visit(i)) return failure;
      FrameAccess access{i, range};
      // A successful non-writeback frame projection starts at or above
      // the current SP. Its upper bound must also exclude incoming slots.
      access.active_frame_store = op.op == Op::kStore && !op.memory.Writeback() &&
                                  failure.empty() && range.end <= 0;
      if (derived && op.op == Op::kStore) {
        if (const auto origin = reads.At(i, Purpose::kStoredInput))
          access.stored_input = static_cast<std::uint8_t>(*origin);
      }
      frame_accesses.push_back(access);
    }
    return failure;
  };
  auto entry = Policy::Entry(effects.cleanup && effects.cleanup->reads_stack);
  entry.entry_inputs = candidates | forwarded | index_arguments | checked_destinations;
  if (track_writes) entry.entry_inputs |= flow.address_bases & Policy::scalar.inputs;
  if (auto failure = Propagate(flow, std::move(entry), Policy::Join, transfer,
                               artifact::Stage::kCallingConvention))
    return *failure;
  if (rejected_cleanup) return *rejected_cleanup;
  auto layout = PlanControl(flow.graph);
  const bool closed_tail = effects.checked && effects.checked->checks_closed_tail;
  if (effects.checked && !effects.checked->pending_frames.empty()) {
    auto& checked = *effects.checked;
    for (auto site : flow.calls)
      if (checked.pending_frames[site] && flow.graph[site].operation->op == Op::kCall)
        return Failure{flow.graph[site].Word(site) * 4, "unverified_call_frame", artifact::Stage::kControl};
    std::ranges::sort(checked.call_frames, {}, &artifact::CallFrameCheck::byte_offset);
    layout.call_frame_checks = checked.call_frames;
  }
  if (closed_tail && *effects.return_checks)
    effects.return_checks->general |= std::uint32_t{1} << target.roles.link;
  if (!effects.dispatch.empty() || !effects.checked_dependencies.empty() || closed_tail ||
      !layout.call_frame_checks.empty()) {
    // An early return inside a local lambda would resume the enclosing body.
    for (const auto& range : layout.ranges)
      if (range.kind == LayoutRange::Kind::kBeginScope)
        return Failure{0, "nested_dispatch_scope", artifact::Stage::kControl};
    layout.dispatch = effects.dispatch;
    layout.checked_dependencies = effects.checked_dependencies;
    if (effects.return_checks) layout.transfer_checks = *effects.return_checks;
  }
  std::uint32_t three_or_more = 0;
  layout.addresses.Include(addresses, candidates & ~runtime_bases);
  artifact::AddressInputs runtime_addresses;
  runtime_addresses.Include(addresses, candidates & runtime_bases);
  if (derived) {
    layout.address_uses = reads.address_uses;
    // A conflict is permanent. Keep the individual terms (and their signed
    // extensions) at the sites. Remember the first interval by index so
    // vector growth cannot invalidate it.
    std::array<std::size_t, 32> first_access;
    std::uint32_t eligible_arrays = Policy::scalar.inputs;
    std::uint32_t distinct_indices = 0;
    for (std::size_t slot = 0; slot < reads.address_uses.size(); ++slot) {
      const auto& use = reads.address_uses[slot];
      const auto bit = Policy::scalar.inputs & (std::uint32_t{1} << use.input);
      const auto& point = flow.graph[use.site];
      const auto& op = *point.operation;
      if (!bit) continue;
      // A dynamic access is still a second use of the same base. Count
      // it before selecting the single-access layout fast path.
      parameter_sites.Observe(use.input, slot, op);
      if (op.memory.mode == AddressMode::kRuntimeScaled) {
        // A sealed copy can identify the input independently of the
        // physical base register. Never drop an additional index term.
        if (!use.index.width) {
          if (op.ReadsMemory()) runtime_addresses.reads |= bit;
          if (op.WritesMemory()) runtime_addresses.writes |= bit;
        }
        eligible_arrays &= ~bit;
        continue;
      }
      if (!use.CanNameBase(op, Policy::scalar.inputs)) {
        eligible_arrays &= ~bit;
        continue;
      }
      const auto index = Policy::scalar.inputs &
                         (std::uint32_t{1} << use.index.input);
      const auto offset = op.AccessDisplacement(use.displacement);
      if (!distinct_offsets) observe_offset(offset);
      if (use.index.width && index) {
        layout.index_inputs |= index;
        layout.indexed_accesses.push_back(
            {point.Word(use.site) * 4, offset, use.input, op.memory.bits, use.index});
        const auto& memory = op.memory;
        const auto stride = use.index.Stride();
        if (!op.PlainFieldTransfer() || memory.Writeback() || offset < 0 ||
            std::uint64_t(offset) >= stride || memory.bits / 8 > stride - std::uint64_t(offset)) {
          eligible_arrays &= ~bit;
        } else if (!(layout.element_arrays & bit)) {
          first_access[use.input] = layout.indexed_accesses.size() - 1;
          layout.element_arrays |= bit;
          if (stride != memory.bits / 8) layout.strided_fields |= bit;
        } else {
          const auto& first = layout.indexed_accesses[first_access[use.input]];
          three_or_more |= layout.shared_elements & bit;
          layout.shared_elements |= bit;
          if (first.index != use.index) distinct_indices |= bit;
          if (first.element_bits != memory.bits || first.displacement != offset ||
              first.index.Stride() != stride)
            eligible_arrays &= ~bit;
        }
      } else {
        eligible_arrays &= ~bit;
      }
      if (op.ReadsMemory()) layout.addresses.reads |= bit;
      if (op.WritesMemory()) layout.addresses.writes |= bit;
      if ((op.memory.Indexed() && !use.folded_offset) || use.index.width)
        layout.addresses.indexed |= bit;
    }
    layout.element_arrays &= eligible_arrays;
    layout.shared_elements &= layout.element_arrays & ~distinct_indices;
  }
  if (!effects.entry_region && !environment_access && frame_accesses.size() > 1 &&
      std::ranges::none_of(layout.ranges, [](const LayoutRange& part) {
        return part.kind == LayoutRange::Kind::kBeginScope;
      }))
    layout.frame =
        PlanFrameSlots(flow.graph, target.roles, std::move(frame_accesses));
  // Every register and memory write remains observable at a region exit.
  std::size_t transfer_site = 0;
  if (!effects.entry_region && !effects.cleanup) {
    // Seal the callable projection once on the final physical edge. Keep
    // address observations even when this edge requires the state adapter.
    for (auto& call : calls) {
      if (!call.normal.bits) continue;
      const auto& op = flow.graph[call.site].operation;
      if (!call.observed || !op || !op->PlainDirectCall() ||
          !call.ValidStateful(target.roles, Policy::scalar))
        call.normal = {};
    }
    layout.state_calls = calls;
    const bool linear = layout.points.empty() && flow.calls.empty();
    if (linear)
      layout.scalars = PlanScalarLocals(flow.graph, target.roles, Policy::scalar, &layout);
    layout.scalar_calls = std::move(effects.scalar_calls);
    // A bare local jump forwards the entire proven interface. A relocation
    // guard or register-target computation still requires architectural state.
    const bool bare_tail = flow.BareDirectTail();
    if (bare_tail && layout.scalar_calls.empty() && calls.size() == 1 &&
        calls.front().site == 0 && calls.front().observed && !calls.front().frame_store &&
        calls.front().ValidSignature(target.roles, Policy::scalar) &&
        (calls.front().retained & calls.front().inputs.Registers()) == calls.front().inputs.Registers() &&
        (calls.front().load_result || calls.front().index_width || calls.front().store_displacement)) {
      // A bare tail preserves all operands. An unencoded store offset cannot
      // become a zero-offset proof when this wrapper is published again.
      const auto& call = calls.front();
      layout.load_result = call.load_result;
      if (call.store_bits)
        layout.store_operand = call.store_output.value_or(call.store_input.value_or(target.roles.zero));
      layout.memory_parameters = call.Parameters();
    } else if (bare_tail && !layout.scalar_calls.empty() &&
               layout.scalar_calls.front().site == 0) {
      const auto& call = layout.scalar_calls.front();
      if (call.extra_outputs) {
        layout.scalars.computation = call.scalar;
        layout.scalars.extra_outputs = call.extra_outputs;
      } else {
        layout.scalars.interface_facts = call.scalar;
      }
    } else if (!linear) {
      // Local bindings can survive even when the whole function cannot
      // publish a scalar interface. Always seal on the execution graph.
      layout.scalars = PlanScalarJoins(flow, target.roles, Policy::scalar,
                                       layout.scalar_calls, layout.state_calls, &layout);
      PlanLocalDeclarations(layout, flow.graph, target.roles);
    }
    // An ordered read prefix or a final store can name arguments without
    // becoming a pure scalar call. Keep each original effect in place.
    const auto transform = layout.scalars.read_transform_bits;
    const auto computed = layout.scalars.computed_store;
    layout.scalars.computed_store = false;
    const auto terminal = transform || computed ? flow.graph.size() - 1 : std::size_t{1};
    if (computed) transfer_site = terminal - 1;
    if ((transform || computed || flow.instructions == 2) && terminal < flow.graph.size() &&
        flow.graph[transfer_site].operation && flow.graph[terminal].operation &&
        flow.graph[terminal].operation->PlainReturn() &&
        flow.graph[terminal].operation->left == target.roles.link) {
      const auto& op = *flow.graph[transfer_site].operation;
      const auto& access = op.memory;
      const bool load = op.op == Op::kLoad && (transform || op.dst == Policy::scalar.result);
      const bool store = op.op == Op::kStore && op.dst < 32 &&
                         (computed || op.dst == target.roles.zero || (Policy::scalar.inputs & (1u << op.dst))) &&
                         (access.bits == 8 || access.bits == 16 || access.bits == 32 || access.bits == 64);
      if ((load || store) && op.GeneralData() && op.left < 32 &&
          (load ? layout.addresses.reads : layout.addresses.writes) == (1u << op.left) &&
          !access.stack && !access.pair && !access.Authenticated() && !access.discard_result &&
          !access.exclusive && access.order == MemoryOrder::kPlain) {
        bool named = access.mode == AddressMode::kOffset && !access.Indexed();
        if (access.mode == AddressMode::kRegisterOffset && !access.register_post_index &&
            layout.indexed_accesses.size() == 1 && layout.address_uses.size() == 1) {
          // Require a named ABI input, never the physical-register fallback.
          const auto& use = layout.address_uses.front();
          named = use.site == transfer_site && use.input == op.left && use.index.input == op.right &&
                  op.right != op.left && !use.folded_offset && !use.displacement &&
                  (use.index.width == 32 || use.index.width == 64);
        }
        if (named) {
          layout.scalars.computed_store = computed;
          if (load) {
            layout.load_result = Policy::scalar.result;
            if (transform && !layout.scalars.bindings.empty()) {
              // A later fault observes every successfully loaded register,
              // including the result slot. Only the final read can defer it.
              const auto last = layout.scalars.read_count - 1u;
              layout.scalars.bindings[last].write_state = layout.scalars.publish_last_read;
            }
          } else {
            layout.store_operand = op.dst;
          }
          const auto term = layout.indexed_accesses.empty() ? artifact::AddressIndex{}
                                                            : layout.indexed_accesses.front().index;
          layout.memory_parameters = {static_cast<std::uint8_t>(op.left), term.input, term.width,
                                      term.sign, layout.scalars.memory_inputs, layout.scalars.wide_memory_inputs};
          if (store && term.width && std::has_single_bit(term.coefficient) && term.coefficient <= 8)
            layout.memory_parameters.store_index_shift = std::countr_zero(term.coefficient);
        }
      }
    }
  }
  if (!effects.entry_region && !effects.cleanup && !layout.load_result && !layout.store_operand &&
      !layout.scalars.BodyInterface().result_bits) {
    layout.stateful = PlanStatefulInterface(flow, layout, target.roles, Policy::scalar);
  }
  std::size_t instructions = flow.instructions;
  if (effects.cleanup) {
    for (auto& [offset, path] : effects.cleanup->paths) {
      auto& input = landings[path.entry_slot];
      if (!input.state ||
          !Policy::VerifyCleanup(std::move(*input.state), target.roles, path,
                                 target.data_order, input.frame_origin) ||
          !PlanCleanupControl(path))
        return Failure{input.first_call, "unmodeled_exception_cleanup",
                       artifact::Stage::kControl};
      instructions += path.instructions;
    }
  }
  // Local ABI validation is independent of source rendering. A recursive
  // component must still close before its proof can escape this traversal.
  effects.local_abi_verified = true;
  auto& roles = layout.stateful.roles;
  roles = {layout.addresses.Registers(), layout.index_inputs};
  std::vector<artifact::AddressArgument> arguments;
  auto* writes = track_writes && covered_calls != effects.private_calls ? &effects.parameter_writes : nullptr;
  if (forwarded && !effects.entry_region)
    arguments = ProjectAddressArguments(flow, reads, Policy::scalar.inputs, layout, roles, writes);
  else if (writes)
    writes->inputs = UINT32_MAX;
  if (effects.checked)
    effects.checked->Project(flow, reads, target.roles, Policy::scalar.inputs, calls, arguments);
  // Resolve the operand identity before collecting field uses. Only the
  // use of the loaded bits can flow back into the enclosing layout.
  if (!effects.entry_region && !effects.cleanup &&
      (!layout.stateful.joined_bases.empty() ||
       (!layout.scalars.bindings.empty() && (!layout.scalars.local_base_sites.empty() ||
                                             (forwarded && !layout.scalars.call_arguments.empty())))))
    ProjectLocalAddressUses(flow, reads, target.roles, layout, arguments, Policy::scalar.result);
  if (!effects.entry_region && !effects.cleanup &&
      (layout.addresses.Registers() || !arguments.empty()))
    layout.parameter_layouts = ProjectParameterLayouts(flow, reads, target.roles, Policy::scalar.inputs,
                                                       layout, parameter_sites, derived, distinct_offsets, arguments);
  else if (distinct_offsets && layout.addresses.Registers())
    PlanAddressFields(flow.graph, layout, derived, 0, target.roles);
  // Two distinct accesses cannot repeat. Record promotion has now
  // removed every base owned by a multi-field view.
  if (auto mixed = three_or_more & layout.element_arrays & ~layout.shared_elements)
    layout.PlanRepeatedElements(mixed);
  for (const auto& shape : layout.parameter_layouts)
    if (shape.through_call && shape.index.width)
      roles.indices |= (1u << shape.index.input) & layout.stateful.signature.inputs;
  for (const auto& shape : layout.element_layouts)
    roles.forwarded_indices |= shape.index_uses.Inputs() & layout.stateful.signature.inputs;
  std::vector<artifact::AddressStep> steps;
  if (!arguments.empty() && (!layout.parameter_layouts.empty() || !layout.element_layouts.empty()))
    steps = PlanAddressSteps(flow, reads, target.roles, layout, arguments);
  if (layout.scalars.has_reusable_values && layout.stateful.signature.result_bits)
    PlanValueReuse(layout, flow.graph, target.roles);
  if (!layout.points.empty() && !layout.scalars.bindings.empty())
    PlanLoopPublications(layout, flow.graph, target.roles);
  if (combines_lanes && flow.leaders == 1 && flow.calls.empty() && !effects.entry_region &&
      !effects.cleanup && !layout.store_operand && !layout.load_result && layout.ranges.empty())
    layout.packed_words = PlanPackedWords(flow.graph);
  // Only publish after field, array and call-site layout decisions.
  // The ABI role carries no extent, alignment or non-alias guarantee.
  roles.addresses |= runtime_addresses.Registers() & layout.stateful.signature.wide_inputs;
  auto result = target.render({flow.graph, layout, instructions, target.data_order,
                               effects.cleanup.get(), nullptr, nullptr, effects.stop_statement,
                               effects.dispatch_stops});
  if (auto* source = std::get_if<Source>(&result)) {
    if (environment && target.environment.publish) {
      target.environment.publish(flow.graph, reads, *source);
      if (const auto status = target.environment.mapping_result_register)
        ProveMappingReturns(flow, target.roles, *status, source->mapping_requests);
    }
    if (effects.tail_mapping) {
      const auto site = flow.calls.front();
      auto request = *effects.tail_mapping;
      request.offset = flow.graph[site].Word(site) * 4;
      if (!flow.BareDirectTail()) {
        VisitMappingOperands(request, [&](auto& operand) {
          if (!operand.entry_register) return;
          const auto slot = *operand.entry_register;
          operand.entry_register = reads.At(site, RegisterFacts::Purpose::kForwardedAddress, slot);
          operand.constant = reads.At(site, RegisterFacts::Purpose::kForwardedConstant, slot);
        });
      }
      source->mapping_requests.push_back(request);
    }
    for (const auto& [site, load, base] : layout.field_sites) {
      const auto offset = flow.graph[site].Word(site) * 4;
      if (site == load) {
        const auto& op = *flow.graph[site].operation;
        source->field_extensions.push_back({offset, op.memory.bits, op.bits, op.memory.sign,
                                            op.TransferSequence().count});
      } else {
        source->field_updates.push_back({flow.graph[load].Word(load) * 4, offset});
      }
    }
    source->parameter_layouts = std::move(layout.parameter_layouts);
    source->element_layouts = std::move(layout.element_layouts);
    source->argument_layouts = std::move(layout.argument_layouts);
    source->subobjects = std::move(layout.subobjects);
    for (const auto& use : layout.subobject_uses) {
      if (use.kind == SubobjectUse::Kind::kRecord) continue;
      const auto offset = flow.graph[use.site].Word(use.site) * 4;
      source->subobject_instances.push_back({offset, use.view, use.kind == SubobjectUse::Kind::kReload});
    }
    source->frame_slots = std::move(layout.frame.slots);
    source->stateful = layout.stateful.signature;
    source->stateful_roles = roles;
    source->stateful_references = layout.stateful.references;
    source->adapter_commits_result = layout.stateful.AdapterCommitsResult();
    auto& forwarded = layout.stateful.forwarded_calls;
    // A bare jump may already have a closed scalar or reader signature
    // and therefore never enter the stateful dataflow pass.
    if (!effects.entry_region && !effects.cleanup && flow.BareDirectTail() &&
        ((layout.load_result == Policy::scalar.result && !calls.empty() && calls.front().load_bits == 64) ||
         (source->scalar.result_bits == 64 && source->scalar.result_register == Policy::scalar.result)))
      forwarded.assign(1, 0);
    source->forwarded_results.reserve(forwarded.size());
    source->return_selections = std::move(layout.stateful.return_selections);
    for (const auto site : forwarded) {
      const auto& point = flow.graph[site];
      source->forwarded_results.push_back({
          point.Word(site) * 4, point.target, Policy::scalar.result,
          point.operation->op == Op::kTailCall});
    }
    // Project only proven address consumers after rendering. Reclassifying
    // a call must never replace the actual reload with a cached value.
    for (const auto& [load, site] : layout.stateful.reload_origins) {
      if (!layout.LoadedAddress(load)) continue;
      const auto& point = flow.graph[site];
      const auto call = point.Word(site) * 4;
      source->reloaded_results.push_back({flow.graph[load].Word(load) * 4, call});
      if (!layout.scalars.bindings[site].returned_address) {
        layout.returned_addresses.push_back({call, point.target, Policy::scalar.result});
        layout.scalars.bindings[site].returned_address = true;
      }
    }
    if (!source->reloaded_results.empty()) {
      std::ranges::sort(source->reloaded_results, {}, [](const auto& link) {
        return std::pair{link.reload, link.call};
      });
    }
    if (!source->reloaded_results.empty() || !layout.joined_pointees.empty()) {
      auto& addresses = layout.returned_addresses;
      std::ranges::sort(addresses, {}, &artifact::ReturnedAddress::definition);
      addresses.erase(std::ranges::unique(addresses, {}, &artifact::ReturnedAddress::definition).begin(),
                      addresses.end());
    }
    auto observe_result = [&](std::size_t site, unsigned reg, unsigned bits) {
      if (bits != 64 || (site < layout.scalars.bindings.size() &&
                         layout.scalars.bindings[site].returned_address)) return;
      const auto& point = flow.graph[site];
      if (!layout.joined_pointees.empty() &&
          std::ranges::binary_search(layout.returned_addresses, point.Word(site) * 4, {},
                                     &artifact::ReturnedAddress::definition)) return;
      if (point.operation->op == Op::kCall && point.operation->PlainDirectCall())
        source->unclassified_returns.push_back({point.Word(site) * 4, point.target, reg});
    };
    for (const auto& call : layout.scalar_calls)
      observe_result(call.site, call.scalar.result_register, call.scalar.result_bits);
    for (const auto& call : layout.state_calls) {
      const auto& normal = call.normal;
      if (normal.bits) observe_result(call.site, normal.result_register, normal.bits);
      else if (call.load_result) observe_result(call.site, *call.load_result, call.load_bits);
      if (!normal.bits) continue;
      const auto& point = flow.graph[call.site];
      source->stateful_calls.push_back({point.Word(call.site) * 4, point.target, normal.Signature(),
                                        normal.references, normal.commit, point.operation->op == Op::kTailCall});
    }
    source->addresses = layout.addresses;
    source->addresses.Include(runtime_addresses, Policy::scalar.inputs);
    source->memory_parameters = layout.memory_parameters;
    if (layout.load_result || layout.store_operand) {
      const auto& op = *flow.graph[transfer_site].operation;
      const auto* tail = op.op == Op::kTailCall ? &calls.front() : nullptr;
      if (layout.load_result) {
        source->load_result = layout.load_result;
        source->load_destination = tail ? tail->load_destination.value_or(*layout.load_result) : op.dst;
        source->load_bits = tail ? tail->load_bits :
                            layout.scalars.read_transform_bits ? layout.scalars.read_transform_bits : op.bits;
      } else {
        source->store_bits = tail ? tail->store_bits : op.memory.bits;
        if (!tail) source->store_displacement = op.AccessDisplacement();
        else if (tail->store_displacement) source->store_displacement = *tail->store_displacement;
        if (layout.scalars.computed_store || (tail && tail->store_output))
          source->store_output = layout.store_operand;
        else if (*layout.store_operand != target.roles.zero)
          source->store_input = layout.store_operand;
      }
    }
    source->address_arguments = std::move(arguments);
    source->address_steps = std::move(steps);
    source->returned_addresses = std::move(layout.returned_addresses);
    source->local_address_uses = std::move(layout.local_address_uses);
    source->call_pointee_layouts = std::move(layout.call_pointee_layouts);
    source->local_dereferences = std::move(layout.local_dereferences);
    source->joined_pointees = std::move(layout.joined_pointees);
    source->pointee_layouts = std::move(layout.pointee_layouts);
    source->reloaded_pointee_layouts = std::move(layout.reloaded_pointee_layouts);
    for (const auto& argument : source->address_arguments) {
      if (!argument.Derived()) argument.IncludeBase(source->forwarded_addresses);
    }
    source->strided_fields = layout.strided_fields & layout.element_arrays;
    source->scalar_arrays = layout.element_arrays & ~layout.strided_fields;
    source->scalar_fields = layout.scalar_fields;
    source->address_arrays |= layout.element_arrays;
    for (const auto& field : layout.address_fields)
      if (field.index.width) source->address_arrays |= std::uint32_t{1} << field.base;
    source->address_fields = std::move(layout.address_fields);
    source->indexed_accesses = std::move(layout.indexed_accesses);
    if (!effects.entry_region && !effects.cleanup)
      PublishIntegerUses(flow, layout, target.roles, *source);
  }
  return result;
}
// Computed stores need all state bits for their base and width. The two
// input masks have only three states per slot (absent, narrow, wide).
// Keep independent proofs here without shrinking the displacement.
struct StoreInputs {
  static constexpr unsigned slots = artifact::ScalarInterface::detailed_slots;
  static constexpr unsigned combinations = 6561;  // 3^8
  static constexpr std::uint16_t no_read = 1u << 14, no_throw = 1u << 15;
  static_assert(slots == 8 && combinations <= no_read);

  static constexpr std::uint16_t Encode(unsigned inputs, unsigned wide) {
    unsigned code = 0;
    for (unsigned i = slots; i-- > 0;)
      code = code * 3 + ((inputs >> i) & 1u) + ((wide >> i) & 1u);
    return static_cast<std::uint16_t>(code);
  }
  struct Masks { std::uint8_t inputs, wide; };
  static constexpr Masks Decode(std::uint16_t packed) {
    Masks masks{};
    unsigned code = packed & (no_read - 1);
    for (unsigned i = 0; code; ++i, code /= 3) {
      const auto digit = code % 3;
      if (digit) masks.inputs |= 1u << i;
      if (digit == 2) masks.wide |= 1u << i;
    }
    return masks;
  }
};

// A multi-output signature needs the full output bitmap. Store each input
// as a base-six digit: absent, wide, or one of four narrow precision codes.
// Eight digits need 21 bits, leaving three bits in the same field for status.
struct PackedInputs {
  static constexpr unsigned slots = artifact::ScalarInterface::detailed_slots;
  static constexpr unsigned radix = 6;
  static constexpr unsigned combinations = [] {
    unsigned n = 1;
    for (unsigned i = 0; i < slots; ++i) n *= radix;
    return n;
  }();
  // Unused codes above the dense range fit two (slot, width - 1)
  // pairs. A single argument repeats its pair. The output mask is untouched.
  static constexpr unsigned pair_bits = 9;
  static constexpr unsigned limit = combinations + (1u << (2 * pair_bits));
  static_assert(slots == 8 && limit <= (1u << 21));

  static bool Sparse(std::uint32_t mask) {
    return mask && mask <= UINT8_MAX && std::popcount(mask) <= 2;
  }
  static constexpr std::uint8_t widths[] = {32, 16, 8, 1};
  static unsigned NarrowCode(const artifact::ScalarInterface& scalar, unsigned slot) {
    const auto width = scalar.RequiredWidth(slot);
    return width == 1 ? 3 : width == 8 ? 2 : width == 16 ? 1 : 0;
  }

  static unsigned Encode(const artifact::ScalarInterface& scalar) {
    if (Sparse(scalar.inputs)) {
      const unsigned first = std::countr_zero(scalar.inputs);
      const unsigned last = std::bit_width(scalar.inputs) - 1;
      const auto pair = [&](unsigned slot) {
        return (slot << 6) | (scalar.DemandWidth(slot) - 1);
      };
      // Keep the dense representation canonical for bucket-aligned widths.
      if (scalar.DemandWidth(first) != scalar.RequiredWidth(first) ||
          scalar.DemandWidth(last) != scalar.RequiredWidth(last))
        return combinations + ((pair(first) << pair_bits) | pair(last));
    }
    unsigned code = 0;
    for (unsigned i = slots; i-- > 0;) {
      const auto bit = 1u << i;
      code *= radix;
      if (scalar.inputs & bit)
        code += (scalar.wide_inputs & bit) ? 1u : 2u + NarrowCode(scalar, i);
    }
    return code;
  }

  static artifact::ScalarInterface Decode(unsigned code) {
    artifact::ScalarInterface scalar{};
    if (code >= combinations) {
      if (code >= limit) return {};
      const auto packed = code - combinations;
      const auto first = packed >> pair_bits;
      const auto last = packed & ((1u << pair_bits) - 1);
      if (first != last && (first >> 6) >= (last >> 6)) return {};
      bool refined = false;
      for (const auto pair : {first, last}) {
        const auto slot = pair >> 6;
        const auto width = (pair & 63u) + 1;
        scalar.inputs |= 1u << slot;
        if (width > 32) scalar.wide_inputs |= 1u << slot;
        scalar.input_widths[slot] = static_cast<std::uint8_t>(width);
        refined |= width != scalar.RequiredWidth(slot);
      }
      if (!refined) return {};
      return scalar;
    }
    for (unsigned i = 0; code && i < slots; ++i, code /= radix) {
      const auto digit = code % radix;
      if (!digit) continue;
      scalar.inputs |= 1u << i;
      if (digit == 1)
        scalar.wide_inputs |= 1u << i;
      else
        scalar.input_widths[i] = widths[digit - 2];
    }
    return scalar;
  }
};

// Eight ABI inputs, each absent or reading the low 1..64 bits. Base 65
// takes 49 bits, so the summary still fits in a single atomic word.
struct PreciseInputs {
  static constexpr unsigned slots = artifact::ScalarInterface::detailed_slots;
  static constexpr std::uint64_t radix = 65;
  static constexpr std::uint64_t combinations = [] {
    std::uint64_t n = 1;
    for (unsigned i = 0; i < slots; ++i) n *= radix;
    return n;
  }();
  static_assert(slots == 8 && combinations <= (std::uint64_t{1} << 49));

  static std::uint64_t Encode(const artifact::ScalarInterface& scalar) {
    std::uint64_t code = 0;
    for (unsigned i = slots; i-- > 0;) {
      code *= radix;
      if (scalar.inputs & (1u << i)) code += scalar.DemandWidth(i);
    }
    return code;
  }
  static artifact::ScalarInterface Decode(std::uint64_t code) {
    artifact::ScalarInterface scalar{};
    for (unsigned i = 0; code && i < slots; ++i, code /= radix) {
      const auto width = static_cast<std::uint8_t>(code % radix);
      if (!width) continue;
      scalar.inputs |= 1u << i;
      if (width > 32) scalar.wide_inputs |= 1u << i;
      scalar.input_widths[i] = width;
    }
    return scalar;
  }
};
}  // namespace detail

template <class Policy>
Result Recover(artifact::Bytes code, const Target& target, CodeBase base = {}) {
  Flow flow;
  if (auto failure = DecodeFlow(code, target.decode, flow, base)) return *failure;
  if (flow.has_register_jumps)
    return Failure{0, "unproven_register_target", artifact::Stage::kControl};
  if (!flow.calls.empty())
    return Failure{flow.calls.front() * 4, "unresolved_call",
                   artifact::Stage::kControl};
  detail::CallEffects effects;
  return detail::Solve<Policy>(flow, target, effects);
}

// Owned by a single backend with a fixed image, decoder and calling convention.
enum class AddressModel { kSections, kFixed, kRebased };
CodeBase FunctionCodeBase(const artifact::Function& fn, std::size_t index, AddressModel model);
// Visit only the reachable words of a bounded, rebased entry with an
// observing decoder. The exploratory graph cannot certify a projection.
bool ObserveEntryWindow(artifact::Bytes window, const Decoder& observe);
// Recover only closed, disjoint instruction ranges rooted in a known entry.
std::vector<artifact::Function> DiscoverFunctions(
    std::span<const artifact::CodeWindow> windows, std::uint64_t entry,
    const Target& target, AddressModel model);

struct DeclaredRange {
  std::size_t window, bytes, fragmented_instructions;
};
// Each disjoint window starts at an independently declared entry. A
// transfer can depend on another range but cannot create a declaration.
std::vector<DeclaredRange> DiscoverDeclaredRanges(
    std::span<const artifact::CodeWindow> windows, std::span<const artifact::Function> established,
    std::span<const artifact::CodeWindow> executable, const Target& target, AddressModel model);

// Unclaimed linked code requires a surviving call path from an independent
// sized caller. Returned spans borrow the same file as the windows.
std::vector<artifact::Function> DiscoverCalledFunctions(
    std::span<const artifact::CodeWindow> windows, std::span<const artifact::Function> established,
    const Target& target, AddressModel model);

class CallIndex {
 public:
  class LocalDefinitionReading;
  using Solver = Result (*)(const Flow&, const Target&, detail::CallEffects&);
  // An immutable image declaration, never a runtime binding or an ABI proof.
  using Procedure = std::variant<const artifact::ImportWrite*, const artifact::ProcedureDefinition*,
                                 const artifact::ProcedureResolver*>;
  using ProcedureLookup = std::function<Procedure(artifact::VirtualAddress)>;
  CallIndex(std::span<const artifact::Function> functions, AddressModel model,
            Target target, Solver solve, ScalarConvention reading = {0, 32},
            std::span<const artifact::EntryWindow> entry_windows = {}, ProcedureLookup procedures = {});
  ~CallIndex();
  CallIndex(CallIndex&&) noexcept;
  CallIndex& operator=(CallIndex&&) noexcept;
  Result Recover(std::size_t index, std::vector<artifact::FunctionArgument>* arguments = nullptr,
                 std::uint32_t inputs = 0, std::span<const artifact::DataWindow> windows = {},
                 artifact::RecoveryEvidence* evidence = nullptr,
                 std::vector<std::size_t>* bound_targets = nullptr) const;
  std::optional<artifact::CheckedSource> RecoverChecked(
      std::size_t index, std::span<const std::size_t> available = {},
      std::optional<Failure>* refusal = nullptr, std::vector<std::size_t>* bound_targets = nullptr) const;
  // Independent decode and solve. No call resolution or cached contracts.
  std::optional<artifact::Source> RecoverIndependentLeaf(std::size_t index, const Target& target) const;
  std::optional<artifact::CheckedSource> RecoverCheckedLeaf(std::size_t index) const;
  std::optional<artifact::EntryRegion> RecoverEntry(std::size_t index) const;
  using EntryDecoder = std::function<std::optional<std::pair<std::string, Decoder>>(artifact::Bytes)>;
  void RecoverCalledPrefixes(std::span<const artifact::CodeWindow> windows,
                             std::span<const artifact::VirtualAddress> targets,
                             const artifact::VisitCalledPrefix& visit,
                             const artifact::VisitInertSpan& inert = {},
                             const artifact::VisitProfilePrefix& conditional = {},
                             const EntryDecoder& replay = {},
                             const artifact::IsDirectDestination& direct = {},
                             const EntryDecoder& combined = {}) const;
  std::optional<artifact::JumpRegion> RecoverJumpRegion(
      std::size_t index, std::span<const std::size_t> offsets) const;
  std::optional<artifact::OpenTailLeaf> RecoverOpenLeaf(std::size_t index) const {
    return RecoverOpenLeaf(index, target_);
  }
  std::optional<artifact::OpenTailLeaf> RecoverOpenLeaf(std::size_t index, const Target& target) const;
  void VerifyOpenCaller(std::size_t index, artifact::RecoveryEvidence& strict) const;
  std::optional<artifact::GuardedDispatch> RecoverDispatch(
      std::size_t index, std::span<const std::size_t> candidates,
      std::span<const std::size_t> checked_entries,
      std::span<const artifact::DispatchProposal> additional = {},
      std::optional<artifact::RecoveryEvidence::JumpBoundary> tail = {}) const;
  bool ValidateDispatch(const artifact::DispatchSite& request, const artifact::GuardedDispatch& body,
                        std::size_t caller, std::span<const std::size_t> candidates,
                        std::span<const std::size_t> checked,
                        std::span<const artifact::DispatchProposal> additional = {}) const;
  std::optional<artifact::CodeLocation> LocateCode(artifact::VirtualAddress address) const;
  // Direct transfers required by every normal exit of this physical
  // implementation. The consumer must account for interposition on entry.
  struct ResumeRequirements {
    std::vector<artifact::ReadingCall> mandatory;
    // Collectively cover the exits. No individual member is mandatory.
    std::vector<artifact::ReadingCall> alternatives;
    // A single later call postdominates alternatives[first, end).
    // Indices belong to this result, independent of the temporary tree.
    struct Replacement {
      artifact::ReadingCall call;
      std::size_t first, end;
    };
    std::vector<Replacement> replacements;
    // Valid only if execution stops before local exception handling.
    bool omits_handlers = false;
  };
  ResumeRequirements RequiredResumeCalls(std::size_t index,
      const std::function<bool(const artifact::ReadingCall&)>& terminal,
      const std::function<bool(const artifact::ReadingCall&)>& local) const;
  std::vector<std::size_t> InitialFunctionTable(const artifact::DataWindow& object) const;

 private:
  // Only isolated physical prefixes may request calls or stop before an
  // instruction. The public leaf API requires a complete leaf proof.
  struct MachineProjection {
    std::string body;
    artifact::OpenPathEvidence paths;
    std::optional<artifact::OpenImageBinding> binding;
    std::vector<artifact::ReadingCall> requests;
  };
  std::optional<MachineProjection> RecoverOpenMachine(
      std::size_t index, const Target& target, std::span<artifact::RecoveryEvidence::InstructionBoundary> cuts,
      std::span<const std::size_t> request_words, bool fallthrough = false) const;
  // Domain zero denotes linked virtual addresses. Section IDs are nonzero.
  using Location = std::pair<std::uint32_t, std::uint64_t>;
  struct AddressEntry {
    Location location;
    std::size_t index;
    bool ambiguous = false;
    bool valid_data_ranges = true;
  };
  enum class Summary : unsigned char {
    kUnknown,
    kPrivate,
    kPrivateNoAbrupt,
    kSingleStore,
    // A closed stateful body with external writes. No footprint guarantee
    // is available for a caller with a live continuation.
    kTailWriter,
    // Restored direct tail only. A mapping carries an extended record.
    // A plain supervisor body has no signature or return guarantee.
    kTailEnvironment,
    // Strict state adapter without a plain footprint. Only leaves may
    // identify write bases. No ordinary caller-frame proof.
    kOpaqueWriter,
    kUnproven
  };
  std::span<const artifact::Function> functions_;
  std::span<const artifact::EntryWindow> entry_windows_;
  AddressModel model_;
  Target target_;
  Solver solve_;
  ScalarConvention reading_;
  ProcedureLookup procedures_;
  bool assume_local_definitions_ = false;
  bool RequiresBinding(std::size_t id) const {
    return id == SIZE_MAX || (!assume_local_definitions_ && functions_[id].preemptible);
  }
  std::vector<AddressEntry> addresses_;
  // One atomic snapshot. The ABI proof and its optional integer projection
  // must never be observed from different traversals. Large register banks
  // can still use the original state call when a mask does not fit.
  struct alignas(std::uint64_t) Published {
    static constexpr unsigned status_bits = 3;
    static_assert(static_cast<unsigned>(Summary::kUnproven) < (1u << status_bits));
    std::uint8_t state;
    // The precise tag applies only to single results. Multi-output signatures
    // use all five high bits of state for their compact input code.
    // General address facts use three eight-slot masks. A typed reader
    // has one base and no writes. Its optional index is already encoded
    // in inputs, freeing two masks for arithmetic operands and widths.
    static constexpr unsigned address_shape = 1, offset_store_shape = 2, reader_shape = 3;
    // A writer needs a tail transfer or a separate caller-side range proof.
    static constexpr unsigned stateful_shape = 6;
    // This state bit is free only on closed readers and stateful bodies.
    // Scalar summaries use the same bit as part of their input encoding.
    static constexpr std::uint8_t untouched_saved = 1u << status_bits;
    // Only shapes accepted by HasEffectBits can store these exclusions.
    static constexpr std::uint8_t no_throw = 1u << (status_bits + 1);
    static constexpr std::uint8_t no_fault = 1u << (status_bits + 2);
    bool TracksPreservedWrites() const {
      return (shape == reader_shape || shape == stateful_shape) &&
             (Status() == Summary::kPrivate || Status() == Summary::kPrivateNoAbrupt);
    }
    static constexpr std::uint32_t deferred_result = 1u << 7;
    // The ABI proof and any additional evidence live in a single record.
    static constexpr unsigned extended_shape = 7;
    // Computed stores dedicate the high five bits of shape to the committed
    // register and those of state to the base slot and transfer width.
    static constexpr unsigned store_shape_mask = 7, computed_offset = 4, computed_index = 5;
    static constexpr std::uint32_t word_load = 1u << 24, signed_index = 1u << 25;
    // Store width uses bits 24-25. Both indexed store forms reserve
    // bits 26-28 for shift + 1 and bit 29 for signed word extension.
    static constexpr unsigned store_scale_bit = 26;
    static constexpr std::uint32_t signed_store_index = 1u << 29;
    static constexpr unsigned precise = 0x80;
    static constexpr unsigned present = 0x80, wide_result = 0x40, multiple = 0x20;
    std::uint8_t shape = 0;
    std::uint16_t inputs = 0;
    std::uint32_t payload = 0;

    Published(Summary status = Summary::kUnknown) : state(static_cast<std::uint8_t>(status)) {}
    // No normal ABI is proven. This tag is valid only for a closed
    // state adapter and never represents a pending component.
    static constexpr std::uint8_t abrupt_only = 1u << status_bits;
    // No signature is encoded for this tag. Keep the caller frame
    // proof separate from both memory purity and normal return.
    static constexpr std::uint16_t abrupt_private_frame = 1;
    // A plain rejection has no signature. Keep its cause in the same
    // atomic publication without using the component identity payload.
    static constexpr std::uint16_t blocked_before_abi = 2;
    static constexpr std::uint16_t preemptible_dependency = 4;
    static_assert(!(blocked_before_abi & abrupt_private_frame) &&
                  !(preemptible_dependency & (blocked_before_abi | abrupt_private_frame)));
    static Published Rejected(bool before_abi, bool preemptible) {
      Published result{Summary::kUnproven};
      if (before_abi) result.inputs = blocked_before_abi;
      if (preemptible) result.inputs |= preemptible_dependency;
      return result;
    }
    bool BlockedBeforeAbi() const {
      return state == static_cast<std::uint8_t>(Summary::kUnproven) && (inputs & blocked_before_abi);
    }
    bool PreemptibleDependency() const {
      return state == static_cast<std::uint8_t>(Summary::kUnproven) && (inputs & preemptible_dependency);
    }
    static Published AbruptOnly(bool private_writes) {
      Published result{Summary::kUnproven};
      result.state |= abrupt_only;
      if (private_writes) result.inputs = abrupt_private_frame;
      return result;
    }
    // No typed signature. Both forms support restored direct tails.
    // Only plain writers can supply byte ranges to a live continuation.
    static Published StateWriter(std::uint32_t bases, bool plain_tail = false) {
      Published result{plain_tail ? Summary::kTailWriter : Summary::kOpaqueWriter};
      if (bases <= UINT16_MAX) result.inputs = static_cast<std::uint16_t>(bases);
      return result;
    }
    bool StateOnlyWriter() const {
      return Status() == Summary::kOpaqueWriter || (Status() == Summary::kTailWriter && !shape);
    }
    std::uint32_t StateWriteBases() const {
      return StateOnlyWriter() && inputs ? inputs : UINT32_MAX;
    }
    // Only computed stores can also set both shape bits. Their odd
    // status distinguishes them from the even multi-result encoding.
    // The primary register is never an extra output, so its bit in
    // the output mask is available without restricting register numbers.
    static_assert((static_cast<unsigned>(Summary::kSingleStore) & 1u) == 1u);
    static constexpr std::uint8_t multi_no_read = 2, multi_no_write = 4;
    bool MultipleResults() const {
      return (shape & (present | multiple)) == (present | multiple) && !(state & 1u);
    }
    std::uint32_t PrimaryBit() const { return std::uint32_t{1} << (shape & 31u); }
    // Precise single-result signatures reserve bits 3 and 7.
    bool HasBodyBits() const {
      return Status() == Summary::kPrivateNoAbrupt &&
             (shape & (present | multiple)) != (present | multiple);
    }
    static constexpr std::uint8_t no_read = 0x40;
    static constexpr std::uint8_t no_write = 0x80;
    static constexpr std::uint8_t non_abrupt_no_write = 0x10;
    static constexpr std::uint8_t finite = 0x20;
    bool ComputedStore() const {
      const auto kind = shape & store_shape_mask;
      return Status() == Summary::kSingleStore && (kind == computed_offset || kind == computed_index);
    }
    bool HasEffectBits() const {
      switch (Status()) {
        case Summary::kUnproven:
          return state & abrupt_only;
        case Summary::kPrivate:
        case Summary::kOpaqueWriter:
        case Summary::kTailWriter:
          return true;
        case Summary::kSingleStore:
          // Computed stores use the entire high state for base and width.
          return shape == address_shape || shape == offset_store_shape || shape == extended_shape;
        default:
          return false;
      }
    }
    Published WithGuarantees(ir::CallContract facts) const {
      using G = ir::CallGuarantee;
      auto result = *this;
      if (MultipleResults()) {
        result.state &= ~(multi_no_read | multi_no_write);
        result.payload &= ~PrimaryBit();
        if (facts.Proves(G::kNoMemoryRead)) result.state |= multi_no_read;
        if (facts.Proves(G::kNoMemoryWrite)) result.state |= multi_no_write;
        if (facts.Proves(G::kTerminates)) result.payload |= PrimaryBit();
      } else if (HasEffectBits()) {
        result.state &= ~(no_throw | no_fault | no_read | no_write);
        if (facts.Proves(G::kNoThrow)) result.state |= no_throw;
        if (facts.Proves(G::kNoFault)) result.state |= no_fault;
        if (facts.Proves(G::kNoMemoryRead)) result.state |= no_read;
        if (facts.Proves(G::kNoMemoryWrite)) result.state |= no_write;
      } else if (ComputedStore()) {
        // The store itself may fault and always has a write effect.
        result.inputs &= ~(detail::StoreInputs::no_read | detail::StoreInputs::no_throw);
        if (facts.Proves(G::kNoMemoryRead)) result.inputs |= detail::StoreInputs::no_read;
        if (facts.Proves(G::kNoThrow)) result.inputs |= detail::StoreInputs::no_throw;
      } else if (HasBodyBits()) {
        result.state &= ~(non_abrupt_no_write | finite | no_read);
        if (facts.Proves(G::kNoMemoryRead)) result.state |= no_read;
        if (facts.Proves(G::kNoMemoryWrite)) result.state |= non_abrupt_no_write;
        if (facts.Proves(G::kTerminates)) result.state |= finite;
      }
      return result;
    }
    // Only the closing traversal knows the intersection. Reserve it in
    // the unused payload. Pending readers still see no guarantees.
    Published PendingComponent() const {
      Published result;
      result.payload = state;
      return result;
    }
    bool IsComponent() const { return !shape && payload != 0; }
    Published ComponentContract() const {
      auto result = *this;
      result.state = static_cast<std::uint8_t>(payload);
      return result;
    }
    Summary Status() const {
      if (MultipleResults()) return Summary::kPrivateNoAbrupt;
      return static_cast<Summary>(state & ((1u << status_bits) - 1));
    }
    // Project only guarantees of the closed summary. A validated normal
    // return does not prove termination, purity, or a unique return value.
    ir::CallContract Contract() const {
      using G = ir::CallGuarantee;
      ir::CallContract facts;
      if (HasEffectBits()) {
        if (state & no_throw) facts.Establish(G::kNoThrow);
        if (state & no_fault) facts.Establish(G::kNoFault);
        if (state & no_read) facts.Establish(G::kNoMemoryRead);
        if (state & no_write) facts.Establish(G::kNoMemoryWrite);
      } else if (ComputedStore()) {
        if (inputs & detail::StoreInputs::no_read) facts.Establish(G::kNoMemoryRead);
        if (inputs & detail::StoreInputs::no_throw) facts.Establish(G::kNoThrow);
      }
      switch (Status()) {
        case Summary::kPrivateNoAbrupt:
          facts.Establish(G::kNoThrow);
          facts.Establish(G::kNoFault);
          if (MultipleResults()) {
            if (state & multi_no_read) facts.Establish(G::kNoMemoryRead);
            if (state & multi_no_write) facts.Establish(G::kNoMemoryWrite);
            if (payload & PrimaryBit()) facts.Establish(G::kTerminates);
          } else if (HasBodyBits()) {
            if (state & no_read) facts.Establish(G::kNoMemoryRead);
            if (state & non_abrupt_no_write) facts.Establish(G::kNoMemoryWrite);
            if (state & finite) facts.Establish(G::kTerminates);
          }
          facts.Establish(G::kPreservesCallerFrame);
          facts.Establish(G::kReturnConvention);
          break;
        case Summary::kPrivate:
          facts.Establish(G::kPreservesCallerFrame);
          [[fallthrough]];
        case Summary::kSingleStore:
        case Summary::kOpaqueWriter:
        case Summary::kTailWriter:
          facts.Establish(G::kReturnConvention);
          break;
        case Summary::kUnproven:
          if (state & abrupt_only) {
            facts.Establish(G::kNoNormalReturn);
            if (inputs & abrupt_private_frame) facts.Establish(G::kPreservesCallerFrame);
          }
          break;
        case Summary::kTailEnvironment:
        case Summary::kUnknown:
          break;
      }
      return facts;
    }

    std::uint32_t StatefulWrites() const {
      return shape == stateful_shape ? (payload >> 16) & UINT8_MAX : 0u;
    }
    bool HasStoreProjection() const {
      return Status() == Summary::kSingleStore &&
             (shape == offset_store_shape || (shape & store_shape_mask) == computed_offset ||
              ((payload >> store_scale_bit) & 7u));
    }

    void AttachStoreIndex(StateCall& call) const {
      const auto scale = (payload >> store_scale_bit) & 7u;
      if (scale && scale <= 4) call.store_index_shift = static_cast<std::uint8_t>(scale - 1);
      call.signed_index = payload & signed_store_index;
    }

    static Published From(Summary status, const Source& source, std::uint32_t write_origins = 0) {
      auto addresses = source.addresses;
      addresses.Include(source.forwarded_addresses, UINT8_MAX);
      // A later use of an advanced pointer may preclude naming the base
      // throughout the body. A complete footprint still identifies the
      // entry arguments written. Do not infer field or read identities.
      if (status == Summary::kTailWriter && write_origins &&
          !(write_origins & ~(source.stateful.wide_inputs & UINT8_MAX)) &&
          !(write_origins & source.stateful_references))
        addresses.writes |= write_origins;
      // A translated parameter is a pointer role, never a local access,
      // identity forwarding, or a proof of an ABI-safe store.
      const bool local = status == Summary::kPrivate || status == Summary::kPrivateNoAbrupt;
      if (local || status == Summary::kTailWriter) {
        for (const auto& arg : source.address_arguments) {
          if (arg.base < 8) arg.IncludeBase(addresses);
        }
      }
      if (status == Summary::kSingleStore) {
        // Only the named, plain single transfer proven by the layout is
        // eligible. External effects never become private scalar facts.
        const auto& params = source.memory_parameters;
        if ((params.wide_inputs & ~params.scalar_inputs) ||
            (params.scalar_inputs && !source.store_output) ||
            params.base >= 8 || addresses.writes != (1u << params.base) ||
            addresses.indexed != (params.index_width ? addresses.writes : 0u) ||
            addresses.reads || source.load_result || source.load_destination || source.scalar.result_bits ||
            source.extra_outputs || (source.store_input && *source.store_input >= 32) ||
            !std::has_single_bit(source.store_bits) || source.store_bits < 8 ||
            source.store_bits > 64) return {Summary::kUnproven};
        Published result(status);
        std::uint32_t store_index = 0;
        if (addresses.indexed) {
          if (params.signed_index && params.index_width == 32) store_index |= signed_store_index;
          if (params.store_index_shift && *params.store_index_shift <= 3)
            store_index |= (*params.store_index_shift + 1u) << store_scale_bit;
        }
        if (source.store_output) {
          const auto output = *source.store_output;
          if (source.store_input || output >= 32 || output == params.base) return {Summary::kUnproven};
          result.state |= static_cast<std::uint8_t>((params.base << status_bits) |
                          ((std::countr_zero(source.store_bits) - 3u) << 6));
          result.inputs = detail::StoreInputs::Encode(params.scalar_inputs, params.wide_inputs);
          if (addresses.indexed) {
            if (params.index >= 32 || params.index == output || params.index == params.base ||
                (params.index_width != 32 && params.index_width != 64)) return {Summary::kUnproven};
            result.shape = static_cast<std::uint8_t>((output << 3) | computed_index);
            result.payload = params.index | (params.index_width == 64 ? 32u : 0u) | store_index;
          } else {
            if (!std::in_range<std::int32_t>(source.store_displacement)) return {Summary::kUnproven};
            result.shape = static_cast<std::uint8_t>((output << 3) | computed_offset);
            result.payload = static_cast<std::uint32_t>(source.store_displacement);
          }
          return result;
        }
        if (!addresses.indexed && std::in_range<std::int32_t>(source.store_displacement)) {
          // Pack the base mask, data slot + 1 (zero denotes XZR) and width
          // into 16 bits. Preserve the complete signed offset independently.
          result.shape = offset_store_shape;
          const auto data = source.store_input ? *source.store_input + 1 : 0;
          result.inputs = static_cast<std::uint16_t>(addresses.writes | (data << 8) |
              ((std::countr_zero(source.store_bits) - 3u) << 14));
          result.payload = static_cast<std::uint32_t>(source.store_displacement);
          return result;
        }
        result.shape = address_shape;
        // Status disambiguates the two width bits from reader flags.
        result.payload = (addresses.writes << 8) | ((std::countr_zero(source.store_bits) - 3u) << 24);
        if (source.store_input) result.inputs = static_cast<std::uint16_t>(*source.store_input + 1);
        if (addresses.indexed) {
          if (params.index >= 32 || (params.index_width != 32 && params.index_width != 64))
            return {Summary::kUnproven};
          result.inputs |= static_cast<std::uint16_t>(((params.index + 1) << 8) |
                                                     (params.index_width == 64 ? 0x8000 : 0));
          result.payload |= (addresses.indexed << 16) | store_index;
        }
        return result;
      }
      const auto& body = source.stateful;
      // A closed state adapter executes writes even if their destination
      // cannot be named by an entry argument. The summary tag carries
      // the effect independently of the optional address roles.
      if ((local || status == Summary::kTailWriter) &&
          !source.load_result && !source.extra_outputs && !source.scalar.result_bits &&
          body.inputs && body.inputs <= UINT16_MAX && body.result_register < 32 &&
          !(body.wide_inputs & ~body.inputs) && !(source.stateful_references & ~body.wide_inputs) &&
          (body.result_bits == 32 || body.result_bits == 64) &&
          !(addresses.Registers() & ~(body.wide_inputs & UINT8_MAX))) {
        // The low byte describes the normal result. The remaining three
        // bytes carry address roles on that same proof revision. This is
        // not a typed load and never encodes a derived input as identity.
        Published result(status);
        result.shape = stateful_shape;
        result.inputs = static_cast<std::uint16_t>(body.inputs);
        result.payload = body.result_register | (body.result_bits == 64 ? wide_result : 0) |
                         (source.adapter_commits_result ? deferred_result : 0) |
                         (addresses.reads << 8) | (addresses.writes << 16) |
                         ((addresses.indexed & addresses.Registers()) << 24);
        return result;
      }
      if (status == Summary::kTailWriter) return {Summary::kUnproven};
      if (local && (addresses.Registers() & UINT8_MAX) && !source.extra_outputs &&
          !source.scalar.result_bits) {
        Published result(status);
        result.shape = address_shape;
        const auto& params = source.memory_parameters;
        const auto loaded = source.load_destination.value_or(source.load_result.value_or(32));
        if (source.load_result && *source.load_result < 32 && loaded < 32 && params.base < 8 &&
            addresses.reads == (1u << params.base) && !addresses.writes &&
            !(params.wide_inputs & ~params.scalar_inputs) &&
            !(params.scalar_inputs & (1u << loaded)) &&
            (source.load_bits == 32 || source.load_bits == 64)) {
          // Low byte is result + 1. High byte stores index + 1 and its
          // width. A forwarding signature need not have a local access site.
          if (!addresses.indexed && !params.index_width) {
            result.inputs = static_cast<std::uint16_t>(*source.load_result + 1);
          } else if (addresses.indexed == addresses.reads && params.index < 32 &&
                     (params.index_width == 32 || params.index_width == 64)) {
            result.inputs = static_cast<std::uint16_t>((*source.load_result + 1) |
                ((params.index + 1) << 8) | (params.index_width == 64 ? 0x8000 : 0));
          }
        }
        result.payload = (addresses.reads & UINT8_MAX) |
                         ((addresses.writes & UINT8_MAX) << 8) |
                         ((addresses.indexed & addresses.Registers() & UINT8_MAX) << 16);
        if (result.inputs) {
          result.shape = reader_shape;
          result.payload = addresses.reads | (std::uint32_t{params.scalar_inputs} << 8) |
                           (std::uint32_t{params.wide_inputs} << 16) | (loaded << 26);
          if (source.load_bits == 32) result.payload |= word_load;
          if ((result.inputs >> 8) && params.signed_index && params.index_width == 32)
            result.payload |= signed_index;
        }
        return result;
      }
      const auto outputs = source.extra_outputs;
      const auto& scalar = outputs ? source.computation : source.scalar;
      if (status != Summary::kPrivateNoAbrupt ||
          (scalar.result_bits != 32 && scalar.result_bits != 64) ||
          scalar.result_register >= 32 || (scalar.wide_inputs & ~scalar.inputs) ||
          (outputs & (std::uint32_t{1} << scalar.result_register)) ||
          scalar.inputs > (outputs ? UINT8_MAX : UINT16_MAX))
        return {status};
      const auto shape = present | (scalar.result_bits == 64 ? wide_result : 0) |
                         (outputs ? multiple : 0) | scalar.result_register;
      Published result(status);
      result.shape = static_cast<std::uint8_t>(shape);
      if (!outputs && scalar.inputs <= UINT8_MAX) {
        const auto code = detail::PreciseInputs::Encode(scalar);
        result.inputs = static_cast<std::uint16_t>(code);
        result.payload = static_cast<std::uint32_t>(code >> 16);
        result.state |= static_cast<std::uint8_t>(precise | ((code >> 48) << status_bits));
        return result;
      }
      const auto code = outputs ? detail::PackedInputs::Encode(scalar) : scalar.inputs;
      if (outputs) result.state = 0;  // No optional guarantees before WithGuarantees.
      result.inputs = static_cast<std::uint16_t>(code);
      result.state |= static_cast<std::uint8_t>((code >> 16) << status_bits);
      result.payload = outputs ? outputs : scalar.wide_inputs;
      if (!outputs)
        for (unsigned i = 0; i < detail::PackedInputs::slots; ++i)
          result.payload |= detail::PackedInputs::NarrowCode(scalar, i) << (16 + 2 * i);
      return result;
    }

    void Attach(detail::CallEffects& effects, std::size_t site) const {
      if (shape == stateful_shape &&
          (Status() == Summary::kPrivate || Status() == Summary::kPrivateNoAbrupt ||
           Status() == Summary::kTailWriter)) {
        auto& call = effects.state_calls.emplace_back(StateCall{
            site, {(payload >> 8) & UINT8_MAX, StatefulWrites(), payload >> 24}});
        call.normal = {inputs, static_cast<std::uint8_t>(payload & 31u),
                       static_cast<std::uint8_t>(payload & wide_result ? 64 : 32)};
        call.normal.commit = payload & deferred_result;
        return;
      }
      const auto store_shape = shape & store_shape_mask;
      if (ComputedStore()) {
        const auto base = 1u << ((state >> status_bits) & 7u);
        auto& call = effects.state_calls.emplace_back(StateCall{site, {0, base, 0}});
        call.store_output = shape >> 3;
        call.store_bits = 8u << (state >> 6);
        const auto masks = detail::StoreInputs::Decode(inputs);
        call.scalar_inputs = masks.inputs;
        call.wide_inputs = masks.wide;
        if (store_shape == computed_offset) {
          call.store_displacement = std::bit_cast<std::int32_t>(payload);
        } else {
          call.inputs.indexed = base;
          call.index_input = payload & 31u;
          call.index_width = payload & 32u ? 64 : 32;
          AttachStoreIndex(call);
        }
        return;
      }
      if (shape == offset_store_shape && Status() == Summary::kSingleStore) {
        auto& call = effects.state_calls.emplace_back(
            StateCall{site, {0, inputs & 0xffu, 0}});
        if (const auto data = (inputs >> 8) & 63u) call.store_input = data - 1;
        call.store_bits = 8u << (inputs >> 14);
        call.store_displacement = std::bit_cast<std::int32_t>(payload);
        return;
      }
      if (shape == address_shape || shape == reader_shape) {
        const auto base = payload & UINT8_MAX;
        auto& call = effects.state_calls.emplace_back(StateCall{site, {base}});
        if (shape == reader_shape) {
          call.load_result = (inputs & UINT8_MAX) - 1;
          call.load_destination = (payload >> 26) & 31u;
          call.load_bits = payload & word_load ? 32 : 64;
          call.signed_index = (payload & signed_index) != 0;
          call.scalar_inputs = static_cast<std::uint8_t>(payload >> 8);
          call.wide_inputs = static_cast<std::uint8_t>(payload >> 16);
          if (inputs >> 8) call.inputs.indexed = base;
        } else {
          call.inputs.writes = (payload >> 8) & UINT8_MAX;
          call.inputs.indexed = (payload >> 16) & UINT8_MAX;
          if (Status() == Summary::kSingleStore) {
            call.store_bits = 8u << ((payload >> 24) & 3u);
            if (call.inputs.indexed) AttachStoreIndex(call);
            if (inputs & UINT8_MAX) call.store_input = (inputs & UINT8_MAX) - 1;
          }
        }
        if (const auto index = (inputs >> 8) & 0x7f) {
          call.index_input = static_cast<std::uint8_t>(index - 1);
          call.index_width = inputs & 0x8000 ? 64 : 32;
        }
        return;
      }
      if (!(shape & present)) return;
      const auto outputs = MultipleResults() ? payload & ~PrimaryBit() : 0u;
      artifact::ScalarInterface scalar{};
      if (outputs) {
        const auto code = inputs | (static_cast<unsigned>(state >> status_bits) << 16);
        scalar = detail::PackedInputs::Decode(code);
        if (code && !scalar.inputs) return;
      } else if (state & precise) {
        const auto code = inputs | (std::uint64_t{payload} << 16) |
                          (std::uint64_t{(state >> status_bits) & 1u} << 48);
        if (code >= detail::PreciseInputs::combinations) return;
        scalar = detail::PreciseInputs::Decode(code);
      } else {
        scalar.inputs = inputs;
        scalar.wide_inputs = payload & 0xffffu;
        for (unsigned i = 0; i < detail::PackedInputs::slots; ++i)
          scalar.input_widths[i] = detail::PackedInputs::widths[(payload >> (16 + 2 * i)) & 3];
      }
      scalar.result_register = shape & 31u;
      scalar.result_bits = (shape & wide_result) ? 64u : 32u;
      effects.scalar_calls.push_back({site, scalar, outputs});
    }
  };
  static_assert(sizeof(Published) == 8);
  struct ProofDirectory;
  std::unique_ptr<ProofDirectory> proofs_;
  std::unique_ptr<std::atomic<Published>[]> summaries_;
  const AddressEntry* FindAddress(Location key) const;
  void DescribeFirstHop(artifact::ReadingCall& call) const;
  bool OwnsEntry(std::size_t index, Location key) const;
  const artifact::VirtualAddress* DispatchEntry(std::size_t id) const;
  Result RecoverRoot(std::size_t index, detail::CheckedReturns* checked,
                     std::vector<artifact::FunctionArgument>* arguments = nullptr,
                     std::uint32_t inputs = 0, std::span<const artifact::DataWindow> windows = {},
                     artifact::RecoveryEvidence* evidence = nullptr,
                     std::vector<std::size_t>* bound_targets = nullptr) const;
  enum class CallResolution { kProvisional, kRangeOrigins, kPartial, kAddresses, kBound };
  artifact::CallSummary DescribeCalls(std::size_t index, const Flow& flow, CallResolution resolution,
                                      artifact::RecoveryEvidence* prefix = nullptr,
                                      std::size_t refused_offset = SIZE_MAX,
                                      std::uint32_t guard_inputs = 0,
                                      std::span<const RegisterFacts::Read> report_only = {}) const;
  std::optional<artifact::EntryRegion> SolveEntry(
      Flow& flow, std::vector<artifact::EntryStop> stops, std::uint32_t target_registers) const;
  artifact::Bytes EntryBytes(std::size_t index) const;
  void ReadWindow(std::size_t index, artifact::RecoveryEvidence& evidence) const;
  void ReadControl(std::size_t index, Flow& flow, artifact::RecoveryEvidence& evidence,
                   std::optional<std::size_t> resume_point = {}) const;
  void PlanCleanups(std::size_t index, const Flow& flow,
                    detail::CallEffects& effects) const;
  std::optional<Failure> Resolve(std::size_t index, Flow& flow,
                                 bool guard_register_calls = false,
                                 std::size_t* first_unbound = nullptr) const;
};
// Borrow the same immutable image and machine but never share a proof
// directory. Outputs require local binding throughout the call chain.
class CallIndex::LocalDefinitionReading {
 public:
  explicit LocalDefinitionReading(const CallIndex& primary)
      : calls_(primary.functions_, primary.model_, primary.target_, primary.solve_, primary.reading_,
               primary.entry_windows_, primary.procedures_) {
    calls_.assume_local_definitions_ = true;
  }
  Result Recover(std::size_t index, std::span<const artifact::DataWindow> windows,
                 std::vector<std::size_t>* targets = nullptr) const {
    return calls_.Recover(index, nullptr, calls_.reading_.inputs, windows, nullptr, targets);
  }
  // Never accept checked dependencies from the primary binding domain.
  std::optional<artifact::CheckedSource> RecoverChecked(
      std::size_t index, std::vector<std::size_t>* targets = nullptr) const {
    return calls_.RecoverChecked(index, {}, nullptr, targets);
  }
 private:
  CallIndex calls_;
};
}  // namespace abcd::native
