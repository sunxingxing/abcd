#include "abcd/analysis/await_region.h"
#include "abcd/abc/profile_capabilities.h"

#include <algorithm>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>

#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/normal_flow.h"
#include "abcd/analysis/register_effect.h"

namespace abcd::analysis {
namespace {
// Pinned js_generator_object.h GeneratorResumeMode::THROW. Never infer this
// value from application literals; it is an explicit runtime ABI constant.
constexpr auto kThrowResumeMode =
    static_cast<std::int32_t>(CoroutineResumeMode::kThrow);
enum AwaitStep : std::size_t {
  kAwait, kSuspend, kLoadState, kResume, kSaveResult, kReloadState,
  kReadMode, kSaveMode, kThrowMode, kCompareMode, kBranch,
  kLoadRejected, kThrow, kContinue, kStepCount
};
static_assert(kStepCount == kAwaitProtocolInstructions);

std::optional<abc::RegisterId> CopyRegister(
    const abc::BodyInstruction& site, std::uint64_t frame_size, bool store) {
  const auto lifted = LiftScalarInstruction(site.decoded, frame_size);
  const auto* assignment = std::get_if<ScalarAssignment>(&lifted);
  if (!assignment) return std::nullopt;
  const auto* value = std::get_if<ScalarValue>(&assignment->expression);
  if (!value) return std::nullopt;
  if (store && std::holds_alternative<Accumulator>(*value)) {
    if (const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination))
      return *reg;
  }
  if (!store &&
      std::holds_alternative<Accumulator>(assignment->destination)) {
    if (const auto* reg = std::get_if<abc::RegisterId>(value)) return *reg;
  }
  return std::nullopt;
}
bool ReadsState(const abc::BodyInstruction& site, std::uint64_t frame_size,
                CoroutineReadKind kind) {
  const auto lifted = LiftCoroutineInstruction(site.decoded, frame_size);
  const auto* read = std::get_if<CoroutineRead>(&lifted);
  return read && read->kind == kind &&
         std::holds_alternative<Accumulator>(read->state);
}
enum class AccumulatorUse : std::uint8_t { kTransparent, kRead, kOverwrite };
AccumulatorUse AccumulatorAccess(const abc::BodyInstruction& site, std::uint64_t frame_size) {
  const auto lifted = LiftRegisterEffect(site.decoded, frame_size);
  const auto* effect = std::get_if<RegisterEffect>(&lifted);
  if (!effect) return AccumulatorUse::kRead;
  for (std::uint8_t i = 0; i < effect->read_count; ++i)
    if (std::holds_alternative<Accumulator>(effect->reads[i])) return AccumulatorUse::kRead;
  // A suspend's accumulator result goes to the caller. The saved frame
  // carries its original accumulator on the resume edge.
  if (abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kSuspend)
    return AccumulatorUse::kTransparent;
  return effect->write && std::holds_alternative<Accumulator>(*effect->write)
      ? AccumulatorUse::kOverwrite : AccumulatorUse::kTransparent;
}

// Folding removes the mode comparison. Its accumulator value must have no
// use before an overwrite, including through jumps, joins and backedges.
// Catch defines a fresh accumulator. Unknown effects conservatively read it.
// Build the shared backwards index only when an entry is transparent.
class ResumeAccumulator {
 public:
  ResumeAccumulator(const abc::MethodBody& body, std::uint64_t frame, std::size_t bytes)
      : body_(body), frame_(frame), bytes_(bytes) {}
  bool Unobserved(const abc::BodyInstruction& entry) {
    const auto access = AccumulatorAccess(entry, frame_);
    if (access != AccumulatorUse::kTransparent)
      return access == AccumulatorUse::kOverwrite;
    if (!indexed_) Index();
    const auto& blocks = flow_.blocks;
    const auto block = std::lower_bound(blocks.begin(), blocks.end(), entry.offset,
        [](const auto& item, auto pc) { return item.begin < pc; });
    return block != blocks.end() && block->begin == entry.offset &&
        uses_[block - blocks.begin()] != AccumulatorUse::kRead;
  }
  const NormalFlow* Graph() const { return flow_.blocks.empty() ? nullptr : &flow_; }
  std::size_t RetainedBytes() const {
    return flow_.blocks.capacity() * sizeof(FlowBlock) +
        uses_.capacity() * sizeof(AccumulatorUse);
  }

