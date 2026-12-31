// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "resume_transfer.h"
#include "abcd/abc/profile_capabilities.h"

#include <algorithm>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>

#include "abcd/abc/control_transfer.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/coroutine.h"
#include "abcd/analysis/exception_dispatch.h"
#include "abcd/ir/exception_routes.h"
#include "abcd/analysis/normal_flow.h"
#include "abcd/analysis/register_effect.h"
#include "capture_flow.h"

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
  ResumeAccumulator(const abc::MethodBody& body, std::uint64_t frame)
      : body_(body), frame_(frame) {}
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

 private:
  void Index() {
    indexed_ = true;
    auto built = BuildNormalFlow(body_);
    if (const auto* failure = std::get_if<FlowFailure>(&built)) {
      if (failure->kind == FlowError::kResourceLimit) throw std::bad_alloc{};
      return;
    }
    flow_ = std::get<NormalFlow>(std::move(built));
    const auto count = flow_.blocks.size();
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
  bool indexed_ = false;
  NormalFlow flow_;
  std::vector<AccumulatorUse> uses_;
};
struct Matched {
  AwaitRegion region;
  // Set when the THROW constant is read from a register. The caller must
  // prove that register holds exactly that integer on every normal path.
  std::optional<abc::RegisterId> throw_mode;
  bool reject_taken;
  bool negated_comparison;
};
std::optional<CoroutineTransfer> AwaitTransfer(const abc::DecodedInstruction& instruction,
                                               std::uint64_t frame_size) {
  if (instruction.opcode != abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8 &&
      instruction.opcode != abc::Opcode::kDEPRECATED_ASYNCFUNCTIONAWAITUNCAUGHT_PREF_V8_V8)
    return std::nullopt;
  const auto lifted = LiftCoroutineInstruction(instruction, frame_size);
  const auto* transfer = std::get_if<CoroutineTransfer>(&lifted);
  if (!transfer || transfer->kind != CoroutineTransferKind::kAwait) return std::nullopt;
  return *transfer;
}

std::optional<ResumeTransfer> ResumePrefix(std::span<const abc::BodyInstruction> sites,
    std::uint64_t frame_size, const CoroutineTransfer& wait) {
  if (sites.size() <= kSaveMode + 1 || !std::holds_alternative<Accumulator>(wait.value))
    return std::nullopt;
  const auto suspended = LiftCoroutineInstruction(sites[kSuspend].decoded, frame_size);
  const auto* suspend = std::get_if<CoroutineTransfer>(&suspended);
  if (!suspend || suspend->kind != CoroutineTransferKind::kSuspend ||
      !std::holds_alternative<Accumulator>(suspend->value))
    return std::nullopt;
  const auto* state = std::get_if<abc::RegisterId>(&wait.state);
  const auto* suspended_state = std::get_if<abc::RegisterId>(&suspend->state);
  const auto result = CopyRegister(sites[kSaveResult], frame_size, true);
  const auto mode = CopyRegister(sites[kSaveMode], frame_size, true);
  if (!state || !suspended_state || *state != *suspended_state ||
      !result || !mode || *result == *state || *mode == *state || *mode == *result ||
      CopyRegister(sites[kLoadState], frame_size, false) != *state ||
      CopyRegister(sites[kReloadState], frame_size, false) != *state ||
      !ReadsState(sites[kResume], frame_size, CoroutineReadKind::kResumeValue) ||
      !ReadsState(sites[kReadMode], frame_size, CoroutineReadKind::kResumeMode))
    return std::nullopt;
  return ResumeTransfer{sites[kAwait].offset, sites[kSuspend].offset,
                     sites[kResume].offset, sites[kSaveResult].offset,
                     sites[kReadMode].offset, sites[kSaveMode].offset,
                     sites[kSaveMode + 1].offset, *state, *result, *mode};
}

AwaitRegion ForDispatch(const ResumeTransfer& transfer) {
  return {transfer.await, transfer.suspend, transfer.resume, transfer.result_store, transfer.mode,
          transfer.mode_store, {}, {}, {}, transfer.state, transfer.result, transfer.resume_mode};
}

