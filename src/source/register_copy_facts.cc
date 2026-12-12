// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "register_copy_facts.h"

#include <algorithm>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>

#include "abcd/abc/profile_capabilities.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/exception_ssa.h"
#include "abcd/analysis/normal_flow.h"
#include "abcd/analysis/raw_event_graph.h"
#include "abcd/analysis/register_effect.h"
#include "abcd/analysis/register_ssa.h"
#include "abcd/analysis/semantic_ir.h"
#include "method_timing.h"

namespace abcd::source {
namespace {
using namespace analysis;

using Slot = std::uint32_t;
constexpr Slot kUntracked = UINT32_MAX;
Slot FrameSlot(const ScalarSlot& slot, std::uint32_t registers) {
  if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) return reg->value;
  return registers;  // The accumulator is outside the register file.
}

struct Copy {
  Slot destination, source;
};
std::optional<Copy> RegisterCopy(const ScalarAssignment* assignment, std::uint32_t registers) {
  if (!assignment || assignment->completion != CompletionEffect::kNormal) return {};
  const auto* source = std::get_if<ScalarValue>(&assignment->expression);
  if (!source) return {};
  if (const auto* reg = std::get_if<abc::RegisterId>(source))
    return Copy{FrameSlot(assignment->destination, registers), reg->value};
  if (std::holds_alternative<Accumulator>(*source))
    return Copy{FrameSlot(assignment->destination, registers), registers};
  return {};
}
std::optional<Copy> RegisterCopy(const abc::BodyInstruction& site, std::uint32_t registers) {
  const auto lifted = LiftScalarInstruction(site.decoded, registers);
  return RegisterCopy(std::get_if<ScalarAssignment>(&lifted), registers);
}

class Storage {
 public:
  explicit Storage(std::size_t bytes) : bytes_(bytes) {}
  bool Admit(std::size_t count, std::size_t width) {
    if (count > bytes_ / width) return false;
    bytes_ -= count * width;
    return true;
  }
  template <class T> bool Reserve(std::vector<T>& out, std::size_t count) {
    if (!Admit(count, sizeof(T))) return false;
    out.reserve(count);
    return Admit(out.capacity() - count, sizeof(T));
  }
  std::size_t Remaining() const { return bytes_; }

 private:
  std::size_t bytes_;
};

struct Transfer {
  Slot write = kUntracked;
  Slot copy = kUntracked;
  std::optional<BlockId> handler;
  bool unknown = false;
  bool may_be_omitted = false;
};
struct BlockState {
  bool reached = false;
  bool queued = false;
};
struct MeetSlot {
  Slot old_group, incoming_group, slot;
  auto operator<=>(const MeetSlot&) const = default;
};

// Block entry stores an equivalence partition, not the register's last raw
// definition. Different versions on two paths may still agree on aliasing.
// Refining the intersection splits its classes, so a block is queued only on
// reachability or proven equality changes. Scratch is O(B*R + I), where R is
// the number of copied slots. The byte allowance bounds dense partitions.
class RegisterCopies {
 public:
  RegisterCopies(std::uint32_t slots, const NormalFlow& flow, std::span<const Transfer> transfers,
                 Slot accumulator, Storage& storage)
      : slots_(slots), flow_(flow), transfers_(transfers), accumulator_(accumulator) {
    const auto blocks = flow.blocks.size();
    if (slots == 0 || blocks > storage.Remaining() / sizeof(Slot) / slots ||
        !storage.Reserve(entries_, blocks * slots) || !storage.Reserve(row_, slots) ||
        !storage.Reserve(meet_, slots) || !storage.Reserve(states_, blocks) ||
        !storage.Reserve(pending_, blocks)) return;
    entries_.resize(blocks * slots);
    row_.resize(slots); meet_.resize(slots); states_.resize(blocks);
    ready_ = true;
  }

  bool Prove(std::span<const std::uint8_t> selected, std::vector<std::uint8_t>& redundant) {
    if (!ready_ || flow_.blocks.empty()) return false;
    Clear();
    Seed(BlockId{0});
    while (!pending_.empty()) {
      const auto id = pending_.back(); pending_.pop_back();
      states_[id.value].queued = false;
      UseEntry(id);
      const auto& block = flow_.blocks[id.value];
      for (auto i = block.first_instruction; i < block.first_instruction + block.instruction_count; ++i) {
        MethodTiming::Poll();
        const auto& transfer = transfers_[i];
        if (transfer.handler) {
          // An unknown effect cannot establish an equality on the throwing edge.
          // The VM writes the caught value to the accumulator, not a frame slot.
          if (transfer.unknown) Clear();
          const auto previous = accumulator_ == kUntracked ? Slot{} : row_[accumulator_];
          if (accumulator_ != kUntracked) row_[accumulator_] = slots_ + i;
          Seed(*transfer.handler);
          if (accumulator_ != kUntracked) row_[accumulator_] = previous;
        }
        Apply(i, transfer);
      }
      for (std::uint8_t edge = 0; edge < block.successor_count; ++edge)
        Seed(block.successors[edge].target);
    }
    for (std::uint32_t b = 0; b < flow_.blocks.size(); ++b) {
      if (!states_[b].reached) continue;
      UseEntry(BlockId{b});
      const auto& block = flow_.blocks[b];
      for (auto i = block.first_instruction; i < block.first_instruction + block.instruction_count; ++i) {
        MethodTiming::Poll();
        const auto& transfer = transfers_[i];
        if (selected[i] && transfer.copy != kUntracked)
          redundant[i] = row_[transfer.write] == row_[transfer.copy];
        Apply(i, transfer);
      }
    }
    return true;
  }

