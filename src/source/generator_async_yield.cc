// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generator_async_yield.h"

#include <algorithm>
#include "abcd/analysis/coroutine.h"
#include "method_timing.h"

namespace abcd::source {
namespace {
using abc::Opcode;
using Error = FunctionEmitError;
void Require(bool condition) { if (!condition) throw Error::kKind; }
class YieldReader {
 public:
  YieldReader(std::span<const abc::BodyInstruction> sites, const abc::FrameLayout& frame,
      std::span<const abc::CodeOffset> redundant, std::size_t begin)
      : sites_(sites), frame_(frame), redundant_(redundant), index_(Skip(begin)) {}

  std::size_t Index() const { return index_; }
  bool At(Opcode opcode) const {
    const auto i = Index();
    return i < sites_.size() && sites_[i].decoded.opcode == opcode;
  }
  const abc::BodyInstruction& Take(Opcode opcode) {
    const auto i = Index();
    Require(i < sites_.size() && sites_[i].decoded.opcode == opcode);
    After(i);
    return sites_[i];
  }
  void AtPc(abc::CodeOffset pc) const {
    Require(AtTarget(pc) == Index());
  }
  std::size_t AtTarget(abc::CodeOffset pc) const {
    const auto found = std::ranges::lower_bound(sites_, pc, {}, &abc::BodyInstruction::offset);
    Require(found != sites_.end() && found->offset == pc);
    return Skip(found - sites_.begin());
  }
  std::size_t Previous(std::size_t i, std::size_t first) const {
    Require(i > first);
    --i;
    while (i > first && std::ranges::binary_search(redundant_, sites_[i].offset)) {
      MethodTiming::Poll();
      --i;
    }
    return i;
  }
  void After(std::size_t index) { index_ = Skip(index + 1); }
  void Seek(std::size_t index) { index_ = Skip(index); }