std::optional<Matched> MatchDispatch(std::span<const abc::BodyInstruction> sites,
                                     std::uint64_t frame_size, const CoroutineTransfer& wait) {
  auto prefix = ResumePrefix(sites, frame_size, wait);
  if (!prefix || sites.size() <= kBranch) return std::nullopt;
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
      (binary->op != BinaryOperator::kEqual && binary->op != BinaryOperator::kNotEqual) ||
      !std::holds_alternative<Accumulator>(binary->right))
    return std::nullopt;
  const auto* compared_mode = std::get_if<abc::RegisterId>(&binary->left);
  if (!compared_mode || *compared_mode != prefix->resume_mode) return std::nullopt;
  const auto condition = LiftBranchCondition(sites[kBranch].decoded);
  const auto* predicate = std::get_if<UnaryExpression>(&condition);
  if (!predicate || (predicate->op != UnaryOperator::kFalseOrZero &&
                     predicate->op != UnaryOperator::kTrueOrNonzeroNumber) ||
      !sites[kBranch].branch_target)
    return std::nullopt;
  auto region = ForDispatch(*prefix);
  region.branch = sites[kBranch].offset;
  // These branches are complementary on the comparison's Boolean result.
  const bool negated = binary->op == BinaryOperator::kNotEqual;
  const bool on_true = predicate->op == UnaryOperator::kTrueOrNonzeroNumber;
  return Matched{region, constant ? std::optional{*constant} : std::nullopt,
      negated != on_true, negated};
}

bool RejectsWith(std::span<const abc::BodyInstruction> sites,
                 std::uint64_t frame_size, abc::RegisterId result) {
  return sites.size() >= 2 && CopyRegister(sites.front(), frame_size, false) == result &&
      sites[1].decoded.opcode == abc::Opcode::kTHROW_PREF_NONE &&
      sites[1].decoded.operand_count == 0;
}

