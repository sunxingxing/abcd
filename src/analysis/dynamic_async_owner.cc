// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "dynamic_async_owner.h"

#include <algorithm>
#include <map>
#include <stdexcept>

#include "abcd/analysis/exception_edge.h"

namespace abcd::analysis {
namespace {
using Error = DynamicAsyncError;
using Failure = DynamicAsyncFailure;
using abc::CodeOffset;
using abc::RegisterId;

bool MatchesAbi(const abc::FrameLayout& frame) {
  if (frame.locals > frame.registers) return false;
  const auto built = abc::BuildFrameLayout(
      frame.locals, frame.registers - frame.locals,
      {frame.this_value.has_value(), frame.new_target.has_value(),
       frame.extra_arguments, frame.function.has_value()});
  const auto* canonical = std::get_if<abc::FrameLayout>(&built);
  return canonical && *canonical == frame;
}

// Values are exact or unknown. In particular an initial VM slot, an import,
// a getter result and a call result never supply a constant branch decision.
using Known = std::variant<std::monostate, IntegerLiteral, bool>;
class InitialValues {
 public:
  Known Read(const ScalarValue& value) const {
    if (std::holds_alternative<Accumulator>(value)) return acc_;
    if (const auto* id = std::get_if<RegisterId>(&value)) {
      auto it = registers_.find(*id);
      return it == registers_.end() ? Known{} : it->second;
    }
    if (const auto* literal = std::get_if<IntegerLiteral>(&value))
      return *literal;
    if (const auto* special = std::get_if<SpecialValue>(&value)) {
      if (*special == SpecialValue::kTrue) return true;
      if (*special == SpecialValue::kFalse) return false;
    }
    return {};
  }

  Known Evaluate(const ScalarExpression& expression) const {
    if (const auto* value = std::get_if<ScalarValue>(&expression))
      return Read(*value);
    const auto* binary = std::get_if<BinaryExpression>(&expression);
    if (!binary || (binary->op != BinaryOperator::kStrictEqual &&
                    binary->op != BinaryOperator::kStrictNotEqual))
      return {};
    const auto left = Read(binary->left);
    const auto right = Read(binary->right);
    if (std::holds_alternative<std::monostate>(left) ||
        std::holds_alternative<std::monostate>(right))
      return {};
    return (left == right) == (binary->op == BinaryOperator::kStrictEqual);
  }

  std::optional<bool> Taken(const UnaryExpression& test) const {
    const auto value = Read(test.input);
    const auto* number = std::get_if<IntegerLiteral>(&value);
    const auto* boolean = std::get_if<bool>(&value);
    if (!number && !boolean) return {};
    const bool nonzero = number ? number->value != 0 : *boolean;
    if (test.op == UnaryOperator::kFalseOrZero) return !nonzero;
    if (test.op == UnaryOperator::kTrueOrNonzeroNumber) return nonzero;
    return {};
  }

  void Commit(const SemanticInstruction& instruction) {
    const auto& write = instruction.effects.normal_registers.write;
    if (!write) return;
    Known value;
    if (const auto* assignment =
            std::get_if<ScalarAssignment>(&instruction.operation))
      value = Evaluate(assignment->expression);
    if (const auto* id = std::get_if<RegisterId>(&*write))
      registers_[*id] = value;
    else
      acc_ = value;
  }

