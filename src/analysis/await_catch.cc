// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/await_catch.h"

#include <algorithm>
#include <bit>
#include <new>
#include <set>
#include <stdexcept>
#include <type_traits>

#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/coroutine.h"
#include "yield_catch_graph.h"

namespace abcd::analysis {
namespace {
enum class FirstUse : std::uint8_t { kUnknown, kRead, kWrite, kExit, kSplit };
struct WorkLimit {};
void Charge(std::uint64_t& remaining, std::uint64_t units = 1) {
  if (units > remaining) throw WorkLimit{};
  remaining -= units;
}
struct CatchProbe {
  abc::CodeOffset handler;
  abc::RegisterId slot;
  abc::CodeOffset suspension;
};

// Follow the original Before/Commit edges until a slot is read, overwritten
// by ordinary source, or leaves the method. The enclosing proof stops on the
// first failed query, so every visited state is reusable across later queries.
class CatchRegisterPaths {
 public:
  CatchRegisterPaths(const OriginalYieldCatchGraph& graph, std::size_t bytes, std::uint64_t& work,
      std::optional<abc::CodeOffset> settlement, std::span<const AwaitRegion> awaits)
      : graph_(graph), work_(work), settlement_(settlement), awaits_(awaits),
        memory_(bytes), checked_(&memory_), pending_(&memory_) {}

  bool Unobserved(const CatchProbe& probe) {
    const auto& flow = graph_.flow;
    const auto at = std::lower_bound(flow.instructions.begin(), flow.instructions.end(), probe.handler,
        [&](const auto& instruction, auto pc) { Charge(work_); return instruction.pc < pc; });
    if (at == flow.instructions.end() || at->pc != probe.handler) return false;
    const auto site = static_cast<std::size_t>(at - flow.instructions.begin());
    // Catch entry only writes acc. Local-register queries start at Before.
    constexpr std::size_t kPhasesPerInstruction = 2;
    const auto root = site * kPhasesPerInstruction;
    if (root >= flow.nodes.size() || flow.nodes[root].phase != ExceptionPhase::kBefore ||
        flow.nodes[root].instruction.value != site) return false;
    pending_.clear();
    const auto add = [&](ExceptionNodeId node) {
      Charge(work_, 1 + std::bit_width(checked_.size()));
      if (checked_.insert({node.value, probe.slot}).second) pending_.push_back(node);
    };
    add({static_cast<std::uint32_t>(root)});
    const auto matches = [&](const ScalarSlot& slot) {
      const auto* reg = std::get_if<abc::RegisterId>(&slot);
      return reg && *reg == probe.slot;
    };
    for (std::size_t i = 0; i < pending_.size(); ++i) {
      Charge(work_);
      const auto& node = flow.nodes[pending_[i].value];
      const auto instruction = node.instruction.value;
      if (settlement_ && flow.instructions[instruction].pc >= *settlement_) continue;
      if (!graph_.completed_exits.empty()) {
        Charge(work_, 1 + std::bit_width(graph_.completed_exits.size()));
        if (std::ranges::binary_search(graph_.completed_exits, node.instruction, {}, &CompletedAsyncExit::first)) continue;
      }
      const auto& registers = flow.instructions[instruction].effects.normal_registers;
      if (node.phase == ExceptionPhase::kBefore) {
        // Raw reads are conservative. A protocol commit skipped by native
        // control, including another THROW's resume stores, cannot kill a slot.
        if (std::ranges::any_of(std::span(registers.reads).first(registers.read_count), matches) ||
            (registers.range && probe.slot.value >= registers.range->first.value &&
             probe.slot.value - registers.range->first.value < registers.range->count)) return false;
      } else if (node.phase == ExceptionPhase::kCommit && graph_.retained[instruction] &&
                 registers.write && matches(*registers.write) &&
                 (!graph_.interior[instruction] || CommitsAwait(flow.instructions[instruction].pc, probe.slot))) {
        continue;
      }
      for (const auto& edge : std::span(node.successors).first(node.successor_count)) add(edge.target);
    }
    return true;
  }