// Both paths use the original comparison. A stored value or an ordinary
// call result does not certify a THROW constant. Keep its computation,
// the branch, both successors and all module guards intact.
std::optional<AwaitRegion> ExplicitResume(std::span<const abc::BodyInstruction> sites,
    std::uint64_t frame_size, const CoroutineTransfer& wait) {
  const auto transfer = ResumePrefix(sites, frame_size, wait);
  if (!transfer || sites.size() < kStepCount ||
      AccumulatorAccess(sites[kThrowMode], frame_size) != AccumulatorUse::kOverwrite) return {};
  auto region = ForDispatch(*transfer);
  const auto stored = CopyRegister(sites[kThrowMode], frame_size, false);
  const auto load = sites[kThrowMode].decoded.opcode;
  if (!stored && ((load != abc::Opcode::kLDEXTERNALMODULEVAR_IMM8 &&
                   load != abc::Opcode::kWIDE_LDEXTERNALMODULEVAR_PREF_IMM16) ||
                  sites[kThrowMode + 1].decoded.opcode != abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16))
    return {};
  for (std::size_t i = kThrowMode; i + 4 < sites.size(); ++i) {
    const auto& site = sites[i];
    if (abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough) return {};
    const auto access = LiftRegisterEffect(site.decoded, frame_size);
    const auto* effect = std::get_if<RegisterEffect>(&access);
    if (!effect) return {};
    const auto* write = effect->write ? std::get_if<abc::RegisterId>(&*effect->write) : nullptr;
    if (write && (*write == region.result || *write == region.resume_mode)) return {};
    if (sites[i + 1].decoded.opcode != abc::Opcode::kJEQZ_IMM8) continue;
    if (stored ? i != kCompareMode :
        !std::holds_alternative<OrdinaryCall>(LiftOrdinaryCall(sites[i - 1].decoded, frame_size))) return {};
    const auto compare = LiftScalarInstruction(site.decoded, frame_size);
    const auto* equal = std::get_if<ScalarAssignment>(&compare);
    const auto* binary = equal ? std::get_if<BinaryExpression>(&equal->expression) : nullptr;
    const auto* mode = binary ? std::get_if<abc::RegisterId>(&binary->left) : nullptr;
    if (!mode || *mode != region.resume_mode || binary->op != BinaryOperator::kEqual ||
        !std::holds_alternative<Accumulator>(binary->right) ||
        sites[i + 1].branch_target != sites[i + 4].offset ||
        !RejectsWith(sites.subspan(i + 2), frame_size, region.result)) return {};
    region.branch = sites[i + 1].offset;
    region.reject = sites[i + 3].offset;
    region.continuation = sites[i + 4].offset;
    return region;
  }
  return {};
}
std::optional<Matched> Match(std::span<const abc::BodyInstruction> sites,
                             std::uint64_t frame_size, const CoroutineTransfer& wait) {
  if (sites.size() < kStepCount) return std::nullopt;
  auto matched = MatchDispatch(sites, frame_size, wait);
  if (!matched || matched->reject_taken || matched->negated_comparison ||
      sites[kBranch].branch_target != sites[kContinue].offset ||
      !RejectsWith(sites.subspan(kLoadRejected), frame_size, matched->region.result))
    return std::nullopt;
  auto& region = matched->region;
  region.reject = sites[kThrow].offset;
  region.continuation = sites[kContinue].offset;
  region.instructions.emplace();
  for (std::size_t i = 0; i < kStepCount; ++i)
    (*region.instructions)[i] = sites[i].offset;
  return matched;
}
// Optimized code may reuse a register already holding the THROW constant.
// Forward must-analysis over normal and resume edges (suspension preserves
// registers): a register is "one" only if every path last wrote it from the
// integer literal. Handler entries and unknown writers are top-free (zero).
// The accumulator shares a word with 63 register facts. Every enqueue
// after first discovery requires losing a bit, including on back edges.
struct ConstantObligation { std::size_t instruction; abc::RegisterId slot; };
bool ProveThrowModeRegisters(const abc::MethodBody& body, abc::ProfileId profile,
                             std::uint64_t frame_size,
                             std::span<const ConstantObligation> obligations, const NormalFlow* graph) {
  std::vector<abc::RegisterId> candidates;
  constexpr auto kNone = std::numeric_limits<std::uint8_t>::max();
  std::vector<std::uint8_t> required(body.instructions.size(), kNone);
  constexpr auto kSlotBits = std::numeric_limits<std::uint64_t>::digits - 1;
  for (const auto& obligation : obligations) {
    const auto at = std::ranges::find(candidates, obligation.slot);
    const auto index = static_cast<std::uint8_t>(at - candidates.begin());
    if (at == candidates.end()) {
      if (candidates.size() == kSlotBits) return false;
      candidates.push_back(obligation.slot);
    }
    required[obligation.instruction] = index;
  }
  const auto bit = [&](abc::RegisterId slot) -> std::uint64_t {
    const auto at = std::find(candidates.begin(), candidates.end(), slot);
    return at == candidates.end() ? 0 : std::uint64_t{1} << (at - candidates.begin());
  };
  constexpr std::uint64_t kAccumulator = std::uint64_t{1} << kSlotBits;
  std::optional<FlowResult> built;
  if (!graph) {
    built.emplace(BuildNormalFlow(body));
    graph = std::get_if<NormalFlow>(&*built);
  }
  if (!graph) return false;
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
    std::optional<SemanticInstruction> observed;
    if (!write) {
      // The method may be an async generator. A known private settlement or
      // state update does not clear unrelated saved frame registers.
      observed = ObserveCoroutine(site, frame_size);
      if (!observed) return std::uint64_t{0};
      write = &observed->effects.normal_registers;
    }
    if (!write->write) return state;
    return state & ~(std::holds_alternative<Accumulator>(*write->write)
        ? kAccumulator : bit(std::get<abc::RegisterId>(*write->write)));
  };
  const auto& blocks = graph->blocks;
  // All bits set is a reachable fact, so discovery cannot use a bit sentinel.
  enum class Visit : std::uint8_t { kUnseen, kQueued, kProcessed };
  std::vector<std::uint64_t> entry(blocks.size());
  std::vector<Visit> visit(blocks.size(), Visit::kUnseen);
  std::vector<std::uint32_t> work;
  const auto seed = [&](std::size_t block, std::uint64_t state) {
    if (visit[block] != Visit::kUnseen) {
      state &= entry[block];
      if (state == entry[block]) return;
    }
    entry[block] = state;
    if (visit[block] != Visit::kQueued) {
      visit[block] = Visit::kQueued;
      work.push_back(static_cast<std::uint32_t>(block));
    }
  };
  seed(0, 0);
  // A catch entry sees the registers of the instruction that raised; only
  // the accumulator receives the exception. Seed each handler with its actual
  // dispatch sources (the pinned first matching try), never an unknown state.
  const auto dispatched = BuildExceptionDispatch(body, profile);
  const auto* dispatch = std::get_if<ExceptionDispatch>(&dispatched);
  if (!dispatch) return false;
  const auto handler_block = [&](abc::CodeOffset pc) -> std::optional<BlockId> {
    const auto at = std::ranges::lower_bound(blocks, pc, {}, &FlowBlock::begin);
    if (at == blocks.end() || at->begin != pc) return std::nullopt;
    return BlockId{static_cast<std::uint32_t>(at - blocks.begin())};
  };
  // Dispatch identifies a handler for a protected PC. Only the shared
  // instruction effects can establish that the PC cannot reach that handler.
  // Retain a possible edge for raw instructions without a semantic lift.
  std::vector<std::optional<BlockId>> catch_targets;
  if (!dispatch->spans.empty()) {
    catch_targets.resize(body.instructions.size());
    ir::ExceptionRouteCursor<DispatchSpan> routes(dispatch->spans);
    const DispatchSpan* previous = nullptr;
    std::optional<BlockId> destination;
    for (std::size_t i = 0; i < body.instructions.size(); ++i) {
      const auto& site = body.instructions[i];
      const auto* route = routes.Find(site.offset);
      if (!route) continue;
      const auto lifted = LiftSemanticInstruction(site, profile, frame_size);
      if (const auto* semantic = std::get_if<SemanticInstruction>(&lifted);
          semantic && semantic->effects.exceptional == ExceptionalCompletion::kImpossible)
        continue;
      if (route != previous) {
        destination = handler_block(route->target.handler_pc);
        if (!destination) return false;
        previous = route;
      }
      catch_targets[i] = destination;
    }
  }
  while (!work.empty()) {
    const auto b = work.back();
    work.pop_back();
    visit[b] = Visit::kProcessed;
    auto state = entry[b];
    const auto& block = blocks[b];
    for (std::uint32_t i = 0; i < block.instruction_count; ++i) {
      const auto index = block.first_instruction + i;
      const auto check = required[index];
      if (check != kNone && !(state & (std::uint64_t{1} << check))) return false;
      if (!catch_targets.empty() && catch_targets[index])
        seed(catch_targets[index]->value, state & ~kAccumulator);
      state = transfer(state, body.instructions[index]);
    }
    for (std::uint8_t e = 0; e < block.successor_count; ++e)
      seed(block.successors[e].target.value, state);
  }
  // Check reachability separately because unreachable blocks never run.
  auto pending = obligations.begin();
  for (std::size_t index = 0; index < blocks.size(); ++index) {
    const auto& block = blocks[index];
    if (pending == obligations.end()) return true;
    const auto end = block.first_instruction + block.instruction_count;
    if (pending->instruction >= end) continue;
    if (visit[index] == Visit::kUnseen) return false;
    while (pending != obligations.end() && pending->instruction < end) ++pending;
  }
  return pending == obligations.end();
}
// Strict interior excludes the continuation, whose original load is retained.
template<class Region>
const Region* Interior(const std::vector<Region>& regions, std::uint64_t pc) {
  auto it = std::lower_bound(regions.begin(), regions.end(), pc,
      [](const Region& region, std::uint64_t value) {
        return region.await.value < value;
      });
  if (it == regions.begin()) return nullptr;
  --it;
  if constexpr (std::is_same_v<Region, ResumeTransfer>) return pc < it->next.value ? &*it : nullptr;
  else return pc < it->continuation.value ? &*it : nullptr;
}