  abc::RegisterId Reg(const abc::BodyInstruction& site, std::size_t operand = 0) const {
    Require(operand < site.decoded.operand_count);
    const auto& value = site.decoded.operands[operand];
    Require(value.kind == abc::OperandKind::kRegister && value.raw_bits < frame_.locals);
    return {static_cast<std::uint32_t>(value.raw_bits)};
  }
  void Load(abc::RegisterId reg) { Require(Reg(Take(Opcode::kLDA_V8)) == reg); }
  abc::RegisterId Store() { return Reg(Take(Opcode::kSTA_V8)); }
  void SetState(abc::RegisterId slot, analysis::GeneratorState state) {
    Load(slot);
    const auto& op = Take(Opcode::kSETGENERATORSTATE_IMM8).decoded;
    Require(op.operand_count == 1 && op.operands[0].kind == abc::OperandKind::kImmediate &&
        op.operands[0].raw_bits == static_cast<std::uint8_t>(state));
  }
  void Settle(abc::RegisterId state, abc::RegisterId value, abc::RegisterId done) {
    const auto& op = Take(Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8);
    Require(state != value && state != done && value != done &&
        Reg(op) == state && Reg(op, 1) == value && Reg(op, 2) == done);
  }
  abc::RegisterId Result(abc::RegisterId original) {
    // A certified AwaitRegion writes its result. If its continuation
    // materializes a different register, the only intervening effect is a
    // load of and store from exactly that version.
    if (!At(Opcode::kLDA_V8) || Reg(sites_[Index()]) != original) return original;
    const auto i = Index();
    if (const auto next = Skip(i + 1); next >= sites_.size() ||
        sites_[next].decoded.opcode != Opcode::kSTA_V8) return original;
    Load(original);
    return Store();
  }
  void PrepareSettlement(abc::RegisterId state, abc::RegisterId payload, std::size_t limit) {
    using namespace analysis;
    while (Index() < limit) {
      MethodTiming::Poll();
      const auto i = Index();
      const auto next = Skip(i + 1);
      if (sites_[i].decoded.opcode == Opcode::kLDA_V8 &&
          next < limit && sites_[next].decoded.opcode == Opcode::kSETGENERATORSTATE_IMM8 &&
          Reg(sites_[i]) == state) return;
      const auto lifted = LiftScalarInstruction(sites_[i].decoded, frame_.registers);
      const auto* assignment = std::get_if<ScalarAssignment>(&lifted);
      Require(assignment && assignment->completion == CompletionEffect::kNormal &&
          std::holds_alternative<ScalarValue>(assignment->expression));
      if (const auto* written = std::get_if<abc::RegisterId>(&assignment->destination))
        Require(written->value < frame_.locals && *written != state && *written != payload);
      After(i);
    }
    Require(false);
  }
 private:
  std::size_t Skip(std::size_t i) const {
    while (i < sites_.size() && std::ranges::binary_search(redundant_, sites_[i].offset)) {
      MethodTiming::Poll();
      ++i;
    }
    return i;
  }
  std::span<const abc::BodyInstruction> sites_;
  const abc::FrameLayout& frame_;
  std::span<const abc::CodeOffset> redundant_;
  std::size_t index_;
};
}
std::variant<std::monostate, AsyncGeneratorYield, FunctionEmitError>
ReadAsyncGeneratorYield(const abc::MethodBody& body, std::size_t begin, abc::RegisterId state,
    const abc::FrameLayout& frame, const analysis::AwaitRegion& value,
    const analysis::AwaitRegion& returned, std::span<const abc::CodeOffset> redundant) {
  using namespace analysis;
  const auto& code = body.instructions;
  const auto index = [&](abc::CodeOffset pc) {
    return static_cast<std::size_t>(std::ranges::lower_bound(code, pc, {}, &abc::BodyInstruction::offset) -
        code.begin());
  };
  if (begin >= code.size() || code[begin].offset != value.await ||
      value.continuation >= returned.await) return std::monostate{};
  YieldReader sites{code, frame, redundant, index(value.continuation)};
  auto anchored = false;
  try {
    sites.AtPc(value.continuation);
    Require(value.state == state && returned.state == state);
    const auto payload = sites.Result(value.result);
    const auto prepare = sites.Index();
    sites.PrepareSettlement(state, payload, index(returned.await));
    const auto end_prepare = sites.Index();
    sites.SetState(state, GeneratorState::kSuspendedYield);
    // The ordinary continuation must actually enter this settlement through
    // the checked local value transport. A state update elsewhere in the gap
    // contributes no ownership fact for these awaits.
    anchored = true;
    sites.Take(Opcode::kLDFALSE);
    const auto done = sites.Store();
    sites.Settle(state, payload, done);
    sites.Load(state);
    const auto resume = sites.Take(Opcode::kRESUMEGENERATOR).offset;
    const auto result_store = sites.Index();
    const auto result = sites.Store();
    sites.Load(state);
    const auto mode = sites.Take(Opcode::kGETRESUMEMODE).offset;
    const auto mode_store = sites.Index();
    const auto mode_slot = sites.Store();
    Require(result != state && mode_slot != state && result != mode_slot);
    const auto returns = ReadResumeModeTest(body, sites.Index(), result, mode_slot, frame,
        CoroutineResumeMode::kReturn, redundant, state);
    sites.After(returns.branch);
    sites.Load(result);
    sites.AtPc(returned.await);
    YieldReader completion{code, frame, redundant, index(returned.continuation)};
    completion.AtPc(returned.continuation);
    const auto cleanup_first = completion.Index();
    const auto throw_entry = completion.AtTarget(*code[returns.branch].branch_target);
    // The non-RETURN arm identifies the other side of the compiler's direct
    // settlement. Find the settlement from that boundary so the arbitrary
    // preceding source cleanup stays visible to the ordinary CFG.
    constexpr std::array direct_return{Opcode::kRETURN, Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8,
        Opcode::kSETGENERATORSTATE_IMM8, Opcode::kLDA_V8, Opcode::kSTA_V8, Opcode::kLDTRUE};
    auto settle = throw_entry;
    for (const auto op : direct_return) {
      settle = completion.Previous(settle, cleanup_first);
      Require(code[settle].decoded.opcode == op);
    }
    auto return_start = settle;
    if (settle > cleanup_first) {
      const auto store = completion.Previous(settle, cleanup_first);
      if (store > cleanup_first && code[store].decoded.opcode == Opcode::kSTA_V8) {
        const auto load = completion.Previous(store, cleanup_first);
        if (code[load].decoded.opcode == Opcode::kLDA_V8 && completion.Reg(code[load]) == returned.result)
          return_start = load;
      }
    }
    const bool retains_cleanup = cleanup_first < return_start;
    completion.Seek(return_start);
    const auto return_payload = completion.Result(returned.result);
    completion.Take(Opcode::kLDTRUE);
    const auto completed = completion.Store();
    completion.SetState(state, GeneratorState::kCompleted);
    const auto resolve_site = completion.Index();
    completion.Settle(state, return_payload, completed);
    const auto completion_site = completion.Index();
    completion.Take(Opcode::kRETURN);
    completion.AtPc(*code[returns.branch].branch_target);
    const auto throws = ReadResumeModeTest(body, completion.Index(), result, mode_slot, frame,
        CoroutineResumeMode::kThrow, redundant, state);
    completion.After(throws.branch);
    const auto load = completion.Index();
    completion.Load(result);
    const auto reject_site = completion.Index();
    const auto reject = completion.Take(Opcode::kTHROW_PREF_NONE).offset;
    // Skip certified redundant copies while recognizing protocol operations.
    // After the terminal rethrow they belong to the original NEXT/source
    // continuation, which can also receive independent ordinary entries.
    const auto ordinary = reject_site + 1;
    const auto target = *code[throws.branch].branch_target;
    const auto continuation = index(target);
    Require(continuation < code.size() && code[continuation].offset == target);
    const auto next_transfer = ordinary == continuation ? std::nullopt : std::optional{throws.branch};
    Require(!next_transfer || continuation < begin || continuation >= ordinary);
    // NEXT can reload the yielded value or overwrite the erased compare
    // accumulator. The raw SSA separately proves any other incoming use.
    YieldRegion origin{value.await, value.suspend, resume, code[result_store].offset,
        mode, code[mode_store].offset, code[continuation].offset, state, payload, result,
        mode_slot, code[throws.branch].offset, reject};
    origin.execution = YieldExecution::kAsynchronous;
    origin.private_registers = AsyncYieldRegisters{value.result, value.resume_mode, payload,
        done, result, mode_slot, returned.result, returned.resume_mode, return_payload, completed};
    origin.awaited_rejections = YieldAwaitRejections{value.reject, returned.reject};
    std::optional<AsyncYieldReturnCorridor> cleanup;
    if (retains_cleanup) {
      origin.return_route = YieldReturnRoute{code[returns.branch].offset, code[cleanup_first].offset,
          code[return_start].offset, code[completion_site].offset};
      cleanup = AsyncYieldReturnCorridor{returns.begin, returns.branch, cleanup_first, return_start,
          resolve_site, completion_site, returned.result_store, returned.mode_store};
    }
    // Immediate comparisons with no preparation have no erased frame
    // writes. A continuation that immediately overwrites the accumulator
    // without observing it discharges their remaining normal-edge obligation.
    // Otherwise, use original SSA to check the actual reaching definitions.
    const auto continuation_access = abc::GetRegisterAccesses(code[continuation].decoded, frame.registers);
    const auto* accesses = std::get_if<abc::RegisterAccesses>(&continuation_access);
    std::optional<AsyncYieldChecks> checks;
    if (cleanup || prepare != end_prepare || returns.value_proof || throws.value_proof || !accesses ||
        accesses->accumulator_read || !accesses->accumulator_write)
      checks = AsyncYieldChecks{{returns, throws}, {prepare, end_prepare}, retains_cleanup};
    // The physical corridor ends after its original THROW. Both NEXT and
    // ordinary source can enter the retained continuation with distinct
    // SSA definitions, including a continuation reached through a jump.
    return AsyncGeneratorYield{origin, begin, ordinary, checks, next_transfer, cleanup};
  } catch (Error error) {
    if (!anchored) return std::monostate{};
    return error;
  }
}
}