 private:
  Known acc_;
  std::map<RegisterId, Known> registers_;
};

bool Reads(const RegisterEffect& effect, RegisterId state) {
  for (unsigned i = 0; i < effect.read_count; ++i) {
    if (const auto* reg = std::get_if<RegisterId>(&effect.reads[i]);
        reg && *reg == state)
      return true;
  }
  return effect.range && state >= effect.range->first &&
         state.value - effect.range->first.value < effect.range->count;
}

// The path up to the first enter can include dynamic dispatch sites that
// become nonconstant on later visits. Never rewrite or prune the original CFG.
std::optional<Failure> FollowEntry(const abc::MethodBody& body,
                                   abc::ProfileId profile,
                                   const abc::FrameLayout& frame,
                                   const ExceptionDispatch& dispatch,
                                   DynamicAsyncOwner& owner) {
  const auto& sites = body.instructions;
  std::vector<bool> seen(sites.size());
  InitialValues values;
  std::size_t i = 0;
  while (i < sites.size()) {
    const auto& site = sites[i];
    const auto pc = site.offset;
    if (pc == owner.enter) return {};
    if (seen[i]) return Failure{Error::kCycle, pc};
    seen[i] = true;
    owner.prelude.push_back(pc);
    const auto lifted =
        LiftSemanticInstruction(site, profile, frame.registers, &frame);
    const auto* instruction = std::get_if<SemanticInstruction>(&lifted);
    if (!instruction || pc == owner.state_store ||
        instruction->effects.exceptional ==
            ExceptionalCompletion::kAlwaysThrow ||
        Reads(instruction->effects.normal_registers, owner.state))
      return Failure{Error::kPrelude, pc};
    if (const auto edge = ResolveExceptionEdge(*instruction, dispatch);
        edge && edge->target)
      return Failure{Error::kPreludeCatch, pc};
    const auto& op = instruction->operation;
    std::optional<CodeOffset> target;
    if (const auto* branch = std::get_if<BranchOperation>(&op)) {
      const auto taken = values.Taken(branch->predicate);
      if (!taken) return Failure{Error::kPredicate, pc};
      if (*taken) target = branch->target;
    } else if (const auto* jump = std::get_if<JumpOperation>(&op)) {
      target = jump->target;
    } else if (std::holds_alternative<ReturnOperation>(op) ||
               std::holds_alternative<AsyncSettle>(op)) {
      return Failure{Error::kPrelude, pc};
    }
    values.Commit(*instruction);
    if (!target) {
      ++i;
      continue;
    }
    const auto at = std::ranges::lower_bound(sites, *target, {},
                                             &abc::BodyInstruction::offset);
    if (at == sites.end() || at->offset != *target)
      return Failure{Error::kPrelude, pc};
    i = at - sites.begin();
  }
  return Failure{Error::kPrelude, sites.back().offset};
}

DynamicAsyncResult Prove(const abc::MethodBody& body, abc::ProfileId profile,
                         const abc::FrameLayout& frame) {
  if (!MatchesAbi(frame)) return Failure{Error::kFrame, {}};
  auto selected = BuildExceptionDispatch(body, profile);
  if (const auto* error = std::get_if<DispatchFailure>(&selected))
    return Failure{error->kind == DispatchError::kResourceLimit
                       ? Error::kResourceLimit
                       : Error::kDispatch,
                   error->offset};
  const auto& dispatch = std::get<ExceptionDispatch>(selected);
  auto transfers = FindResumeTransfers(body, profile, frame.registers);
  if (const auto* error = std::get_if<AwaitRegionFailure>(&transfers))
    return Failure{error->kind == AwaitRegionError::kResourceLimit
                       ? Error::kResourceLimit
                       : Error::kTransfer,
                   error->pc.value_or(CodeOffset{})};

  const auto& sites = body.instructions;
  const auto enter = std::ranges::find_if(sites, [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kASYNCFUNCTIONENTER;
  });
  if (enter == sites.end()) return Failure{Error::kEnter, {}};
  if (enter + 1 == sites.end()) return Failure{Error::kStore, enter->offset};
  const auto& store = enter[1];
  const auto copy = LiftScalarInstruction(store.decoded, frame.registers);
  const auto* assign = std::get_if<ScalarAssignment>(&copy);
  const auto* state =
      assign ? std::get_if<RegisterId>(&assign->destination) : nullptr;
  const auto* value =
      assign ? std::get_if<ScalarValue>(&assign->expression) : nullptr;
  if (!state || state->value >= frame.locals || !value ||
      !std::holds_alternative<Accumulator>(*value) ||
      assign->completion != CompletionEffect::kNormal)
    return Failure{Error::kStore, store.offset};
  DynamicAsyncOwner owner{
      enter->offset,
      store.offset,
      *state,
      std::get<std::vector<ResumeTransfer>>(std::move(transfers)),
      {}};

  // Induction after the first enter: the sole writer is a normal-only
  // accumulator copy reached only by fallthrough from enter. All exceptional
  // edges retain the prior registers. A failed enter must leave the method.
  for (const auto& handler : body.handlers)
    if (handler.offset == store.offset)
      return Failure{Error::kStore, store.offset};
  for (const auto& transfer : owner.transfers) {
    if (transfer.result.value >= frame.locals ||
        transfer.resume_mode.value >= frame.locals)
      return Failure{Error::kFrame, transfer.await};
    if (transfer.state != *state) return Failure{Error::kState, transfer.await};
  }
  // Outside certified transfers, lifting rejects bare suspend and resume.
  // A linear cursor advances even for adjacent transfers.
  auto transfer = owner.transfers.begin();
  for (const auto& site : sites) {
    if (site.branch_target == store.offset)
      return Failure{Error::kStore, site.offset};
    if (transfer != owner.transfers.end() && site.offset == transfer->next)
      ++transfer;
    // FindResumeTransfers proves single entry, distinct state/result/mode
    // registers, both state reloads and no other writes in this interval.
    if (transfer != owner.transfers.end() && site.offset >= transfer->await)
      continue;
    const auto lifted =
        LiftSemanticInstruction(site, profile, frame.registers, &frame);
    const auto* ins = std::get_if<SemanticInstruction>(&lifted);
    if (!ins) return Failure{Error::kLift, site.offset};
    if (std::holds_alternative<AsyncEnter>(ins->operation)) {
      if (site.offset != owner.enter || dispatch.Find(site.offset))
        return Failure{Error::kEnter, site.offset};
    }
    const auto& write = ins->effects.normal_registers.write;
    const auto* reg = write ? std::get_if<RegisterId>(&*write) : nullptr;
    if (reg && reg->value >= frame.locals)
      return Failure{Error::kFrame, site.offset};
    if ((reg && *reg == *state) != (site.offset == store.offset))
      return Failure{Error::kState, site.offset};
    if (const auto* settle = std::get_if<AsyncSettle>(&ins->operation)) {
      const auto* receiver = std::get_if<RegisterId>(&settle->state);
      if (!receiver || *receiver != *state)
        return Failure{Error::kState, site.offset};
    }
  }
  if (transfer != owner.transfers.end())
    return Failure{Error::kTransfer, transfer->await};
  if (auto failed = FollowEntry(body, profile, frame, dispatch, owner))
    return *failed;
  return owner;
}
}  // namespace

DynamicAsyncResult ProveDynamicAsyncOwner(const abc::MethodBody& body,
                                          abc::ProfileId profile,
                                          const abc::FrameLayout& frame) {
  try {
    return Prove(body, profile, frame);
  } catch (const std::bad_alloc&) {
    return Failure{Error::kResourceLimit, {}};
  } catch (const std::length_error&) {
    return Failure{Error::kResourceLimit, {}};
  }
}
}  // namespace abcd::analysis