 private:
  void Index() {
    indexed_ = true;
    auto built = BuildNormalFlow(body_, {bytes_});
    if (const auto* failure = std::get_if<FlowFailure>(&built)) {
      if (failure->kind == FlowError::kResourceLimit) throw std::bad_alloc{};
      return;
    }
    flow_ = std::get<NormalFlow>(std::move(built));
    const auto count = flow_.blocks.size();
    const auto retained = flow_.blocks.capacity() * sizeof(FlowBlock);
    constexpr auto kBlockBytes = sizeof(AccumulatorUse) + 2 * sizeof(std::size_t) +
        (kMaxNormalSuccessors + 1) * sizeof(BlockId);
    if (retained > bytes_ || bytes_ - retained < sizeof(std::size_t) ||
        count > (bytes_ - retained - sizeof(std::size_t)) / kBlockBytes)
      throw std::bad_alloc{};
    uses_.resize(count);
    std::vector<std::size_t> starts(count + 1);
    std::vector<BlockId> pending;
    pending.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto& block = flow_.blocks[i];
      for (const auto& site : std::span(body_.instructions).subspan(
               block.first_instruction, block.instruction_count)) {
        uses_[i] = AccumulatorAccess(site, frame_);
        if (uses_[i] != AccumulatorUse::kTransparent) break;
      }
      if (uses_[i] == AccumulatorUse::kRead) pending.push_back({i});
      if (uses_[i] != AccumulatorUse::kTransparent) continue;
      for (std::size_t e = 0; e < block.successor_count; ++e)
        ++starts[block.successors[e].target.value + 1];
    }
    for (std::size_t i = 1; i < starts.size(); ++i) starts[i] += starts[i - 1];
    auto cursor = starts;
    std::vector<BlockId> predecessors(starts.back());
    if (uses_.capacity() > count || pending.capacity() > count ||
        starts.capacity() > count + 1 || cursor.capacity() > count + 1 ||
        predecessors.capacity() > starts.back())
      throw std::bad_alloc{};
    for (std::uint32_t i = 0; i < count; ++i) {
      if (uses_[i] != AccumulatorUse::kTransparent) continue;
      const auto& block = flow_.blocks[i];
      for (std::size_t e = 0; e < block.successor_count; ++e)
        predecessors[cursor[block.successors[e].target.value]++] = {i};
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto block = pending[i].value;
      for (auto at = starts[block]; at < starts[block + 1]; ++at) {
        const auto parent = predecessors[at];
        if (uses_[parent.value] == AccumulatorUse::kRead) continue;
        uses_[parent.value] = AccumulatorUse::kRead;
        pending.push_back(parent);
      }
    }
  }
  const abc::MethodBody& body_;
  std::uint64_t frame_;
  std::size_t bytes_;
  bool indexed_ = false;
  NormalFlow flow_;
  std::vector<AccumulatorUse> uses_;
};
struct Matched {
  AwaitRegion region;
  // Set when the THROW constant is read from a register. The caller must
  // prove that register holds exactly that integer on every normal path.
  std::optional<abc::RegisterId> throw_mode;
};
// An external continuation is a branch outside the matched protocol range.
// Its layout direction does not imply loop or branch semantics.
std::optional<Matched> Match(std::span<const abc::BodyInstruction> sites,
                             std::uint64_t frame_size, bool far = false) {
  if (sites.size() < kStepCount) return std::nullopt;
  const auto awaited = LiftCoroutineInstruction(sites[kAwait].decoded, frame_size);
  const auto suspended = LiftCoroutineInstruction(sites[kSuspend].decoded, frame_size);
  const auto* wait = std::get_if<CoroutineTransfer>(&awaited);
  const auto* suspend = std::get_if<CoroutineTransfer>(&suspended);
  if (!wait || !suspend || wait->kind != CoroutineTransferKind::kAwait ||
      suspend->kind != CoroutineTransferKind::kSuspend ||
      !std::holds_alternative<Accumulator>(wait->value) ||
      !std::holds_alternative<Accumulator>(suspend->value))
    return std::nullopt;
  const auto* state = std::get_if<abc::RegisterId>(&wait->state);
  const auto* suspended_state = std::get_if<abc::RegisterId>(&suspend->state);
  const auto result = CopyRegister(sites[kSaveResult], frame_size, true);
  const auto mode = CopyRegister(sites[kSaveMode], frame_size, true);
  if (!state || !suspended_state || *state != *suspended_state ||
      !result || !mode || *result == *state || *mode == *state || *mode == *result ||
      CopyRegister(sites[kLoadState], frame_size, false) != *state ||
      CopyRegister(sites[kReloadState], frame_size, false) != *state ||
      CopyRegister(sites[kLoadRejected], frame_size, false) != *result ||
      !ReadsState(sites[kResume], frame_size, CoroutineReadKind::kResumeValue) ||
      !ReadsState(sites[kReadMode], frame_size, CoroutineReadKind::kResumeMode))
    return std::nullopt;
  const auto literal = LiftScalarInstruction(sites[kThrowMode].decoded, frame_size);
  const auto compare = LiftScalarInstruction(sites[kCompareMode].decoded, frame_size);
  const auto* load = std::get_if<ScalarAssignment>(&literal);
  const auto* equal = std::get_if<ScalarAssignment>(&compare);
  if (!load || !equal ||
      !std::holds_alternative<Accumulator>(load->destination) ||
      !std::holds_alternative<Accumulator>(equal->destination))
    return std::nullopt;
  const auto* value = std::get_if<ScalarValue>(&load->expression);
  const auto* integer = value ? std::get_if<IntegerLiteral>(value) : nullptr;
  const auto* constant = value ? std::get_if<abc::RegisterId>(value) : nullptr;
  const auto* binary = std::get_if<BinaryExpression>(&equal->expression);
  if ((!constant && (!integer || integer->value != kThrowResumeMode)) || !binary ||
      binary->op != BinaryOperator::kEqual ||
      !std::holds_alternative<Accumulator>(binary->right))
    return std::nullopt;
  const auto* compared_mode = std::get_if<abc::RegisterId>(&binary->left);
  if (!compared_mode || *compared_mode != *mode) return std::nullopt;
  const auto condition = LiftBranchCondition(sites[kBranch].decoded);
  const auto* predicate = std::get_if<UnaryExpression>(&condition);
  const auto& target = sites[kBranch].branch_target;
  if (!predicate || predicate->op != UnaryOperator::kFalseOrZero || !target ||
      (far ? (*target >= sites[kAwait].offset && *target <= sites[kContinue].offset)
           : *target != sites[kContinue].offset) ||
      sites[kThrow].decoded.opcode != abc::Opcode::kTHROW_PREF_NONE ||
      sites[kThrow].decoded.operand_count != 0)
    return std::nullopt;
  AwaitRegion region{sites[kAwait].offset, sites[kSuspend].offset,
                     sites[kResume].offset, sites[kSaveResult].offset,
                     sites[kReadMode].offset, sites[kSaveMode].offset,
                     sites[kBranch].offset, sites[kThrow].offset,
                     sites[kContinue].offset, *state, *result, *mode};
  region.instructions.emplace();
  for (std::size_t i = 0; i < kStepCount; ++i)
    (*region.instructions)[i] = sites[i].offset;
  return Matched{region, constant ? std::optional{*constant} : std::nullopt};
}
// Optimized code may reuse a register already holding the THROW constant.
// Forward must-analysis over normal and resume edges (suspension preserves
// registers): a register is "one" only if every path last wrote it from the
// integer literal. Handler entries and unknown writers are top-free (zero).
// Tracks at most 64 candidate registers; each block state only loses bits,
// so every block is re-queued at most 65 times.
struct ConstantObligation { std::size_t instruction; abc::RegisterId slot; };
bool ProveThrowModeRegisters(const abc::MethodBody& body, abc::ProfileId profile,
                             std::uint64_t frame_size,
                             std::span<const ConstantObligation> obligations,
                             std::size_t bytes, const NormalFlow* graph) {
  std::vector<abc::RegisterId> candidates;
  for (const auto& obligation : obligations)
    if (std::find(candidates.begin(), candidates.end(), obligation.slot) == candidates.end())
      candidates.push_back(obligation.slot);
  if (candidates.size() > 63) return false;
  const auto bit = [&](abc::RegisterId slot) -> std::uint64_t {
    const auto at = std::find(candidates.begin(), candidates.end(), slot);
    return at == candidates.end() ? 0 : std::uint64_t{1} << (at - candidates.begin());
  };
  constexpr std::uint64_t kAccumulator = std::uint64_t{1} << 63;
  std::optional<FlowResult> built;
  if (!graph) {
    built.emplace(BuildNormalFlow(body, {bytes}));
    graph = std::get_if<NormalFlow>(&*built);
  }
  if (!graph || graph->blocks.size() > bytes / (2 * sizeof(std::uint64_t))) return false;
  const auto transfer = [&](std::uint64_t state, const abc::BodyInstruction& site) {
    const auto lifted = LiftScalarInstruction(site.decoded, frame_size);
    if (const auto* assignment = std::get_if<ScalarAssignment>(&lifted)) {
      const auto* value = std::get_if<ScalarValue>(&assignment->expression);
      std::uint64_t one = 0;
      if (value) {
        if (const auto* integer = std::get_if<IntegerLiteral>(value))
          one = integer->value == kThrowResumeMode;
        else if (std::holds_alternative<Accumulator>(*value))
          one = (state & kAccumulator) != 0;
        else if (const auto* slot = std::get_if<abc::RegisterId>(value))
          one = (state & bit(*slot)) != 0;
      }
      const auto target = std::holds_alternative<Accumulator>(assignment->destination)
          ? kAccumulator : bit(std::get<abc::RegisterId>(assignment->destination));
      return one ? state | target : state & ~target;
    }
    const auto effect = LiftRegisterEffect(site.decoded, frame_size);
    const auto* write = std::get_if<RegisterEffect>(&effect);
    if (!write) return std::uint64_t{0};
    if (!write->write) return state;
    return state & ~(std::holds_alternative<Accumulator>(*write->write)
        ? kAccumulator : bit(std::get<abc::RegisterId>(*write->write)));
  };
  const auto& blocks = graph->blocks;
  constexpr std::uint64_t kTop = ~std::uint64_t{0};
  std::vector<std::uint64_t> entry(blocks.size(), kTop);
  std::vector<std::uint8_t> queued(blocks.size(), 0);
  std::vector<std::uint32_t> work;
  const auto seed = [&](std::size_t block, std::uint64_t state) {
    const auto merged = entry[block] & state;
    if (merged == entry[block] && entry[block] != kTop) return;
    entry[block] = merged;
    if (!queued[block]) { queued[block] = 1; work.push_back(static_cast<std::uint32_t>(block)); }
  };
  seed(0, 0);
  // A catch entry sees the registers of the instruction that raised; only
  // the accumulator receives the exception. Seed each handler with its actual
  // dispatch sources (the pinned first matching try), never an unknown state.
  const auto dispatched = BuildExceptionDispatch(body, profile, {bytes});
  const auto* dispatch = std::get_if<ExceptionDispatch>(&dispatched);
  if (!dispatch) return false;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> starts;  // block begin pc, block
  starts.reserve(blocks.size());
  for (std::size_t b = 0; b < blocks.size(); ++b)
    starts.emplace_back(blocks[b].begin.value, static_cast<std::uint32_t>(b));
  std::sort(starts.begin(), starts.end());
  const auto handler_block = [&](abc::CodeOffset pc) -> std::optional<std::uint32_t> {
    const auto at = std::lower_bound(starts.begin(), starts.end(), std::pair{pc.value, 0U});
    if (at == starts.end() || at->first != pc.value) return std::nullopt;
    return at->second;
  };
  std::uint64_t visits = 0;
  while (!work.empty()) {
    const auto b = work.back(); work.pop_back(); queued[b] = 0;
    if (++visits > 65 * blocks.size() + 1) return false;
    auto state = entry[b];
    const auto& block = blocks[b];
    for (std::uint32_t i = 0; i < block.instruction_count; ++i) {
      const auto& site = body.instructions[block.first_instruction + i];
      if (const auto target = dispatch->Find(site.offset)) {
        const auto handler = handler_block(target->handler_pc);
        if (!handler) return false;
        seed(*handler, state & ~kAccumulator);
      }
      state = transfer(state, site);
    }
    for (std::uint8_t e = 0; e < block.successor_count; ++e)
      seed(block.successors[e].target.value, state);
  }
  for (const auto& obligation : obligations) {
    const auto at = std::find_if(blocks.begin(), blocks.end(), [&](const FlowBlock& block) {
      return obligation.instruction >= block.first_instruction &&
             obligation.instruction < block.first_instruction + block.instruction_count;
    });
    if (at == blocks.end() || entry[at - blocks.begin()] == kTop) return false;
    auto state = entry[at - blocks.begin()];
    for (auto i = at->first_instruction; i < obligation.instruction; ++i)
      state = transfer(state, body.instructions[i]);
    if (!(state & bit(obligation.slot))) return false;
  }
  return true;
}
// Strict interior excludes the continuation, whose original load is retained.
const AwaitRegion* Interior(const std::vector<AwaitRegion>& regions,
                            std::uint64_t pc) {
  auto it = std::lower_bound(regions.begin(), regions.end(), pc,
      [](const AwaitRegion& region, std::uint64_t value) {
        return region.await.value < value;
      });
  if (it == regions.begin()) return nullptr;
  --it;
  return pc < it->continuation.value ? &*it : nullptr;
}
}  // namespace