 private:
  bool CommitsAwait(abc::CodeOffset pc, abc::RegisterId slot) {
    const auto after = std::upper_bound(awaits_.begin(), awaits_.end(), pc,
        [&](auto offset, const AwaitRegion& region) { Charge(work_); return offset < region.await; });
    if (after == awaits_.begin()) return false;
    const auto& region = *std::prev(after);
    // An independently certified ordinary await retains these definitions on
    // fulfillment. Its raw Before edge already reaches the same handler on
    // rejection, without executing the commits. Other removed protocol writes
    // cannot kill a probe even if they happen to reuse the same register.
    return (pc == region.result_store && slot == region.result) ||
        (pc == region.mode_store && slot == region.resume_mode);
  }

  const OriginalYieldCatchGraph& graph_;
  std::uint64_t& work_;
  std::optional<abc::CodeOffset> settlement_;
  std::span<const AwaitRegion> awaits_;
  detail::IdfScratch memory_;
  std::pmr::set<CatchFlowState> checked_;
  std::pmr::vector<ExceptionNodeId> pending_;
};
constexpr std::size_t kResumeRegisters = 2;
// Standard lazy binary segment tree uses fewer than 4*N nodes for N leaves.
constexpr std::size_t kTreeNodesPerSlot = 4;
class FirstUseIndex {
 public:
  FirstUseIndex(std::span<FirstUse> nodes, std::size_t slots, std::uint64_t& work)
      : nodes_(nodes), slots_(slots), work_(work) {}
  void Reset(FirstUse use) { nodes_[1] = use; }
  void Assign(std::size_t begin, std::size_t end, FirstUse use) {
    if (begin != end) Assign(1, 0, slots_, begin, end, use);
  }
  FirstUse At(std::size_t slot) {
    std::size_t node = 1, begin = 0, end = slots_;
    while (true) {
      Charge(work_);
      if (nodes_[node] != FirstUse::kSplit) return nodes_[node];
      const auto middle = begin + (end - begin) / 2;
      node *= 2;
      if (slot < middle) end = middle;
      else { ++node; begin = middle; }
    }
  }

