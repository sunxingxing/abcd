// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "local_import_branch.h"

#include <algorithm>
#include <map>
#include <set>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/method_attributes.h"
#include "abcd/analysis/scalar.h"
#include "abcd/analysis/module_store.h"

namespace abcd::source {
namespace {
using Op = abc::Opcode;
using Integer = std::optional<std::int32_t>;

// Only a synchronous leaf module can qualify. Without requests it cannot
// participate in a dependency cycle. Its sole method contains no calls,
// re-entry or other code able to change the initialized export.
Integer ReadExport(const MethodConstants& input, const RecordModuleContext& context, std::size_t slot) {
  const auto& file = input.file;
  const auto& header = input.header;
  const auto& index = input.index;
  const auto module = context.ForOwner(file, context.record());
  if (!module || slot >= module->imports.size()) return {};
  const auto& binding = module->imports[slot];
  const auto request = binding.request.value;
  if (request >= module->requests.size() || (!module->request_phases.empty() &&
      (request >= module->request_phases.size() || module->request_phases[request] != abc::ModuleRequestPhase::kEager)))
    return {};
  const auto decoded = abc::ReadEncodedStringEntity(file, header, module->requests[request]);
  const auto* text = std::get_if<abc::EncodedStringView>(&decoded);
  constexpr std::string_view prefix = "@package:";
  if (!text || !text->text.starts_with(prefix)) return {};
  const auto key = text->text.substr(prefix.size());
  if (key.size() < 3 || key.front() != '&' || key.back() != '&' ||
      key.substr(1, key.size() - 2).find_first_not_of(
          "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_$") != std::string_view::npos) return {};
  const auto descriptor = "L" + std::string(key) + ";";
  const auto packaging = abc::DetectFilePackaging(file, header, index);
  const auto* kind = std::get_if<abc::FilePackaging>(&packaging);
  if (!kind || *kind != abc::FilePackaging::kMerged) return {};
  const abc::RecordInfo* target = nullptr;
  for (const auto& record : index.records) {
    if (record.descriptor != descriptor) continue;
    if (target) return {};
    target = &record;
  }
  if (!target || target->offset == context.record() || target->method_count != 1 ||
      target->first_method >= index.methods.size()) return {};
  const auto read = ReadRecordModuleContext(file, header, index, *target, abc::FilePackaging::kMerged);
  const auto* owner = std::get_if<RecordModuleContext>(&read);
  if (!owner || !owner->OrdinarySynchronous(file, target->offset) ||
      owner->Storage(file, target->offset) != ModuleStorage::kIsolated) return {};
  const auto exports = owner->ForOwner(file, target->offset);
  if (!exports || !exports->requests.empty() || !exports->imports.empty() || !exports->namespace_imports.empty() ||
      !exports->indirect_exports.empty() || !exports->star_exports.empty() || exports->local_exports.size() != 1 ||
      exports->local_exports.front().exported != binding.imported) return {};
  const auto& entry = index.methods[target->first_method];
  const auto attr = abc::DecodeMethodAttributes(entry.access_flags, header.profile);
  const auto* flags = std::get_if<abc::MethodAttributes>(&attr);
  if (!entry.code || entry.owner_offset != target->offset || entry.name != abc::kDefaultEntryMethod ||
      !flags || flags->sendable ||
      (flags->kind != abc::FunctionKind::kNone && flags->kind != abc::FunctionKind::kBaseConstructor)) return {};
  auto result = abc::DecodeMethodBody(file, header.profile, *entry.code);
  const auto* body = std::get_if<abc::MethodBody>(&result);
  if (!body || !body->tries.empty() || !body->handlers.empty()) return {};
  const auto code = std::span(body->instructions);
  const auto registers = std::uint64_t(entry.code->registers) + entry.code->arguments;
  // Track scalar copies across the initializer. The only allowed effect
  // is one write of a known nonnegative integer to the sole export.
  Integer accumulator, exported;
  std::map<std::uint32_t, Integer> locals;
  for (const auto& site : code) {
    const auto& insn = site.decoded;
    if (insn.opcode == Op::kRETURNUNDEFINED) return &site == &code.back() ? exported : Integer{};
    if (insn.opcode == Op::kNOP) continue;
    const auto store = analysis::LiftModuleStore(insn);
    if (const auto* write = std::get_if<analysis::ModuleStore>(&store)) {
      if (exported || write->slot.value || !accumulator) return {};
      exported = accumulator;
      continue;
    }
    const auto lifted = analysis::LiftScalarInstruction(insn, registers);
    const auto* copy = std::get_if<analysis::ScalarAssignment>(&lifted);
    if (!copy || copy->completion != analysis::CompletionEffect::kNormal) return {};
    const auto* value = std::get_if<analysis::ScalarValue>(&copy->expression);
    if (!value) return {};
    Integer number;
    if (const auto* literal = std::get_if<analysis::IntegerLiteral>(value)) {
      if (literal->value >= 0) number = literal->value;
    } else if (std::holds_alternative<analysis::Accumulator>(*value)) number = accumulator;
    else if (const auto* reg = std::get_if<abc::RegisterId>(value)) number = locals[reg->value];
    if (const auto* dest = std::get_if<abc::RegisterId>(&copy->destination)) locals[dest->value] = number;
    else accumulator = number;
  }
  return {};
}

// Evaluate only nonnegative int32 intermediates. The int64 product cannot
// overflow, every accepted intermediate is exact in Number, and neither
// signed zero nor a rounded conversion can influence the comparison.
Integer Arithmetic(analysis::BinaryOperator op, std::int64_t left, std::int64_t right) {
  using B = analysis::BinaryOperator;
  std::int64_t result;
  switch (op) {
    case B::kAdd: result = left + right; break;
    case B::kSubtract: result = left - right; break;
    case B::kMultiply: result = left * right; break;
    case B::kRemainder: if (!right) return {}; result = left % right; break;
    case B::kExponent: if (right != 2 || left > 2) return {}; result = left * left; break;
    default: return {};
  }
  if (result < 0 || result > INT32_MAX) return {};
  return static_cast<std::int32_t>(result);
}

bool AlwaysEqual(std::span<const abc::BodyInstruction> sites, std::uint32_t frame, std::int32_t initial) {
  using namespace analysis;
  std::map<std::uint32_t, std::int32_t> registers;
  auto accumulator = initial;
  const auto read = [&](const ScalarValue& value) -> Integer {
    if (std::holds_alternative<Accumulator>(value)) return accumulator;
    if (const auto* number = std::get_if<IntegerLiteral>(&value); number && number->value >= 0) return number->value;
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) {
      const auto found = registers.find(reg->value);
      if (found != registers.end()) return found->second;
    }
    return {};
  };
  for (const auto& site : sites) {
    const auto lifted = LiftScalarInstruction(site.decoded, frame);
    const auto* assignment = std::get_if<ScalarAssignment>(&lifted);
    if (!assignment) return false;
    Integer next;
    if (const auto* value = std::get_if<ScalarValue>(&assignment->expression)) next = read(*value);
    else if (const auto* binary = std::get_if<BinaryExpression>(&assignment->expression)) {
      const auto left = read(binary->left), right = read(binary->right);
      if (!left || !right) return false;
      if (binary->op == BinaryOperator::kEqual)
        return &site == &sites.back() && std::holds_alternative<Accumulator>(assignment->destination) && left == right;
      next = Arithmetic(binary->op, *left, *right);
    }
    if (!next) return false;
    if (const auto* destination = std::get_if<abc::RegisterId>(&assignment->destination))
      registers[destination->value] = *next;
    else accumulator = *next;
  }
  return false;
}
}  // namespace

