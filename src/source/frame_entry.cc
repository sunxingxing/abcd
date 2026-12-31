// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "frame_entry.h"
#include "abcd/abc/control_transfer.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/lexical.h"
#include <algorithm>
#include <map>

namespace abcd::source {
namespace {
using namespace analysis;
using Constant = std::variant<std::int32_t, bool>;

// Integers and Booleans remain distinct even for 0 and 1. No property,
// conversion, loose equality or external predicate supplies a constant.
class EntryValues {
 public:
  bool Copy(const ScalarAssignment& assign, std::uint32_t locals) {
    auto result = Compute(assign.expression);
    if (!result) return false;
    if (const auto* reg = std::get_if<abc::RegisterId>(&assign.destination)) {
      if (reg->value >= locals) return false;
      values_[reg->value] = *result;
    } else {
      accumulator_ = *result;
    }
    return true;
  }
  std::optional<bool> Taken(const UnaryExpression& test) const {
    if (!accumulator_ || !std::holds_alternative<Accumulator>(test.input)) return {};
    const auto nonzero = std::visit([](auto value) { return value != 0; }, *accumulator_);
    if (test.op == UnaryOperator::kFalseOrZero) return !nonzero;
    if (test.op == UnaryOperator::kTrueOrNonzeroNumber) return nonzero;
    return {};
  }
 private:
  std::optional<Constant> Read(const ScalarValue& value) const {
    if (std::holds_alternative<Accumulator>(value)) return accumulator_;
    if (const auto* literal = std::get_if<IntegerLiteral>(&value)) return literal->value;
    if (const auto* special = std::get_if<SpecialValue>(&value)) {
      if (*special == SpecialValue::kTrue || *special == SpecialValue::kFalse)
        return *special == SpecialValue::kTrue;
    }
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) {
      auto found = values_.find(reg->value);
      if (found != values_.end()) return found->second;
    }
    return {};
  }
  std::optional<Constant> Compute(const ScalarExpression& expression) const {
    if (const auto* value = std::get_if<ScalarValue>(&expression)) return Read(*value);
    const auto* comparison = std::get_if<BinaryExpression>(&expression);
    if (!comparison) return {};
    auto left = Read(comparison->left), right = Read(comparison->right);
    if (!left || !right) return {};
    if (comparison->op == BinaryOperator::kStrictEqual) return *left == *right;
    if (comparison->op == BinaryOperator::kStrictNotEqual) return *left != *right;
    return {};
  }
  std::map<std::uint32_t, Constant> values_;
  std::optional<Constant> accumulator_;
};
}  // namespace

std::optional<InitialFrameEntry> FindInitialFrameEntry(
    const abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  using namespace analysis;
  using Transfer = abc::ControlTransfer;
  const auto& code = body.instructions;
  if (locals > frame || !body.tries.empty() || !body.handlers.empty()) return {};
  std::optional<std::size_t> allocation, preheader;
  std::optional<abc::CodeOffset> earliest_target;
  bool prefix = true;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& site = code[i];
    const auto transfer = abc::GetControlTransfer(site.decoded.opcode);
    if (!transfer || *transfer == Transfer::kSuspend || site.decoded.opcode == abc::Opcode::kDEBUGGER) return {};
    if (site.branch_target && (!earliest_target || *site.branch_target < *earliest_target))
      earliest_target = site.branch_target;
    if (prefix && site.decoded.opcode == abc::Opcode::kNOP) preheader = i;
    if (*transfer != Transfer::kFallthrough) prefix = false;
    auto lexical = LiftLexicalInstruction(site.decoded, frame);
    if (const auto* push = std::get_if<PushEnvironment>(&lexical)) {
      if (allocation || !push->slots || push->scope) return {};
      allocation = i;
    } else if (std::holds_alternative<PopEnvironment>(lexical) ||
               std::holds_alternative<CurrentEnvironment>(lexical) ||
               std::holds_alternative<PushSendableEnvironment>(lexical)) return {};
  }
  if (!allocation || !preheader || *preheader >= *allocation || !earliest_target ||
      code[*preheader].offset >= *earliest_target ||
      code[*preheader].decoded.size != code[*allocation].decoded.size) return {};
  // The incoming accumulator is unknown, so it must be overwritten before
  // any use. Each site is visited at most once. A loop with no proved first
  // activation is not an entry certificate.
  EntryValues values;
  std::vector<bool> seen(code.size());
  bool branched = false;
  for (auto i = *preheader + 1; i < code.size();) {
    if (seen[i] || i <= *preheader) return {};
    if (i == *allocation) {
      if (!branched) return {};
      return InitialFrameEntry{*preheader, i};
    }
    seen[i] = true;
    const auto& site = code[i];
    const auto& insn = site.decoded;
    if (insn.opcode == abc::Opcode::kNOP) { ++i; continue; }
    const auto transfer = abc::GetControlTransfer(insn.opcode);
    if (transfer == Transfer::kFallthrough) {
      const auto scalar = LiftScalarInstruction(insn, frame);
      const auto* assign = std::get_if<ScalarAssignment>(&scalar);
      if (!assign || !values.Copy(*assign, locals)) return {};
      ++i;
      continue;
    }
    if (transfer == Transfer::kBranch) {
      const auto condition = LiftBranchCondition(insn);
      const auto* test = std::get_if<UnaryExpression>(&condition);
      if (!test) return {};
      auto taken = values.Taken(*test);
      if (!taken) return {};
      branched = true;
      if (!*taken) { ++i; continue; }
    } else if (transfer != Transfer::kJump) return {};
    if (!site.branch_target) return {};
    const auto target = std::ranges::lower_bound(code, *site.branch_target, {}, &abc::BodyInstruction::offset);
    if (target == code.end() || target->offset != *site.branch_target) return {};
    i = target - code.begin();
  }
  return {};
}

std::optional<abc::CodeOffset> ProjectInvariantFrame(abc::MethodBody& body, std::uint32_t locals, std::uint64_t frame) {
  using namespace analysis;
  const auto path = FindInitialFrameEntry(body, locals, frame);
  if (!path) return {};
  auto& code = body.instructions;
  const auto index = path->allocation;
  // A single straight-line initializer must overwrite the internal
  // allocation result before any use and cannot be entered midway. Reject
  // other frame observers even outside the first execution path.
  std::optional<std::size_t> initialized;
  bool string_value = false;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& op = code[i].decoded;
    const auto lifted = LiftLexicalInstruction(op, frame);
    if (i == index) {
      if (std::get<PushEnvironment>(lifted).slots != 1) return {};
    } else if (i > index && !initialized) {
      if (op.opcode == abc::Opcode::kNOP) continue;
      if (op.opcode == abc::Opcode::kLDA_STR_ID16) {
        string_value = true;
        continue;
      }
      const auto* store = std::get_if<LexicalStore>(&lifted);
      if (!string_value || !store || store->address.depth.value || store->address.slot.value ||
          !std::holds_alternative<Accumulator>(store->value)) return {};
      initialized = i;
    } else {
      const auto* error = std::get_if<LexicalError>(&lifted);
      if (!error || *error != LexicalError::kUnsupportedOpcode) return {};
    }
  }
  if (!initialized) return {};
  for (const auto& site : code) {
    if (site.branch_target && *site.branch_target > code[index].offset &&
        *site.branch_target <= code[*initialized].offset) return {};
  }
  auto& allocation = code[index].decoded;
  code[path->preheader].decoded = allocation;
  allocation = {.opcode = abc::Opcode::kNOP, .size = allocation.size};
  return code[index].offset;
}
}  // namespace abcd::source