 private:
  void Assign(std::size_t node, std::size_t begin, std::size_t end,
              std::size_t first, std::size_t last, FirstUse use) {
    Charge(work_);
    if (first <= begin && end <= last) { nodes_[node] = use; return; }
    if (nodes_[node] != FirstUse::kSplit) {
      nodes_[node * 2] = nodes_[node];
      nodes_[node * 2 + 1] = nodes_[node];
      nodes_[node] = FirstUse::kSplit;
    }
    const auto middle = begin + (end - begin) / 2;
    if (first < middle) Assign(node * 2, begin, middle, first, last, use);
    if (last > middle) Assign(node * 2 + 1, middle, end, first, last, use);
  }
  std::span<FirstUse> nodes_;
  std::size_t slots_;
  std::uint64_t& work_;
};
const AwaitRegion& Region(const AwaitRegion& region) { return region; }
const YieldRegion& Region(const YieldSite& site) { return site.origin; }
abc::CodeOffset Start(const AwaitRegion& region) { return region.await; }
abc::CodeOffset Start(const YieldRegion& region) { return region.create; }

template <class Certificate>
std::variant<AwaitCatchProof, AwaitCatchFailure> ProveCatchInputs(
    const abc::MethodBody& body, std::span<const Certificate> regions,
    abc::ProfileId profile, std::uint64_t frame_size,
    abc::CodeOffset completion_handler, SemanticBudget budget,
    std::optional<abc::CodeOffset> settlement = std::nullopt,
    std::span<const AwaitRegion> awaits = {},
    std::span<const CatchFlowEvidence> flow = {},
    const OriginalYieldCatchGraph* original = nullptr) {
  const auto fail = [](AwaitCatchError kind, std::optional<abc::CodeOffset> pc = {}) {
    return AwaitCatchFailure{kind, pc};
  };
  if (regions.empty()) return AwaitCatchProof{};
  if (settlement) {
    if constexpr (std::is_same_v<Certificate, YieldSite>) {
      for (const auto& region : regions)
        if (region.origin.execution != YieldExecution::kAsynchronous)
          return fail(AwaitCatchError::kRegion, *settlement);
    }
    if (*settlement >= completion_handler) return fail(AwaitCatchError::kRegion, *settlement);
  }
  try {
    auto work = budget.work;
    const auto charge = [&] { Charge(work); };
    const auto completed_exits = original ? original->completed_exits : std::span<const CompletedAsyncExit>{};
    std::size_t lower = 0;
    for (const auto& exit : completed_exits) {
      charge();
      if (exit.first.value < lower || exit.last < exit.first || exit.last.value >= body.instructions.size())
        return fail(AwaitCatchError::kRegion);
      lower = std::size_t(exit.last.value) + 1;
    }
    const auto retain = [&](std::size_t bytes) {
      if (bytes > budget.bytes) throw std::bad_alloc{};
      budget.bytes -= bytes;
    };
    std::optional<ExceptionDispatch> local_dispatch;
    if (!original) {
      auto selected = BuildExceptionDispatch(body, profile, {budget.bytes});
      if (const auto* error = std::get_if<DispatchFailure>(&selected)) {
        // Only boundary failures guarantee a real PC, including PC0.
        const auto pc = error->kind == DispatchError::kInvalidBoundary
            ? std::optional{error->offset} : std::nullopt;
        return fail(error->kind == DispatchError::kResourceLimit
            ? AwaitCatchError::kResourceLimit : AwaitCatchError::kRegion, pc);
      }
      local_dispatch = std::get<ExceptionDispatch>(std::move(selected));
      retain(local_dispatch->spans.capacity() * sizeof(DispatchSpan));
    }
    const auto& dispatch = original ? original->dispatch : *local_dispatch;
    std::size_t probe_count = 0;
    for (const auto& certificate : regions) {
      auto count = kResumeRegisters;
      if constexpr (std::is_same_v<Certificate, YieldSite>) {
        if (const auto& registers = Region(certificate).private_registers) {
          const auto* range = std::get_if<YieldPrivateRegisterRange>(&*registers);
          if (std::holds_alternative<DelegateErasedDefinitions>(*registers)) {
            // Only generator normalization, which verifies the original SSA
            // before issuing these certificates, supplies the original graph.
            if (!original) return fail(AwaitCatchError::kRegion, Start(certificate.origin));
            count = 0;
          } else {
            const auto slots = range ? std::size_t(range->count) : AsyncYieldRegisters{}.size();
            if (slots > budget.bytes / sizeof(CatchProbe) / 2) throw std::bad_alloc{};
            count = 2 * slots;
          }
        }
      }
      if (count > budget.bytes / sizeof(CatchProbe) - probe_count) throw std::bad_alloc{};
      probe_count += count;
    }
    std::vector<CatchProbe> probes; probes.reserve(probe_count);
    retain(probes.capacity() * sizeof(CatchProbe));
    const auto target_at = [&](abc::CodeOffset pc) {
      Charge(work, 1 + std::bit_width(dispatch.spans.size()));
      return dispatch.Find(pc);
    };
    const auto local = [&](abc::CodeOffset pc) {
      const auto target = target_at(pc);
      return target && target->handler_pc != completion_handler;
    };
    for (const auto& certificate : regions) {
      const auto& region = Region(certificate);
      charge();
      const auto target = target_at(Start(region));
      if (target != target_at(region.reject) ||
          region.result.value >= frame_size || region.resume_mode.value >= frame_size)
        return fail(AwaitCatchError::kRegion, Start(region));
      if constexpr (std::is_same_v<Certificate, YieldSite>) {
        if (region.awaited_rejections &&
            (target != target_at(region.awaited_rejections->value) || target != target_at(region.awaited_rejections->returned)))
          return fail(AwaitCatchError::kRegion, Start(region));
        if (region.private_registers) {
          if (std::holds_alternative<DelegateErasedDefinitions>(*region.private_registers)) continue;
          const auto probe = [&](abc::RegisterId slot, bool written_on_next) {
            charge();
            // Only result and mode commits survive async NEXT. The omitted
            // writes must be unobserved on that edge; injected THROW and
            // return rejection can also bypass them at a user catch.
            if (written_on_next && (region.execution != YieldExecution::kAsynchronous ||
                    (slot != region.result && slot != region.resume_mode)))
              probes.push_back({region.continuation, slot, Start(region)});
            if (target && target->handler_pc != completion_handler) probes.push_back({target->handler_pc, slot, Start(region)});
          };
          if (const auto* range = std::get_if<YieldPrivateRegisterRange>(&*region.private_registers)) {
            if (range->first.value >= frame_size || range->count > frame_size - range->first.value)
              return fail(AwaitCatchError::kRegion, Start(region));
            for (std::uint32_t i = 0; i < range->count; ++i) probe({range->first.value + i}, true);
          } else {
            const auto& roles = std::get<AsyncYieldRegisters>(*region.private_registers);
            std::array<std::pair<abc::RegisterId, bool>, AsyncYieldRegisters{}.size()> slots;
            for (std::size_t i = 0; i < roles.size(); ++i)
              slots[i] = {roles[i], i < static_cast<std::size_t>(AsyncYieldRole::kReturnResult)};
            std::ranges::sort(slots);
            for (auto at = slots.begin(); at != slots.end();) {
              const auto slot = at->first;
              if (slot.value >= frame_size) return fail(AwaitCatchError::kRegion, Start(region));
              bool next = false;
              do { next |= at->second; ++at; } while (at != slots.end() && at->first == slot);
              probe(slot, next);
            }
          }
          continue;
        }
      }
      if (!target || target->handler_pc == completion_handler) continue;
      probes.push_back({target->handler_pc, region.result, Start(region)});
      probes.push_back({target->handler_pc, region.resume_mode, Start(region)});
    }
    if (probes.empty()) return AwaitCatchProof{budget.work - work};
    std::sort(probes.begin(), probes.end(), [&](const auto& a, const auto& b) {
      charge();
      return a.handler > b.handler;
    });
    if (probes.size() > budget.bytes / sizeof(abc::RegisterId)) throw std::bad_alloc{};
    std::vector<abc::RegisterId> slots;
    slots.reserve(probes.size());
    retain(slots.capacity() * sizeof(abc::RegisterId));
    for (const auto& probe : probes) { charge(); slots.push_back(probe.slot); }
    std::sort(slots.begin(), slots.end(), [&](auto a, auto b) { charge(); return a < b; });
    slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
    if (slots.size() > budget.bytes / kTreeNodesPerSlot / sizeof(FirstUse))
      throw std::bad_alloc{};
    std::vector<FirstUse> nodes(slots.size() * kTreeNodesPerSlot, FirstUse::kUnknown);
    retain(nodes.capacity() * sizeof(FirstUse));
    FirstUseIndex uses{nodes, slots.size(), work};
    if (slots.size() > budget.bytes / kTreeNodesPerSlot / sizeof(FirstUse))
      throw std::bad_alloc{};
    std::vector<FirstUse> suffix_nodes(slots.size() * kTreeNodesPerSlot, FirstUse::kExit);
    retain(suffix_nodes.capacity() * sizeof(FirstUse));
    FirstUseIndex suffix_reads{suffix_nodes, slots.size(), work};
    // FindAwaitRegions forbids interior entries but deliberately allows entry
    // at the retained continuation load. Such an entry may observe the old
    // result; only protocol-owned continuation edges make that read local.
    // Creation order differs from continuation order for a yield inside
    // another yield's RETURN cleanup. Index continuation PCs independently;
    // lower_bound on creation-ordered certificates would miss external entries
    // and could incorrectly treat an incoming private result as overwritten.
    struct Continuation { abc::CodeOffset pc; std::size_t region; };
    constexpr auto kContinuationStorage = sizeof(Continuation) + sizeof(std::uint8_t);
    if (regions.size() > budget.bytes / kContinuationStorage) throw std::bad_alloc{};
    std::vector<std::uint8_t> continuation_entries(regions.size());
    std::vector<Continuation> continuations;
    continuations.reserve(regions.size());
    retain(continuation_entries.capacity());
    retain(continuations.capacity() * sizeof(Continuation));
    for (std::size_t i = 0; i < regions.size(); ++i) {
      charge(); continuations.push_back({Region(regions[i]).continuation, i});
    }
    std::sort(continuations.begin(), continuations.end(), [&](const auto& a, const auto& b) {
      charge(); return a.pc < b.pc;
    });
    const auto entry = [&](abc::CodeOffset pc, std::optional<abc::CodeOffset> source) {
      const auto found = std::lower_bound(continuations.begin(), continuations.end(), pc,
          [&](const Continuation& continuation, abc::CodeOffset target) {
            charge(); return continuation.pc < target;
          });
      if (found != continuations.end() && found->pc == pc && source != Region(regions[found->region]).branch)
        continuation_entries[found->region] = 1;
    };
    for (const auto& site : body.instructions) {
      charge();
      if (site.branch_target) entry(*site.branch_target, site.offset);
    }
    for (const auto& handler : body.handlers) { charge(); entry(handler.offset, std::nullopt); }
    std::optional<CatchRegisterPaths> paths;
    bool suffix_known = true;
    std::optional<abc::CodeOffset> suffix_target;
    const auto position = [&](std::uint64_t reg) {
      return static_cast<std::size_t>(std::lower_bound(slots.begin(), slots.end(), reg,
          [&](abc::RegisterId slot, std::uint64_t value) {
            charge(); return slot.value < value;
          }) - slots.begin());
    };
    const auto mark = [&](const ScalarSlot& slot, FirstUse use) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&slot))
        uses.Assign(position(reg->value), position(std::uint64_t(reg->value) + 1), use);
    };
    std::size_t next_probe = 0, suffix_region = regions.size(), suffix_await = awaits.size();
    auto suffix_exit = completed_exits.size();
    for (auto site = body.instructions.rbegin(); site != body.instructions.rend(); ++site) {
      charge();
      while (suffix_region && site->offset < Start(Region(regions[suffix_region - 1]))) {
        charge(); --suffix_region;
      }
      const auto* region = suffix_region ? &Region(regions[suffix_region - 1]) : nullptr;
      while (suffix_await && site->offset < awaits[suffix_await - 1].await) { charge(); --suffix_await; }
      const auto* awaited = suffix_await ? &awaits[suffix_await - 1] : nullptr;
      const auto index = static_cast<std::size_t>(site.base() - body.instructions.begin() - 1);
      while (suffix_exit && index < completed_exits[suffix_exit - 1].first.value) { charge(); --suffix_exit; }
      const auto lifted = LiftSemanticInstruction(*site, profile, frame_size);
      const auto* instruction = std::get_if<SemanticInstruction>(&lifted);
      // A closed suffix with no possible reads proves a register dead even
      // through branches/loops. Keep the straight-prefix overwrite proof too;
      // neither proof treats a branch or an unknown register effect as an exit.
      // Reads are accumulated, including unreachable sites; writes never erase
      // them. Certified protocol-local reads refer to new definitions, not the
      // incoming value. Every encoded/exception target must stay in the suffix.
      const auto target = [&](abc::CodeOffset pc) {
        if (!suffix_target || pc < *suffix_target) suffix_target = pc;
      };
      bool folded_protocol = awaited && site->offset <= awaited->continuation;
      const bool native_exit = (settlement && site->offset >= *settlement) ||
          (suffix_exit && index <= completed_exits[suffix_exit - 1].last.value);
      if constexpr (std::is_same_v<Certificate, YieldSite>) {
        // Async NEXT may go around independent source code. Only the actual
        // rejected throw ends the owned raw corridor.
        const auto* cleanup = region && region->return_route ? &*region->return_route : nullptr;
        folded_protocol |= region &&
            (region->form == YieldForm::kDelegate ? site->offset < region->continuation :
             region->execution == YieldExecution::kAsynchronous && site->offset <= region->reject &&
                (!cleanup || site->offset < cleanup->cleanup || site->offset >= cleanup->payload));
      }
      // Exact YieldStar/Iterator.Close, async yield and shared awaits prove
      // private reads reached from their own definitions. Their internal
      // control cannot enter an earlier suspension's continuation.
      // External entries and user handler boundaries are checked by the owner.
      // Only the retained native await/yield anchor's exception edge survives.
      if (!folded_protocol && !native_exit) {
        if (site->branch_target) target(*site->branch_target);
        if (const auto dispatch_target = target_at(site->offset)) target(dispatch_target->handler_pc);
      } else if (folded_protocol && ((region && site->offset == Start(*region)) || (awaited && site->offset == awaited->await))) {
        if (const auto dispatch_target = target_at(site->offset)) target(dispatch_target->handler_pc);
      }
      // Raw operand effects can omit hidden frame windows (arguments). Only
      // full semantic lifting may declare the suffix's read set complete.
      if (folded_protocol || native_exit) {
        // Native await/yield observes the incoming accumulator and private state,
        // neither of which is a probed local. Do not count recycled registers
        // in later exact delegates as reads of an earlier delegate's values.
      } else if (instruction) {
        const auto& effect = instruction->effects.normal_registers;
        for (std::size_t i = 0; i < effect.read_count; ++i) {
          if (const auto* reg = std::get_if<abc::RegisterId>(&effect.reads[i])) {
            // A certified single-entry resume protocol defines result/mode before
            // reading them. This is a local def-use fact, not a kill of reads
            // elsewhere in the suffix. External continuation entries disable it.
            bool in_resume = region && site->offset <= region->continuation;
            if constexpr (std::is_same_v<Certificate, YieldSite>) {
              if (region && region->execution == YieldExecution::kAsynchronous)
                in_resume = site->offset == region->continuation;
            }
            const bool local_read = in_resume &&
                (site->offset != region->continuation || !continuation_entries[suffix_region - 1]) &&
                ((*reg == region->result && site->offset > region->result_store) ||
                 (*reg == region->resume_mode && site->offset > region->mode_store));
            if (local_read) continue;
            suffix_reads.Assign(position(reg->value), position(std::uint64_t(reg->value) + 1), FirstUse::kRead);
          }
        }
        if (effect.range)
          suffix_reads.Assign(position(effect.range->first.value),
              position(std::uint64_t(effect.range->first.value) + effect.range->count), FirstUse::kRead);
      } else {
        // Only the exact resume protocol certified on this unchanged body has
        // complete coroutine reads here. Suspend preserves frame values but
        // does not observe arbitrary locals; subsequent reads still accumulate.
        // Never use generic raw effects: arguments can hide frame-wide reads.
        const bool protocol = region && (site->offset == Start(*region) ||
            site->offset == region->suspend || site->offset == region->resume ||
            site->offset == region->mode);
        const auto coroutine = LiftCoroutineInstruction(site->decoded, frame_size);
        const auto read = [&](const ScalarSlot& slot) {
          if (const auto* reg = std::get_if<abc::RegisterId>(&slot))
            suffix_reads.Assign(position(reg->value), position(std::uint64_t(reg->value) + 1), FirstUse::kRead);
        };
        if (const auto* transfer = std::get_if<CoroutineTransfer>(&coroutine); protocol && transfer) {
          read(transfer->state); read(transfer->value);
        } else if (const auto* value = std::get_if<CoroutineRead>(&coroutine); protocol && value) {
          read(value->state);
        } else if constexpr (std::is_same_v<Certificate, YieldSite>) {
          // The owner has checked both explicit iterator-result operands.
          // This local certificate does not authorize generic raw effects.
          if (region && site->offset == region->create) {
            for (std::size_t operand = 0; operand < site->decoded.operand_count; ++operand)
              read(abc::RegisterId{static_cast<std::uint32_t>(site->decoded.operands[operand].raw_bits)});
          } else suffix_known = false;
        } else suffix_known = false;
      }
      if (native_exit) {
        // Exact generator settlement and outer rejection wrapper:
        // neither observes an incoming local. VM value/flag/exception loads
        // only observe this tail's own definitions; state is owner-private.
        uses.Reset(FirstUse::kExit);
      } else if (!instruction) {
        const auto coroutine = LiftCoroutineInstruction(site->decoded, frame_size);
        const auto* transfer = std::get_if<CoroutineTransfer>(&coroutine);
        const auto next = site.base();
        // The owner proved this final settlement/return tail and private state.
        // It exits without observing other registers. Do not treat arbitrary
        // coroutine operations or settlements under a user catch as exits.
        const bool final_resolve = transfer &&
            transfer->kind == CoroutineTransferKind::kResolve &&
            next != body.instructions.end() &&
            next->decoded.opcode == abc::Opcode::kRETURN &&
            next->decoded.operand_count == 0 &&
            std::uint64_t(site->offset.value) + site->decoded.size == next->offset.value &&
            std::uint64_t(next->offset.value) + next->decoded.size ==
                completion_handler.value;
        if (final_resolve && !local(site->offset)) {
          uses.Reset(FirstUse::kExit);
          mark(transfer->state, FirstUse::kRead);
          mark(transfer->value, FirstUse::kRead);
        } else {
          uses.Reset(FirstUse::kUnknown);
        }
      } else {
        const bool throws_locally = instruction->effects.exceptional !=
            ExceptionalCompletion::kImpossible && local(site->offset);
        const bool branch = std::holds_alternative<BranchOperation>(instruction->operation) ||
                            std::holds_alternative<JumpOperation>(instruction->operation);
        const bool exits = std::holds_alternative<ReturnOperation>(instruction->operation) ||
            (std::holds_alternative<ThrowOperation>(instruction->operation) && !throws_locally);
        if (throws_locally || branch) uses.Reset(FirstUse::kUnknown);
        else if (exits) uses.Reset(FirstUse::kExit);
        const auto& registers = instruction->effects.normal_registers;
        // A normal-only write cannot kill the incoming value on a local
        // exception edge. Reads precede writes and therefore win below.
        if (registers.write && !throws_locally && !branch)
          mark(*registers.write, FirstUse::kWrite);
        for (std::size_t i = 0; i < registers.read_count; ++i)
          mark(registers.reads[i], FirstUse::kRead);
        if (registers.range)
          uses.Assign(position(registers.range->first.value),
              position(std::uint64_t(registers.range->first.value) + registers.range->count),
              FirstUse::kRead);
      }
      if (next_probe < probes.size() && probes[next_probe].handler > site->offset)
        return fail(AwaitCatchError::kRegion, probes[next_probe].suspension);
      while (next_probe < probes.size() && probes[next_probe].handler == site->offset) {
        const auto& probe = probes[next_probe++];
        const auto use = uses.At(position(probe.slot.value));
        const bool unread_suffix = suffix_known && (!suffix_target || *suffix_target >= probe.handler) &&
            suffix_reads.At(position(probe.slot.value)) == FirstUse::kExit;
        if (use != FirstUse::kWrite && use != FirstUse::kExit && !unread_suffix) {
          // The raw proof is validated by the public wrapper before this scan.
          // Its queries are in original await order, with two storage roles.
          if (use != FirstUse::kRead && !flow.empty()) {
            auto at = std::lower_bound(flow.begin(), flow.end(), probe.suspension,
                [&](const CatchFlowEvidence& evidence, abc::CodeOffset pc) {
                  charge(); return evidence.query.await < pc;
                });
            bool covered = false;
            for (; at != flow.end() && at->query.await == probe.suspension; ++at) {
              charge();
              if (at->query.handler == probe.handler && at->query.slot == probe.slot)
                switch (at->outcome) {
                  case CatchFlowOutcome::kUnobserved:
                  case CatchFlowOutcome::kCovered:
                  case CatchFlowOutcome::kTerminal:
                  case CatchFlowOutcome::kCoveredAndTerminal: covered = true; break;
                  case CatchFlowOutcome::kObservedRead:
                  case CatchFlowOutcome::kUnknownEffect: covered = false; break;
                }
            }
            if (covered) continue;
          }
          if (use != FirstUse::kRead && original) {
            if (!paths) {
              if constexpr (std::is_same_v<Certificate, AwaitRegion>)
                paths.emplace(*original, budget.bytes, work, settlement, regions);
              else paths.emplace(*original, budget.bytes, work, settlement, awaits);
            }
            if (paths->Unobserved(probe)) continue;
          }
          auto failure = fail(AwaitCatchError::kObservedRegister, probe.suspension);
          failure.observation = AwaitCatchObservation{probe.handler, probe.slot,
              use == FirstUse::kRead ? CatchInputPrefix::kRead : CatchInputPrefix::kUnprovedPaths,
              suffix_known, !suffix_target || *suffix_target >= probe.handler};
          return failure;
        }
      }
      if (next_probe == probes.size()) return AwaitCatchProof{budget.work - work};
    }
    return fail(AwaitCatchError::kRegion);
  } catch (const WorkLimit&) { return fail(AwaitCatchError::kResourceLimit);
  } catch (const std::bad_alloc&) { return fail(AwaitCatchError::kResourceLimit);
  } catch (const std::length_error&) { return fail(AwaitCatchError::kResourceLimit); }
}
}  // namespace