 private:
  std::span<Slot> Entry(BlockId id) {
    return std::span(entries_).subspan(std::size_t{id.value} * slots_, slots_);
  }
  void UseEntry(BlockId id) { std::ranges::copy(Entry(id), row_.begin()); }
  void Clear() { std::iota(row_.begin(), row_.end(), Slot{0}); }
  void Apply(std::uint32_t i, const Transfer& transfer) {
    if (transfer.unknown) Clear();
    else if (transfer.write != kUntracked) {
      // A copy known to preserve its destination does so with or without
      // its transfer. Otherwise an omitted copy may break either relation.
      const bool copies = transfer.copy != kUntracked &&
          (!transfer.may_be_omitted || row_[transfer.write] == row_[transfer.copy]);
      row_[transfer.write] = copies ? row_[transfer.copy] : slots_ + i;
    }
  }
  void Seed(BlockId id) {
    auto& state = states_[id.value];
    auto entry = Entry(id);
    for (Slot s = 0; s < slots_; ++s)
      meet_[s] = {state.reached ? entry[s] : 0, row_[s], s};
    std::ranges::sort(meet_);
    bool changed = !state.reached;
    const MeetSlot* previous = nullptr;
    Slot representative = 0;
    for (const auto& item : meet_) {
      if (!previous || previous->old_group != item.old_group || previous->incoming_group != item.incoming_group)
        representative = item.slot;
      changed |= entry[item.slot] != representative;
      entry[item.slot] = representative;
      previous = &item;
    }
    state.reached = true;
    if (changed && !state.queued) { state.queued = true; pending_.push_back(id); }
  }

  std::uint32_t slots_;
  const NormalFlow& flow_;
  std::span<const Transfer> transfers_;
  Slot accumulator_;
  std::vector<Slot> entries_, row_;
  std::vector<MeetSlot> meet_;
  std::vector<BlockState> states_;
  std::vector<BlockId> pending_;
  bool ready_ = false;
};

class AsyncStateEffects final : public RawEventExtension, public RawEventSemantics {
 public:
  AsyncStateEffects(const abc::MethodBody& body, abc::ProfileId profile,
                    const abc::FrameLayout& frame)
      : body_(body), profile_(profile), frame_(frame) {}

  InstructionLift Lift(const abc::BodyInstruction& site) override {
    MethodTiming::Poll();
    return LiftSemanticInstruction(site, profile_, frame_.registers, &frame_);
  }
  bool Complete() const override { return true; }

  std::optional<RawEventExtensionEffect> Effect(std::size_t i) const override {
    const auto& site = body_.instructions[i];
    const auto effect = LiftRegisterEffect(site.decoded, frame_.registers);
    const auto* known = std::get_if<RegisterEffect>(&effect);
    if (!known) return {};
    const auto coroutine = LiftCoroutineInstruction(site.decoded, frame_.registers);
    const auto* transfer = std::get_if<CoroutineTransfer>(&coroutine);
    auto registers = *known;
    if (transfer && transfer->kind == CoroutineTransferKind::kSuspend) {
      // The interpreter saves the frame before returning to the caller.
      // SaveFrameToContext stores its accumulator too. The caller's return
      // value is not an accumulator definition on the resume edge.
      registers.write.reset();
    }
    return RawEventExtensionEffect{registers, std::holds_alternative<CoroutineRead>(coroutine)
        ? ExceptionalCompletion::kImpossible : ExceptionalCompletion::kMayThrow};
  }

  bool Resume(std::size_t i) const override {
    const auto lifted = LiftCoroutineInstruction(body_.instructions[i].decoded, frame_.registers);
    const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
    return transfer && transfer->kind == CoroutineTransferKind::kSuspend;
  }