bool ProjectLocalImportBranch(abc::MethodBody& body, const MethodConstants& input,
    const RecordModuleContext& context, const abc::FrameLayout& frame) {
  if (!body.tries.empty() || !body.handlers.empty() ||
      !context.OrdinarySynchronous(input.file, context.record()) ||
      context.Storage(input.file, context.record()) != ModuleStorage::kIsolated) return false;
  const auto sites = std::span(body.instructions);
  std::set<abc::CodeOffset> targets;
  for (const auto& site : sites) if (site.branch_target) targets.insert(*site.branch_target);
  std::optional<std::size_t> slot;
  Integer value;
  bool changed = false;
  for (std::size_t i = 0; i + 3 < sites.size(); ++i) {
    const auto& load = sites[i].decoded;
    if ((load.opcode != Op::kLDEXTERNALMODULEVAR_IMM8 && load.opcode != Op::kWIDE_LDEXTERNALMODULEVAR_PREF_IMM16) ||
        sites[i + 1].decoded.opcode != Op::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16) continue;
    if (slot && load.operands[0].raw_bits != *slot) continue;
    const auto start = i;
    while (i + 1 < sites.size() &&
        abc::GetControlTransfer(sites[i].decoded.opcode) == abc::ControlTransfer::kFallthrough) ++i;
    auto& branch = sites[i];
    if (i < start + 3 || (branch.decoded.opcode != Op::kJEQZ_IMM8 && branch.decoded.opcode != Op::kJEQZ_IMM16) ||
        sites[i - 1].decoded.opcode != Op::kEQ_IMM8_V8) continue;
    const auto first = targets.upper_bound(sites[start].offset);
    if (first != targets.end() && *first <= branch.offset) continue;
    if (!slot) {
      slot = load.operands[0].raw_bits;
      value = ReadExport(input, context, *slot);
      if (!value) return false;
    }
    if (!AlwaysEqual(sites.subspan(start + 2, i - start - 2), frame.registers, *value)) continue;
    // Keep every load, guard, operand and comparison, at its original PC.
    // The sole change is the proven fallthrough of JEQZ on Boolean true.
    branch.decoded = {.opcode = Op::kNOP, .size = branch.decoded.size};
    branch.branch_target.reset();
    changed = true;
  }
  return changed;
}
}  // namespace abcd::source