std::variant<AwaitCatchProof, AwaitCatchFailure> ProveAwaitCatchInputs(
    const abc::MethodBody& body, std::span<const AwaitRegion> regions,
    abc::ProfileId profile, std::uint64_t frame_size,
    abc::CodeOffset completion_handler, SemanticBudget budget, std::optional<abc::CodeOffset> settlement) {
  return ProveCatchInputs(body, regions, profile, frame_size, completion_handler, budget, settlement);
}
std::variant<AwaitCatchProof, AwaitCatchFailure> ProveAwaitCatchInputsWithFlow(
    const abc::MethodBody& body, std::span<const AwaitRegion> regions,
    abc::ProfileId profile, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const AwaitCatchFlowProof& proof, SemanticBudget budget) {
  const auto verified = VerifyAwaitCatchFlow(body, regions, profile, frame_size, completion_handler, proof, budget);
  if (const auto* error = std::get_if<CatchFlowFailure>(&verified))
    return AwaitCatchFailure{error->kind == CatchFlowError::kResourceLimit || error->kind == CatchFlowError::kWorkLimit
        ? AwaitCatchError::kResourceLimit : AwaitCatchError::kRegion, error->pc};
  const auto cost = std::get<CatchFlowCost>(verified);
  if (cost.work > budget.work) return AwaitCatchFailure{AwaitCatchError::kResourceLimit, {}};
  budget.work -= cost.work;
  auto result = ProveCatchInputs(body, regions, profile, frame_size, completion_handler,
      budget, std::nullopt, {}, proof.queries);
  if (auto* accepted = std::get_if<AwaitCatchProof>(&result)) accepted->work_units += cost.work;
  return result;
}
std::variant<AwaitCatchProof, AwaitCatchFailure> ProveYieldCatchInputs(
    const abc::MethodBody& body, std::span<const YieldSite> regions,
    abc::ProfileId profile, std::uint64_t frame_size,
    abc::CodeOffset completion_handler, SemanticBudget budget, std::optional<abc::CodeOffset> settlement,
    std::span<const AwaitRegion> awaits) {
  return ProveCatchInputs(body, regions, profile, frame_size, completion_handler, budget, settlement, awaits);
}
std::variant<AwaitCatchProof, AwaitCatchFailure> ProveAwaitCatchInputsWithOriginalGraph(
    const abc::MethodBody& body, std::span<const AwaitRegion> regions,
    abc::ProfileId profile, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const OriginalYieldCatchGraph& original, SemanticBudget budget, abc::CodeOffset settlement) {
  const auto count = body.instructions.size();
  if (original.flow.instructions.size() != count || original.retained.size() != count ||
      original.interior.size() != count) return AwaitCatchFailure{AwaitCatchError::kRegion, {}};
  return ProveCatchInputs(body, regions, profile, frame_size, completion_handler, budget,
      settlement, {}, {}, &original);
}
std::variant<AwaitCatchProof, AwaitCatchFailure> ProveYieldCatchInputsWithOriginalGraph(
    const abc::MethodBody& body, std::span<const YieldSite> regions,
    abc::ProfileId profile, std::uint64_t frame_size, abc::CodeOffset completion_handler,
    const OriginalYieldCatchGraph& original, SemanticBudget budget,
    std::optional<abc::CodeOffset> settlement, std::span<const AwaitRegion> awaits) {
  const auto count = body.instructions.size();
  if (original.flow.instructions.size() != count || original.retained.size() != count ||
      original.interior.size() != count) return AwaitCatchFailure{AwaitCatchError::kRegion, {}};
  for (const auto& site : regions) {
    const auto& origin = site.origin;
    const bool asynchronous = origin.execution == YieldExecution::kAsynchronous;
    const bool delegate = origin.form == YieldForm::kDelegate;
    const bool has_delegate_registers = origin.private_registers &&
        (std::holds_alternative<YieldPrivateRegisterRange>(*origin.private_registers) ||
         std::holds_alternative<DelegateErasedDefinitions>(*origin.private_registers));
    if (asynchronous != settlement.has_value() ||
        (delegate ? !has_delegate_registers || origin.awaited_rejections.has_value() ||
                        (asynchronous && !std::holds_alternative<DelegateErasedDefinitions>(*origin.private_registers)) :
          asynchronous ? !origin.private_registers || !origin.awaited_rejections :
                         origin.private_registers.has_value()))
      return AwaitCatchFailure{AwaitCatchError::kRegion, origin.create};
  }
  // Only fast-unknown probes borrow this topology. The same path walk
  // recognizes actual raw reads and never uses an omitted write as a kill.
  return ProveCatchInputs(body, regions, profile, frame_size, completion_handler,
      budget, settlement, awaits, {}, &original);
}
}  // namespace abcd::analysis