template<class Region>
std::optional<AwaitRegionFailure> CheckBoundaries(
    const abc::MethodBody& body, const std::vector<Region>& regions) {
  for (const auto& site : body.instructions) {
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
  return {};
}

// The optimizer can thread either resume edge through unconditional jumps.
// Follow only transparent normal control. The load/rethrow is copied exactly
// once per edited dispatch, under its original exception handler. Remove an
// original path instruction only when all incoming uses were eliminated.
class RejectionPaths {
 public:
  explicit RejectionPaths(const abc::MethodBody& body)
      : body_(body), missing_(body.instructions.size()) {
    endings_.assign(missing_, missing_ + 1);
    pending_.reserve(missing_);
    selected_.resize(missing_);
  }


  std::size_t Index(abc::CodeOffset pc) const {
    const auto& code = body_.instructions;
    const auto at = std::lower_bound(code.begin(), code.end(), pc,
        [](const auto& site, auto target) { return site.offset < target; });
    return at != code.end() && at->offset == pc ? at - code.begin() : missing_;
  }

  std::size_t Resolve(std::size_t start) {
    auto at = start;
    const auto unseen = missing_ + 1;
    while (at != missing_ && endings_[at] == unseen) {
      const auto& site = body_.instructions[at];
      if (abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kJump) {
        endings_[at] = at;
        break;
      }
      pending_.push_back(at);
      endings_[at] = missing_;  // A cycle has no rejection endpoint.
      at = site.branch_target ? Index(*site.branch_target) : missing_;
    }
    const auto end = at == missing_ ? missing_ : endings_[at];
    for (const auto jump : pending_) endings_[jump] = end;
    pending_.clear();
    return end;
  }

  void Select(std::size_t start, std::size_t load) {
    for (auto at = start; at != load && !selected_[at];
         at = Index(*body_.instructions[at].branch_target))
      selected_[at] = 1;
    selected_[load] = selected_[load + 1] = 1;
  }

  std::vector<std::uint8_t> Removed(std::span<const AwaitBranchEdit> edits) {
    // Reuse the forwarding index as the incoming-edge count. Retained
    // instructions and handler entries pin original shared tails.
    std::fill(endings_.begin(), endings_.end(), 0);
    ++endings_.front();
    for (const auto& handler : body_.handlers)
      if (const auto i = Index(handler.offset); i != missing_) ++endings_[i];
    auto edit = edits.begin();
    for (std::size_t i = 0; i != missing_; ++i) {
      if (edit != edits.end() && edit->branch == i) {
        if (const auto normal = Index(edit->continuation); normal != missing_) ++endings_[normal];
        if (!edit->rejection_load) ++endings_[i + 1];
        ++edit;
      } else {
        Successors(i, [&](auto target) { ++endings_[target]; });
      }
    }
    for (std::size_t i = 0; i != missing_; ++i)
      if (selected_[i] && !endings_[i]) pending_.push_back(i);
    while (!pending_.empty()) {
      const auto i = pending_.back();
      pending_.pop_back();
      Successors(i, [&](auto target) {
        if (--endings_[target] == 0 && selected_[target]) pending_.push_back(target);
      });
    }
    for (std::size_t i = 0; i != missing_; ++i)
      selected_[i] = selected_[i] && !endings_[i];
    return std::move(selected_);
  }

 private:
  template <class Edge>
  void Successors(std::size_t i, const Edge& edge) const {
    const auto& site = body_.instructions[i];
    if (site.branch_target)
      if (const auto target = Index(*site.branch_target); target != missing_) edge(target);
    using Transfer = abc::ControlTransfer;
    const auto transfer = abc::GetControlTransfer(site.decoded.opcode);
    if (i + 1 < missing_ &&
        (transfer == Transfer::kBranch || transfer == Transfer::kFallthrough ||
         transfer == Transfer::kSuspend))
      edge(i + 1);
  }

  const abc::MethodBody& body_;
  std::size_t missing_;
  std::vector<std::size_t> endings_, pending_;
  std::vector<std::uint8_t> selected_;
};
}  // namespace