std::vector<FarAwaitBranch> FindFarAwaitBranches(const abc::MethodBody& body,
    std::uint64_t frame_size) {
  std::vector<FarAwaitBranch> found;
  const auto sites = std::span(body.instructions);
  for (std::size_t i = 0; i < sites.size(); ++i) {
    const auto lifted = LiftCoroutineInstruction(sites[i].decoded, frame_size);
    const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
    if (!transfer || transfer->kind != CoroutineTransferKind::kAwait) continue;
    if (Match(sites.subspan(i), frame_size)) { i += kContinue - 1; continue; }
    if (!Match(sites.subspan(i), frame_size, true)) continue;
    const auto target = *sites[i + kBranch].branch_target;
    const auto join = std::lower_bound(sites.begin(), sites.end(), target,
        [](const auto& site, abc::CodeOffset pc) { return site.offset < pc; });
    if (join == sites.end() || join->offset != target) continue;
    found.push_back({i + kBranch, i + kThrow});
    i += kContinue - 1;
  }
  return found;
}

AwaitRegions FindAwaitRegions(const abc::MethodBody& body, abc::ProfileId profile,
                             std::uint64_t frame_size, std::size_t bytes) {
  if (!abc::HasPinnedRuntimeSemantics(profile))
    return AwaitRegionFailure{AwaitRegionError::kUnsupportedProfile, {}};
  try {
    const auto sites = std::span(body.instructions);
    std::size_t count = 0;
    for (const auto& site : sites) {
      const auto lifted = LiftCoroutineInstruction(site.decoded, frame_size);
      if (const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
          transfer && transfer->kind == CoroutineTransferKind::kAwait)
        ++count;
    }
    if (count > bytes / sizeof(AwaitRegion))
      return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
    std::vector<AwaitRegion> regions;
    std::vector<ConstantObligation> obligations;
    std::vector<abc::CodeOffset> obligation_awaits;
    regions.reserve(count);
    if (regions.capacity() > bytes / sizeof(AwaitRegion))
      return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
    bytes -= regions.capacity() * sizeof(AwaitRegion);
    ResumeAccumulator accumulator(body, frame_size, bytes);
    for (std::size_t i = 0; i < sites.size(); ++i) {
      const auto lifted = LiftCoroutineInstruction(sites[i].decoded, frame_size);
      const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
      if (!transfer || transfer->kind != CoroutineTransferKind::kAwait) continue;
      const auto matched = Match(sites.subspan(i), frame_size);
      if (!matched || !accumulator.Unobserved(sites[i + kContinue]))
        return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, sites[i].offset};
      regions.push_back(matched->region);
      if (matched->throw_mode) {
        obligations.push_back({i + kThrowMode, *matched->throw_mode});
        obligation_awaits.push_back(sites[i].offset);
      }
      i += kContinue - 1;
    }
    if (!obligations.empty() &&
        !ProveThrowModeRegisters(body, profile, frame_size, obligations,
                                bytes - accumulator.RetainedBytes(), accumulator.Graph()))
      return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, obligation_awaits.front()};
    for (const auto& site : sites) {
      if (site.branch_target && Interior(regions, site.branch_target->value))
        return AwaitRegionFailure{AwaitRegionError::kInteriorEntry, site.offset};
    }
    for (const auto& region : body.tries) {
      if (Interior(regions, region.offset.value) ||
          Interior(regions, std::uint64_t(region.offset.value) + region.length))
        return AwaitRegionFailure{AwaitRegionError::kExceptionBoundary, region.offset};
    }
    for (const auto& handler : body.handlers) {
      if (Interior(regions, handler.offset.value) ||
          Interior(regions, std::uint64_t(handler.offset.value) + handler.length))
        return AwaitRegionFailure{AwaitRegionError::kExceptionBoundary, handler.offset};
    }
    return regions;
  } catch (const std::bad_alloc&) {
    return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
  }
}
}  // namespace abcd::analysis