 private:
  const abc::MethodBody& body_;
  const abc::ProfileId profile_;
  const abc::FrameLayout& frame_;
};

// The only tracked origin is a particular successful definition. Ordinary
// definitions and entry values start the opposite fact. Copies and phi inputs
// are edges, so a value reached by both origins cannot be renamed. The two
// facts grow monotonically even when a phi forms a loop with its own copies.
enum class Origin : std::uint8_t { kUnknown, kAsync, kOrdinary, kMixed };
constexpr Origin Merge(Origin a, Origin b) {
  return static_cast<Origin>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

constexpr auto kPhases = RawEventGraph::kPhases;
constexpr InstructionId Before(std::size_t i) {
  return {static_cast<std::uint32_t>(i * kPhases)};
}
constexpr InstructionId Commit(std::size_t i) {
  return {Before(i).value + 1};
}

std::optional<RegisterSsa> AsyncStateSsa(const abc::MethodBody& body, abc::ProfileId profile,
                                         const abc::FrameLayout& frame,
                                         std::span<std::uint8_t> unreachable, std::size_t bytes) {
  RawEventArena arena({bytes});
  RawEventGraph graph(body, arena);
  const auto dispatch = graph.Select(profile);
  graph.Allocate();
  AsyncStateEffects effects(body, profile, frame);
  graph.Connect(dispatch, profile, frame.registers, &effects, &effects);
  const auto nodes = graph.Nodes();
  // A reachable unknown effect must not make a handler disappear or allow an
  // old register definition to flow through a write that has no VM contract.
  {
    std::pmr::vector<std::uint8_t> reached(nodes.size(), 0, arena.Resource());
    std::pmr::vector<std::uint32_t> pending(arena.Resource());
    reached[0] = 1;
    pending.push_back(0);
    while (!pending.empty()) {
      MethodTiming::Poll();
      const auto at = pending.back();
      pending.pop_back();
      const auto& node = nodes[at];
      if (node.unknown) return {};
      for (std::size_t e = 0; e < node.count; ++e) {
        const auto target = node.next[e];
        if (reached[target]) continue;
        reached[target] = 1;
        pending.push_back(target);
      }
    }
    for (std::size_t i = 0; i < unreachable.size(); ++i) {
      MethodTiming::Poll();
      unreachable[i] = !reached[Before(i).value];
    }
  }
  // The raw graph already owns every phase effect and successor ordinal.
  // Its catch and resume entries keep their different accumulator effects.
  IdfQuota work{arena.RemainingWork()};
  auto built = RegisterSsa::BuildRawEvents(graph, frame.registers, work, {arena.Available()});
  MethodTiming::Checkpoint();
  if (auto* ssa = std::get_if<RegisterSsa>(&built)) return std::move(*ssa);
  const auto exhausted = std::visit([](const auto& error) {
    using T = std::decay_t<decltype(error)>;
    if constexpr (std::is_same_v<T, RegisterUseFailure>)
      return error.kind == RegisterUseError::kResourceLimit || error.kind == RegisterUseError::kWorkLimit;
    else if constexpr (std::is_same_v<T, IdfError> || std::is_same_v<T, DominatorError>)
      return error == T::kResourceLimit || error == T::kWorkLimit;
    else
      return std::is_same_v<T, SsaError>;
  }, built);
  if (exhausted) throw std::bad_alloc{};
  return {};
}

template<class Fact>
struct CopyPhiInput {
  bool from_predecessor = true;
  std::optional<Fact> from_entry;
};

template<class Fact, class Ssa, class Seed, class Join, class ReadBefore, class PhaseSite,
         class SelectPhi = std::nullptr_t>
std::pmr::vector<Fact> CopyOrigins(const abc::MethodBody& body, std::uint32_t registers,
    const Ssa& ssa, Fact ordinary, Seed seed, Join join,
    ReadBefore read_before, PhaseSite phase_site, RawEventArena& arena, SelectPhi select_phi = nullptr) {
  const auto values = ssa.Values();
  auto resource = arena.Resource();
  std::pmr::vector<Fact> origins(values.size(), Fact{}, resource);
  constexpr auto kNoEdge = std::numeric_limits<std::size_t>::max();
  struct Edge { std::uint32_t to; std::size_t next; };
  std::pmr::vector<std::size_t> heads(values.size(), kNoEdge, resource);
  std::pmr::vector<Edge> edges(resource);
  std::pmr::vector<std::uint32_t> pending(resource);
  const auto link = [&](SsaValueId input, std::uint32_t output) {
    const auto next = heads[input.value];
    heads[input.value] = edges.size();
    edges.push_back({output, next});
  };
  for (const auto& input : ssa.AllInputs()) {
    MethodTiming::Poll();
    if constexpr (std::is_same_v<SelectPhi, std::nullptr_t>) {
      link(input.value, input.phi.value);
    } else {
      const auto selected = select_phi(input);
      if (selected.from_predecessor) link(input.value, input.phi.value);
      if (selected.from_entry)
        origins[input.phi.value] = join(*selected.from_entry, origins[input.phi.value]);
    }
  }
  for (std::uint32_t v = 0; v < values.size(); ++v) {
    MethodTiming::Poll();
    const auto& value = values[v];
    if (const auto root = seed(SsaValueId{v})) {
      origins[v] = join(*root, origins[v]);
    } else if (std::holds_alternative<PhiValue>(value.origin)) {
      if (origins[v] == Fact{}) continue;
    } else {
      const auto* write = std::get_if<InstructionValue>(&value.origin);
      if (write) {
        const auto index = phase_site(write->instruction, ExceptionPhase::kCommit);
        if (index && RegisterCopy(body.instructions[*index], registers)) {
          const auto reads = read_before(*index);
          if (reads.size() == 1) {
            link(reads.front().value, v);
            continue;
          }
        }
      }
      origins[v] = ordinary;
    }
    pending.push_back(v);
  }
  while (!pending.empty()) {
    MethodTiming::Poll();
    const auto v = pending.back();
    pending.pop_back();
    for (auto e = heads[v]; e != kNoEdge; e = edges[e].next) {
      MethodTiming::Poll();
      const auto to = edges[e].to;
      const auto merged = join(origins[v], origins[to]);
      if (merged == origins[to]) continue;
      origins[to] = merged;
      pending.push_back(to);
    }
  }
  return origins;
}

struct TransportOrigin {
  enum class Kind { kUnknown, kOther, kSeed, kMixed };
  Kind kind = Kind::kUnknown;
  SsaValueId seed{};
  bool operator==(const TransportOrigin&) const = default;
};

TransportOrigin JoinTransport(TransportOrigin input, TransportOrigin current) {
  using enum TransportOrigin::Kind;
  if (current.kind == kUnknown) return input;
  if (input.kind == kUnknown || input == current) return current;
  return {kMixed};
}
}  // namespace

namespace {
template<class CopyAt, class TransferAt>
std::vector<std::uint8_t> RedundantCopies(const NormalFlow& flow, std::uint32_t registers,
    std::span<const std::uint8_t> selected, Storage& storage, CopyAt copy_at,
    TransferAt transfer_at, std::span<const std::uint8_t> preserved = {}) {
  const auto size = selected.size();
  if (size >= UINT32_MAX || size > storage.Remaining() / (2 * sizeof(Slot))) return {};
  std::vector<Slot> slots;
  if (!storage.Reserve(slots, 2 * size)) return {};
  for (std::size_t i = 0; i < size; ++i) {
    MethodTiming::Poll();
    if (const auto copy = copy_at(i)) {
      slots.push_back(copy->destination);
      slots.push_back(copy->source);
    }
  }
  std::ranges::sort(slots);
  slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
  if (slots.empty() || slots.size() > UINT32_MAX - size) return {};
  const auto dense = [&](Slot slot) {
    const auto found = std::lower_bound(slots.begin(), slots.end(), slot);
    return found != slots.end() && *found == slot ? static_cast<Slot>(found - slots.begin()) : kUntracked;
  };
  std::vector<Transfer> transfers;
  std::vector<std::uint8_t> redundant;
  if (!storage.Reserve(transfers, size) || !storage.Reserve(redundant, size)) return {};
  for (std::size_t i = 0; i < size; ++i) {
    MethodTiming::Poll();
    Transfer transfer;
    transfer.may_be_omitted = !preserved.empty() && !preserved[i];
    if (const auto copy = copy_at(i)) {
      transfer.write = dense(copy->destination);
      transfer.copy = dense(copy->source);
    } else {
      const auto [effect, target] = transfer_at(i);
      transfer.unknown = !effect;
      if (effect && effect->write) transfer.write = dense(FrameSlot(*effect->write, registers));
      if (target) {
        const auto block = std::ranges::lower_bound(flow.blocks, target->handler_pc, {}, &FlowBlock::begin);
        if (block == flow.blocks.end() || block->begin != target->handler_pc) return {};
        transfer.handler = BlockId{static_cast<std::uint32_t>(block - flow.blocks.begin())};
      }
    }
    transfers.push_back(transfer);
  }
  redundant.resize(size);
  RegisterCopies copies(static_cast<std::uint32_t>(slots.size()), flow, transfers, dense(registers), storage);
  if (!copies.Prove(selected, redundant)) return {};
  return redundant;
}
template <class Ssa, class ReadBefore, class PhaseSite, class Unreachable, class RegistersAt>
std::optional<AsyncStateCopies> StateCopyFacts(const abc::MethodBody& body,
    const abc::FrameLayout& frame, std::size_t enter, abc::RegisterId state,
    const Ssa& ssa, std::optional<SsaValueId> seed, std::optional<SsaValueId> store,
    ReadBefore read_before, PhaseSite phase_site, Unreachable unreachable, RegistersAt registers_at,
    std::size_t bytes) {
  if (!seed || !store) return {};
  const auto size = body.instructions.size();
  RawEventArena arena({bytes});
  const auto origins = CopyOrigins(body, frame.registers, ssa, Origin::kOrdinary,
      [&](SsaValueId value) -> std::optional<Origin> {
        if (value == *seed) return Origin::kAsync;
        return {};
      }, Merge, read_before, phase_site, arena);
  if (origins[store->value] != Origin::kAsync) return {};

  AsyncStateCopies result;
  if (size > arena.Available() / 2) throw std::bad_alloc{};
  result.removed.resize(size);
  result.operands.resize(size);
  arena.Retain(result.removed.capacity() + result.operands.capacity());

  // A pivot must be a local reserved for the async state throughout the
  // method. A physical register may carry ordinary values at other sites;
  // those writes and reads stay in the body and disqualify only that pivot.
  struct Candidate { bool written = false; bool ordinary = false; };
  std::pmr::map<abc::RegisterId, Candidate> candidates(arena.Resource());
  const auto values = ssa.Values();
  for (std::size_t v = 0; v < values.size(); ++v) {
    MethodTiming::Poll();
    const auto& value = values[v];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    const auto* definition = std::get_if<InstructionValue>(&value.origin);
    if (!reg || !definition) continue;
    if (reg->value < frame.locals) {
      auto& candidate = candidates[*reg];
      candidate.written |= origins[v] == Origin::kAsync;
      candidate.ordinary |= origins[v] != Origin::kAsync;
    }
    if (origins[v] != Origin::kAsync) continue;
    const auto i = phase_site(definition->instruction, ExceptionPhase::kCommit);
    if (!i) return {};
    if (*i == enter + 1) continue;
    // CopyOrigins permits only the seed and pure copies to define an
    // instruction value with this identity. The seed writes the accumulator.
    result.removed[*i] = 1;
  }
  std::pmr::vector<std::uint8_t> demanded(values.size(), 0, arena.Resource());
  std::pmr::vector<SsaValueId> pending(arena.Resource());
  const auto demand = [&](SsaValueId id) {
    if (!demanded[id.value]) {
      demanded[id.value] = 1;
      pending.push_back(id);
    }
  };
  for (const auto& read : ssa.AllReads()) {
    MethodTiming::Poll();
    const auto at = phase_site(read.instruction, ExceptionPhase::kBefore);
    if (!at) return {};
    const auto i = *at;
    const auto& value = values[read.value.value];
    const auto origin = origins[read.value.value];
    if (origin == Origin::kMixed) return {};
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (!reg) {
      if (origin == Origin::kAsync && !result.removed[i]) demand(read.value);
      continue;
    }
    if (origin != Origin::kAsync) {
      if (const auto at = candidates.find(*reg); at != candidates.end())
        at->second.ordinary = true;
      continue;
    }
    if (result.removed[i]) continue;
    const auto& site = body.instructions[i];
    const auto lifted = registers_at(i);
    const auto* effect = lifted ? &*lifted : nullptr;
    if (!effect || (effect->range && read.ordinal >= effect->read_count)) return {};
    std::uint8_t selected = 0;
    for (std::size_t k = 0; k < site.decoded.operand_count; ++k) {
      const auto& operand = site.decoded.operands[k];
      if (operand.kind != abc::OperandKind::kRegister || operand.raw_bits != reg->value ||
          operand.access == abc::OperandAccess::kWrite) continue;
      if (operand.access != abc::OperandAccess::kRead) return {};
      selected |= std::uint8_t{1} << k;
    }
    if (!selected) return {};
    result.operands[i] |= selected;
  }
  // Retained accumulator observations still need their value, including
  // resume/mode reads. A state load used solely to feed removed stores has
  // no remaining consumers; phi edges preserve demand on each origin.
  while (!pending.empty()) {
    MethodTiming::Poll();
    const auto id = pending.back();
    pending.pop_back();
    for (const auto& input : ssa.Inputs(id)) demand(input.value);
  }
  for (std::size_t v = 0; v < values.size(); ++v) {
    MethodTiming::Poll();
    if (v == seed->value || demanded[v] || origins[v] != Origin::kAsync ||
        !std::holds_alternative<Accumulator>(values[v].slot)) continue;
    const auto* definition = std::get_if<InstructionValue>(&values[v].origin);
    if (!definition) continue;
    const auto i = phase_site(definition->instruction, ExceptionPhase::kCommit);
    if (!i) return {};
    result.removed[*i] = 1;
  }
  const auto qualified = [](const auto& entry) {
    const auto& candidate = entry.second;
    return candidate.written && !candidate.ordinary;
  };
  auto pivot = candidates.find(state);
  if (pivot == candidates.end() || !qualified(*pivot))
    pivot = std::ranges::find_if(candidates, qualified);
  if (pivot == candidates.end()) return {};
  result.state = pivot->first;
  // SSA has no definitions or reads for an unreachable handler or block.
  // Its pure copies that touch the reserved state still have to disappear
  // before the layout checker can reserve that register for the protocol.
  // Reuse the original Before/Commit/Catch/Resume reachability for this
  // decision. Normal entries, selected throws and resumes all count.
  for (std::size_t i = 0; i < size; ++i) {
    MethodTiming::Poll();
    if (!unreachable(i)) continue;
    const auto copy = RegisterCopy(body.instructions[i], frame.registers);
    if (copy && (copy->source == result.state.value || copy->destination == result.state.value))
      result.removed[i] = 1;
  }
  // The caller established the entry's single encoded register write.
  result.operands[enter + 1] = 1;
  return result;
}

bool Exhausted(const RawEventFailure& failure) {
  return failure.kind == RawEventError::kResourceLimit || failure.kind == RawEventError::kWorkLimit;
}
}  // namespace

std::vector<std::uint8_t> ProveRedundantRegisterCopies(
    const abc::MethodBody& body, abc::ProfileId profile, std::uint32_t registers,
    std::span<const std::uint8_t> selected, std::size_t bytes) {
  if (body.instructions.size() != selected.size() || selected.size() >= UINT32_MAX ||
      selected.size() > bytes / (2 * sizeof(Slot))) return {};
  Storage storage(bytes);
  const auto normal = BuildNormalFlow(body, {storage.Remaining()});
  const auto* flow = std::get_if<NormalFlow>(&normal);
  if (!flow || !storage.Admit(flow->blocks.capacity(), sizeof(FlowBlock))) return {};
  const auto dispatched = BuildExceptionDispatch(body, profile, {storage.Remaining()});
  const auto* dispatch = std::get_if<ExceptionDispatch>(&dispatched);
  if (!dispatch || !storage.Admit(dispatch->spans.capacity(), sizeof(DispatchSpan))) return {};
  const auto copy_at = [&](std::size_t i) { return RegisterCopy(body.instructions[i], registers); };
  const auto transfer_at = [&](std::size_t i) {
    const auto& site = body.instructions[i];
    const auto lifted = LiftRegisterEffect(site.decoded, registers);
    const auto* effect = std::get_if<RegisterEffect>(&lifted);
    auto target = dispatch->Find(site.offset);
    if (target) {
      const auto meaning = LiftSemanticInstruction(site, profile, registers);
      const auto* semantic = std::get_if<SemanticInstruction>(&meaning);
      if (semantic && semantic->effects.exceptional == ExceptionalCompletion::kImpossible)
        target.reset();
    }
    return std::pair{effect ? std::optional{*effect} : std::nullopt, target};
  };
  return RedundantCopies(*flow, registers, selected, storage, copy_at, transfer_at);
}

std::vector<std::uint8_t> ProveRedundantRegisterCopies(
    const NormalFlow& normal, const ExceptionFlow& flow, std::uint32_t registers,
    std::span<const std::uint8_t> selected, std::size_t bytes,
    std::span<const std::uint8_t> preserved) {
  if (flow.instructions.size() != selected.size() || selected.size() > flow.nodes.size() / 2 ||
      (!preserved.empty() && preserved.size() != selected.size()) ||
      normal.blocks.empty() || std::size_t(normal.blocks.back().first_instruction) +
          normal.blocks.back().instruction_count != selected.size()) return {};
  Storage storage(bytes);
  const auto copy_at = [&](std::size_t i) {
    return RegisterCopy(std::get_if<ScalarAssignment>(&flow.instructions[i].operation), registers);
  };
  const auto transfer_at = [&](std::size_t i) {
    // CaptureFlow builds paired Before/Commit nodes in original instruction
    // order. Catch entries are separate and the original handler writes acc.
    const auto& edge = flow.nodes[2 * i].exception;
    return std::pair{std::optional{flow.instructions[i].effects.normal_registers},
                     edge ? edge->target : std::nullopt};
  };
  return RedundantCopies(normal, registers, selected, storage, copy_at, transfer_at, preserved);
}

std::optional<AsyncStateCopies> ProveAsyncStateCopies(
    const abc::MethodBody& body, abc::ProfileId profile, const abc::FrameLayout& frame,
    std::size_t enter, abc::RegisterId state, std::size_t bytes) {
  if (!abc::HasPinnedRuntimeSemantics(profile) ||
      enter >= body.instructions.size() || body.instructions.size() - enter <= 1)
    return {};
  try {
    const auto size = body.instructions.size();
    Storage storage(bytes);
    std::vector<std::uint8_t> unreachable;
    if (!storage.Reserve(unreachable, size)) throw std::bad_alloc{};
    unreachable.resize(size);
    const auto ssa = AsyncStateSsa(body, profile, frame, unreachable, storage.Remaining());
    if (!ssa) return {};
    if (!storage.Admit(ssa->AllocatedBytes(), 1)) throw std::bad_alloc{};
    const auto registers_at = [&](std::size_t i) -> std::optional<RegisterEffect> {
      const auto lifted = LiftRegisterEffect(body.instructions[i].decoded, frame.registers);
      const auto* effect = std::get_if<RegisterEffect>(&lifted);
      if (!effect) return {};
      return *effect;
    };
    const auto phase_site = [&](InstructionId site, ExceptionPhase phase) -> std::optional<std::size_t> {
      const auto i = site.value / kPhases;
      if (i >= size || site != (phase == ExceptionPhase::kBefore ? Before(i) : Commit(i))) return {};
      return i;
    };
    auto proof = StateCopyFacts(body, frame, enter, state, *ssa,
        ssa->Write(Commit(enter)), ssa->Write(Commit(enter + 1)),
        [&](std::size_t i) { return ssa->Reads(Before(i)); }, phase_site,
        [&](std::size_t i) { return unreachable[i] != 0; },
        registers_at, storage.Remaining());
    if (proof) proof->unreachable = std::move(unreachable);
    return proof;
  } catch (const RawEventFailure& error) {
    if (Exhausted(error)) throw std::bad_alloc{};
    return {};
  }
}

std::optional<AsyncStateCopies> ProveAsyncStateCopies(
    const abc::MethodBody& body, const abc::FrameLayout& frame, std::size_t enter,
    abc::RegisterId state, const ExceptionFlow& flow, const ExceptionSsa& ssa,
    std::size_t bytes) {
  if (enter >= body.instructions.size() || body.instructions.size() - enter <= 1 ||
      flow.instructions.size() != body.instructions.size()) return {};
  const auto read = [&](std::size_t i) { return ssa.Reads({static_cast<std::uint32_t>(2 * i)}); };
  const auto write = [&](std::size_t i) { return ssa.Write({static_cast<std::uint32_t>(2 * i + 1)}); };
  const auto phase_site = [&](InstructionId site, ExceptionPhase phase) -> std::optional<std::size_t> {
    if (site.value >= flow.nodes.size()) return {};
    const auto& node = flow.nodes[site.value];
    if (node.phase != phase || node.instruction.value >= flow.instructions.size()) return {};
    return node.instruction.value;
  };
  const auto registers_at = [&](std::size_t i) -> std::optional<RegisterEffect> {
    return flow.instructions[i].effects.normal_registers;
  };
  try {
    // A real register copy always has a read and a commit in reachable SSA.
    // Only such copies consult this test, so no second reachability walk is needed.
    return StateCopyFacts(body, frame, enter, state, ssa, write(enter), write(enter + 1), read, phase_site,
        [&](std::size_t i) { return read(i).empty() && !write(i); }, registers_at, bytes);
  } catch (const RawEventFailure& error) {
    if (Exhausted(error)) throw std::bad_alloc{};
    return {};
  }
}

std::variant<std::vector<std::uint8_t>, RegisterTransportFailure>
ProveRegisterValueTransport(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const ExceptionFlow& flow, const ExceptionSsa& ssa,
    std::span<const RegisterValueTransport> routes, std::size_t bytes) {
  const auto read = [&](std::size_t i) { return ssa.Reads({static_cast<std::uint32_t>(2 * i)}); };
  const auto write = [&](std::size_t i) { return ssa.Write({static_cast<std::uint32_t>(2 * i + 1)}); };
  const auto phase_site = [&](InstructionId site, ExceptionPhase phase) -> std::optional<std::size_t> {
    if (site.value >= flow.nodes.size()) return {};
    const auto& node = flow.nodes[site.value];
    if (node.phase != phase || node.instruction.value >= flow.instructions.size()) return {};
    return node.instruction.value;
  };
  RawEventArena arena({bytes});
  std::pmr::vector<SsaValueId> seeds(arena.Resource());
  seeds.reserve(routes.size());
  for (const auto& route : routes) {
    MethodTiming::Poll();
    const auto root = write(route.definition);
    if (!root) return RegisterTransportFailure{body.instructions[route.definition].offset};
    seeds.push_back(*root);
  }
  std::ranges::sort(seeds);
  seeds.erase(std::ranges::unique(seeds).begin(), seeds.end());
  auto next_seed = seeds.begin();
  using enum TransportOrigin::Kind;
  const auto origins = CopyOrigins(body, frame.registers, ssa, TransportOrigin{kOther},
      [&](SsaValueId value) -> std::optional<TransportOrigin> {
        if (next_seed == seeds.end() || *next_seed != value) return {};
        ++next_seed;
        return TransportOrigin{kSeed, value};
      }, JoinTransport, read, phase_site, arena);
  if (body.instructions.size() > arena.Available()) throw std::bad_alloc{};
  std::vector<std::uint8_t> copies(body.instructions.size());
  arena.Retain(copies.capacity());
  for (const auto& route : routes) {
    MethodTiming::Poll();
    const TransportOrigin pending{kSeed, *write(route.definition)};
    const auto uses = read(route.consumer);
    if (!uses.empty()) {
      const auto use = std::ranges::find_if(uses, [&](const SsaRead& item) {
        const auto& slot = ssa.Values()[item.value.value].slot;
        const auto* reg = std::get_if<abc::RegisterId>(&slot);
        return reg && *reg == route.result;
      });
      if (use == uses.end() || origins[use->value.value] != pending)
        return RegisterTransportFailure{body.instructions[route.consumer].offset};
    }
    // The only instruction definitions that inherit a seed are normal
    // scalar copies. Phis merge all original edges, including catches.
    for (auto i = route.first; i < route.end; ++i) {
      MethodTiming::Poll();
      if (const auto value = write(i); value && origins[value->value] == pending)
        copies[i] = 1;
    }
  }
  return copies;
}

std::vector<std::optional<abc::CodeOffset>> ProveIteratorAcquisitions(
    const abc::MethodBody& body, const abc::FrameLayout& frame, const ExceptionFlow& flow,
    const ExceptionSsa& ssa, std::span<const RegisterTransportRead> reads, std::size_t bytes) {
  const auto phase_site = [&](InstructionId site, ExceptionPhase phase) -> std::optional<std::size_t> {
    if (site.value >= flow.nodes.size()) return {};
    const auto& node = flow.nodes[site.value];
    if (node.phase != phase || node.instruction.value >= flow.instructions.size()) return {};
    return node.instruction.value;
  };
  const auto read = [&](std::size_t i) {
    constexpr std::size_t phases_per_instruction = 2;
    return ssa.Reads({static_cast<std::uint32_t>(phases_per_instruction * i)});
  };
  RawEventArena arena({bytes});
  using enum TransportOrigin::Kind;
  const auto values = ssa.Values();
  const auto origins = CopyOrigins(body, frame.registers, ssa, TransportOrigin{kOther},
      [&](SsaValueId id) -> std::optional<TransportOrigin> {
        const auto* write = std::get_if<InstructionValue>(&values[id.value].origin);
        const auto site = write ? phase_site(write->instruction, ExceptionPhase::kCommit) : std::nullopt;
        if (site && std::holds_alternative<AcquireIterator>(flow.instructions[*site].operation))
          return TransportOrigin{kSeed, id};
        return {};
      }, JoinTransport, read, phase_site, arena);
  if (reads.size() > arena.Available() / sizeof(std::optional<abc::CodeOffset>)) throw std::bad_alloc{};
  std::vector<std::optional<abc::CodeOffset>> result(reads.size());
  for (std::size_t i = 0; i < reads.size(); ++i) {
    MethodTiming::Poll();
    const auto uses = ssa.Reads(reads[i].before);
    const auto use = std::ranges::find_if(uses, [&](const auto& item) {
      return FrameSlot(values[item.value.value].slot, frame.registers) == FrameSlot(reads[i].slot, frame.registers);
    });
    if (use == uses.end() || origins[use->value.value].kind != kSeed) continue;
    const auto seed = origins[use->value.value].seed;
    const auto definition = std::get<InstructionValue>(values[seed.value].origin).instruction;
    result[i] = flow.instructions[*phase_site(definition, ExceptionPhase::kCommit)].pc;
  }
  return result;
}

std::vector<GeneratorOrigin> ProveGeneratorOrigins(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const ExceptionFlow& flow, const ExceptionSsa& ssa, std::size_t creation, std::size_t bytes) {
  const auto phase_site = [&](InstructionId site, ExceptionPhase phase) -> std::optional<std::size_t> {
    if (site.value >= flow.nodes.size()) return {};
    const auto& node = flow.nodes[site.value];
    if (node.phase != phase || node.instruction.value >= flow.instructions.size()) return {};
    return node.instruction.value;
  };
  constexpr std::size_t kPhases = 2; // Original CaptureFlow Before/Commit pair.
  const auto read = [&](std::size_t i) { return ssa.Reads({static_cast<std::uint32_t>(kPhases * i)}); };
  RawEventArena arena({bytes});
  using enum GeneratorOriginKind;
  const auto values = ssa.Values();
  const auto origins = CopyOrigins(body, frame.registers, ssa, GeneratorOrigin{kUnknown},
      [&](SsaValueId id) -> std::optional<GeneratorOrigin> {
        const auto* write = std::get_if<InstructionValue>(&values[id.value].origin);
        const auto site = write ? phase_site(write->instruction, ExceptionPhase::kCommit) : std::nullopt;
        if (!site) return {};
        if (*site == creation) return GeneratorOrigin{kGenerator};
        const auto& at = flow.instructions[*site];
        if (LiftGeneratorResolution(body.instructions[*site].decoded, frame.registers))
          return GeneratorOrigin{kResolution, {static_cast<std::uint32_t>(*site)}};
        const auto* scalar = std::get_if<ScalarAssignment>(&at.operation);
        const auto* value = scalar && scalar->completion == CompletionEffect::kNormal
            ? std::get_if<ScalarValue>(&scalar->expression) : nullptr;
        const auto* special = value ? std::get_if<SpecialValue>(value) : nullptr;
        if (special && *special == SpecialValue::kUndefined) return GeneratorOrigin{kUndefined};
        if (special && *special == SpecialValue::kTrue) return GeneratorOrigin{kTrue};
        return {};
      }, [](GeneratorOrigin incoming, GeneratorOrigin known) {
        if (known.kind == kUnseen) return incoming;
        if (incoming.kind == kUnseen || incoming == known) return known;
        return GeneratorOrigin{kUnknown};
      }, read, phase_site, arena);
  if (origins.size() > arena.Available() / sizeof(GeneratorOrigin)) throw std::bad_alloc{};
  return {origins.begin(), origins.end()};
}

std::vector<std::optional<SsaValueId>> ProveRegisterValueTransport(
    const abc::MethodBody& body, const abc::FrameLayout& frame,
    const ExceptionFlow& flow, const ExceptionSsa& ssa, CompletionEdge entry,
    std::span<const ScalarSlot> carriers, std::size_t first, std::size_t end,
    std::span<const RegisterTransportRead> queries, std::size_t bytes) {
  RawEventArena arena({bytes});
  if (queries.size() > arena.Available() / sizeof(std::optional<SsaValueId>)) throw std::bad_alloc{};
  std::vector<std::optional<SsaValueId>> result(queries.size());
  arena.Retain(result.capacity() * sizeof(result.front()));
  if (first >= end || end > body.instructions.size() || entry.source.value >= flow.nodes.size())
    return result;
  const auto& source = flow.nodes[entry.source.value];
  if (entry.successor >= source.successor_count) return result;
  const auto begin = source.successors[entry.successor].target;
  const auto contains = [&](ExceptionNodeId id) {
    if (id.value >= flow.nodes.size()) return false;
    const auto i = flow.nodes[id.value].instruction.value;
    return i >= first && i < end;
  };
  if (!contains(begin) || queries.empty()) return result;

  // Filter phi inputs by reachability after crossing the selected physical
  // edge, including exception entries. The first arrival and a loop back
  // through the same edge have different provenance.
  auto* memory = arena.Resource();
  std::pmr::vector<std::uint8_t> reached(flow.nodes.size(), 0, memory);
  {
    std::pmr::vector<ExceptionNodeId> pending({begin}, memory);
    reached[begin.value] = 1;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      MethodTiming::Poll();
      const auto& from = flow.nodes[pending[i].value];
      for (const auto& arc : std::span(from.successors).first(from.successor_count)) {
        if (!contains(arc.target) || reached[arc.target.value]) continue;
        reached[arc.target.value] = 1;
        pending.push_back(arc.target);
      }
    }
  }
  std::pmr::vector<Slot> slots(memory);
  slots.reserve(carriers.size());
  for (const auto& slot : carriers) slots.push_back(FrameSlot(slot, frame.registers));
  std::ranges::sort(slots);
  const TransportOrigin pending{TransportOrigin::Kind::kSeed};
  const TransportOrigin ordinary{TransportOrigin::Kind::kOther};
  const auto values = ssa.Values();
  const auto at_entry = [&](SsaValueId value) {
    const auto slot = FrameSlot(values[value.value].slot, frame.registers);
    return std::ranges::binary_search(slots, slot) ? pending : ordinary;
  };
  const auto origins = CopyOrigins(body, frame.registers, ssa, ordinary,
      [&](SsaValueId id) -> std::optional<TransportOrigin> {
        const auto& origin = values[id.value].origin;
        const auto* def = std::get_if<InstructionValue>(&origin);
        const auto* phi = std::get_if<PhiValue>(&origin);
        if ((def && reached[def->instruction.value]) || (phi && reached[phi->block.value])) return {};
        // An SSA use of an outside version still reads that version's slot
        // on arrival. A copy after entry has its own SSA definition.
        return at_entry(id);
      }, JoinTransport,
      [&](std::size_t i) { return ssa.Reads({static_cast<std::uint32_t>(2 * i)}); },
      [&](InstructionId id, ExceptionPhase phase) -> std::optional<std::size_t> {
        const auto& node = flow.nodes[id.value];
        return node.phase == phase ? std::optional<std::size_t>{node.instruction.value} : std::nullopt;
      }, arena,
      [&](const PhiInput& input) -> CopyPhiInput<TransportOrigin> {
        const auto& phi = std::get<PhiValue>(values[input.phi.value].origin);
        const auto* edge = std::get_if<SsaEdge>(&input.edge);
        if (!reached[phi.block.value] || !edge) return {false, {}};
        const auto initial = edge->source.value == entry.source.value && edge->successor == entry.successor;
        return {reached[edge->source.value] != 0, initial ? std::optional{at_entry(input.phi)} : std::nullopt};
      });
  for (std::size_t i = 0; i < queries.size(); ++i) {
    MethodTiming::Poll();
    const auto& query = queries[i];
    if (!contains(query.before) || !reached[query.before.value] ||
        flow.nodes[query.before.value].phase != ExceptionPhase::kBefore) continue;
    for (const auto& use : ssa.Reads(query.before)) {
      if (FrameSlot(values[use.value.value].slot, frame.registers) == FrameSlot(query.slot, frame.registers) &&
          origins[use.value.value] == pending) {
        result[i] = use.value;
        break;
      }
    }
  }
  return result;
}
}  // namespace abcd::source