AwaitBranchLayout FindAwaitBranchLayout(const abc::MethodBody& body, abc::ProfileId profile,
                                       std::uint64_t frame_size) {
  AwaitBranchLayout layout;
  if (!abc::HasPinnedRuntimeSemantics(profile)) return layout;
  const auto sites = std::span(body.instructions);
  const auto add = [&](AwaitBranchEdit edit) {
    layout.edits.push_back(edit);
  };
  std::optional<RejectionPaths> paths;
  std::optional<ExceptionDispatch> dispatch;
  ResumeAccumulator accumulator(body, frame_size);
  const auto fulfilled_comparison = [&](abc::CodeOffset normal, bool negated) -> std::optional<bool> {
    const auto found = std::ranges::lower_bound(sites, normal, {}, &abc::BodyInstruction::offset);
    if (found == sites.end() || found->offset != normal) return {};
    const bool unused = accumulator.Unobserved(*found);
    // Equality with THROW is false on the fulfilled edge. A negated original
    // comparison produced true even when canonicalization replaces it with EQ.
    return unused ? std::nullopt : std::optional{negated};
  };
  for (std::size_t i = 0; sites.size() - i >= kStepCount; ++i) {
    const auto wait = AwaitTransfer(sites[i].decoded, frame_size);
    if (!wait) continue;
    const auto matched = MatchDispatch(sites.subspan(i), frame_size, *wait);
    if (!matched) continue;
    const auto branch = i + kBranch;
    const auto fallthrough = i + kLoadRejected;
    const auto taken = *sites[branch].branch_target;
    const auto normal = matched->reject_taken ? sites[fallthrough].offset : taken;
    const auto compare = matched->negated_comparison ? std::optional{i + kCompareMode} : std::nullopt;
    if (!matched->reject_taken && RejectsWith(sites.subspan(fallthrough), frame_size, matched->region.result)) {
      const auto end = sites[i + kContinue].offset;
      const bool needs_bridge = normal < sites[i].offset || normal > end;
      const auto observed = normal == end || needs_bridge
          ? fulfilled_comparison(normal, matched->negated_comparison) : std::nullopt;
      if (compare || needs_bridge || observed)
        add({branch, needs_bridge || observed ? std::optional{i + kThrow} : std::nullopt,
            i + kThrow, {}, normal, compare, observed});
      i += kContinue - 1;
      continue;
    }
    if (!matched->reject_taken &&
        abc::GetControlTransfer(sites[fallthrough].decoded.opcode) != abc::ControlTransfer::kJump)
      continue;
    if (!paths) {
      paths.emplace(body);
    }
    const auto reject_entry = matched->reject_taken ? paths->Index(taken) : fallthrough;
    const auto load = paths->Resolve(reject_entry);
    if (load == sites.size() ||
        !RejectsWith(sites.subspan(load), frame_size, matched->region.result))
      continue;
    if (!dispatch) {
      auto selected = BuildExceptionDispatch(body, profile);
      if (const auto* failure = std::get_if<DispatchFailure>(&selected)) {
        if (failure->kind == DispatchError::kResourceLimit) throw std::bad_alloc{};
        return {};
      }
      dispatch.emplace(std::get<ExceptionDispatch>(std::move(selected)));
    }
    const auto catch_target = dispatch->Find(sites[i].offset);
    if (catch_target != dispatch->Find(sites[branch].offset) ||
        catch_target != dispatch->Find(sites[load + 1].offset))
      continue;
    add({branch, branch, load + 1, load, normal, compare,
        fulfilled_comparison(normal, matched->negated_comparison)});
    paths->Select(reject_entry, load);
    i = branch;
  }
  if (paths && std::ranges::any_of(layout.edits, [](const auto& edit) { return edit.rejection_load.has_value(); }))
    layout.removed = paths->Removed(layout.edits);
  return layout;
}

