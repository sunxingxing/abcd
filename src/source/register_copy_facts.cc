#include "register_copy_facts.h"

#include <algorithm>
#include <numeric>
#include <tuple>

#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/normal_flow.h"
#include "abcd/analysis/register_effect.h"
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
std::optional<Copy> RegisterCopy(const abc::BodyInstruction& site, std::uint32_t registers) {
  const auto lifted = LiftScalarInstruction(site.decoded, registers);
  const auto* assignment = std::get_if<ScalarAssignment>(&lifted);
  if (!assignment || assignment->completion != CompletionEffect::kNormal) return {};
  const auto* source = std::get_if<ScalarValue>(&assignment->expression);
  if (!source) return {};
  if (const auto* reg = std::get_if<abc::RegisterId>(source))
    return Copy{FrameSlot(assignment->destination, registers), reg->value};
  if (std::holds_alternative<Accumulator>(*source))
    return Copy{FrameSlot(assignment->destination, registers), registers};
  return {};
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
    else if (transfer.write != kUntracked)
      row_[transfer.write] = transfer.copy == kUntracked ? slots_ + i : row_[transfer.copy];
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
}  // namespace

std::vector<std::uint8_t> ProveRedundantRegisterCopies(
    const abc::MethodBody& body, abc::ProfileId profile, std::uint32_t registers,
    std::span<const std::uint8_t> selected, std::size_t bytes) {
  const auto size = body.instructions.size();
  if (size != selected.size() || size >= UINT32_MAX || size > bytes / (2 * sizeof(Slot))) return {};
  Storage storage(bytes);
  std::vector<Slot> slots;
  if (!storage.Reserve(slots, 2 * size)) return {};
  for (const auto& site : body.instructions) {
    MethodTiming::Poll();
    if (const auto copy = RegisterCopy(site, registers)) {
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
  const auto normal = BuildNormalFlow(body, {storage.Remaining()});
  const auto* flow = std::get_if<NormalFlow>(&normal);
  if (!flow || !storage.Admit(flow->blocks.capacity(), sizeof(FlowBlock))) return {};
  const auto dispatched = BuildExceptionDispatch(body, profile, {storage.Remaining()});
  const auto* dispatch = std::get_if<ExceptionDispatch>(&dispatched);
  if (!dispatch || !storage.Admit(dispatch->spans.capacity(), sizeof(DispatchSpan))) return {};
  std::vector<Transfer> transfers;
  std::vector<std::uint8_t> redundant;
  if (!storage.Reserve(transfers, size) || !storage.Reserve(redundant, size)) return {};
  for (const auto& site : body.instructions) {
    MethodTiming::Poll();
    Transfer transfer;
    if (const auto copy = RegisterCopy(site, registers)) {
      transfer.write = dense(copy->destination);
      transfer.copy = dense(copy->source);
    } else {
      const auto lifted = LiftRegisterEffect(site.decoded, registers);
      const auto* effect = std::get_if<RegisterEffect>(&lifted);
      transfer.unknown = !effect;
      if (effect && effect->write) transfer.write = dense(FrameSlot(*effect->write, registers));
      if (const auto target = dispatch->Find(site.offset)) {
        const auto meaning = LiftSemanticInstruction(site, profile, registers);
        const auto* semantic = std::get_if<SemanticInstruction>(&meaning);
        if (!semantic || semantic->effects.exceptional != ExceptionalCompletion::kImpossible) {
          const auto block = std::ranges::lower_bound(flow->blocks, target->handler_pc, {}, &FlowBlock::begin);
          if (block == flow->blocks.end() || block->begin != target->handler_pc) return {};
          transfer.handler = BlockId{static_cast<std::uint32_t>(block - flow->blocks.begin())};
        }
      }
    }
    transfers.push_back(transfer);
  }
  redundant.resize(size);
  RegisterCopies copies(static_cast<std::uint32_t>(slots.size()), *flow, transfers, dense(registers), storage);
  if (!copies.Prove(selected, redundant)) return {};
  return redundant;
}
}  // namespace abcd::source