AwaitRegions FindAwaitRegions(const abc::MethodBody& body, abc::ProfileId profile,
                             std::uint64_t frame_size) {
  return FindAwaitRegions(body, profile, frame_size, std::nullopt);
}
ResumeTransfers FindResumeTransfers(const abc::MethodBody& body, abc::ProfileId profile,
                                    std::uint64_t frame_size) {
  if (!abc::HasPinnedRuntimeSemantics(profile))
    return AwaitRegionFailure{AwaitRegionError::kUnsupportedProfile, {}};
  try {
    std::vector<ResumeTransfer> result;
    const auto sites = std::span(body.instructions);
    for (std::size_t i = 0; i < sites.size(); ++i) {
      const auto op = sites[i].decoded.opcode;
      if (op != abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8 &&
          op != abc::Opcode::kDEPRECATED_ASYNCFUNCTIONAWAITUNCAUGHT_PREF_V8_V8) continue;
      const auto wait = AwaitTransfer(sites[i].decoded, frame_size);
      const auto prefix = wait ? ResumePrefix(sites.subspan(i), frame_size, *wait) : std::nullopt;
      if (!prefix) return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, sites[i].offset};
      result.push_back(*prefix);
      i += kSaveMode;
    }
    if (!result.empty())
      if (const auto failure = CheckBoundaries(body, result)) return *failure;
    return result;
  } catch (const std::bad_alloc&) {
    return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
  }
}
static AwaitRegions FindRegions(const abc::MethodBody& body, abc::ProfileId profile,
                             std::uint64_t frame_size,
                             std::optional<abc::CodeOffset> terminal_settlement,
                             std::span<const std::uint8_t> delegated, bool explicit_resume) {
  if (!abc::HasPinnedRuntimeSemantics(profile))
    return AwaitRegionFailure{AwaitRegionError::kUnsupportedProfile, {}};
  try {
    const auto sites = std::span(body.instructions);
    if (!delegated.empty() && delegated.size() != sites.size())
      return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, {}};
    std::vector<AwaitRegion> regions;
    std::vector<ConstantObligation> obligations;
    std::optional<abc::CodeOffset> first_obligation;
    ResumeAccumulator accumulator(body, frame_size);
    for (std::size_t i = 0; i < sites.size(); ++i) {
      if (!delegated.empty() && delegated[i]) continue;
      if (sites[i].offset == terminal_settlement) continue;
      const auto wait = AwaitTransfer(sites[i].decoded, frame_size);
      if (!wait) continue;
      if (explicit_resume) {
        const auto region = ExplicitResume(sites.subspan(i), frame_size, *wait);
        if (!region) return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, sites[i].offset};
        regions.push_back(*region);
        i += kSaveMode;
        continue;
      }
      const auto matched = Match(sites.subspan(i), frame_size, *wait);
      if (!matched || !accumulator.Unobserved(sites[i + kContinue]))
        return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, sites[i].offset};
      regions.push_back(matched->region);
      if (matched->throw_mode) {
        obligations.push_back({i + kThrowMode, *matched->throw_mode});
        if (!first_obligation) first_obligation = sites[i].offset;
      }
      i += kContinue - 1;
    }
    if (regions.empty()) return regions;
    if (first_obligation &&
        !ProveThrowModeRegisters(body, profile, frame_size, obligations, accumulator.Graph()))
      return AwaitRegionFailure{AwaitRegionError::kUnsupportedShape, *first_obligation};
    if (const auto failure = CheckBoundaries(body, regions)) return *failure;
    return regions;
  } catch (const std::bad_alloc&) {
    return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return AwaitRegionFailure{AwaitRegionError::kResourceLimit, {}};
  }
}
AwaitRegions FindAwaitRegions(const abc::MethodBody& body, abc::ProfileId profile,
                             std::uint64_t frame_size,
                             std::optional<abc::CodeOffset> terminal_settlement,
                             std::span<const std::uint8_t> delegated) {
  return FindRegions(body, profile, frame_size, terminal_settlement, delegated, false);
}
AwaitRegions FindExplicitResumes(const abc::MethodBody& body, abc::ProfileId profile, std::uint64_t frame_size) {
  return FindRegions(body, profile, frame_size, {}, {}, true);
}
}  // namespace abcd::analysis
