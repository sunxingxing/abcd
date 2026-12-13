// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/register_value_flow.h"

#include <algorithm>
#include <memory_resource>
#include <stdexcept>

#include "abcd/analysis/lexical.h"
#include "abcd/analysis/module_load.h"
#include "abcd/analysis/semantic_ir.h"
#include "register_value_rule.h"
#include "value_propagation.h"

namespace abcd::analysis {
namespace {
using detail::kScalarInputs;
using detail::ValueNode;
using detail::ValueNodeId;
using detail::ValueDependency;
bool SameSlot(ScalarSlot a, ScalarSlot b) {
  const auto* left = std::get_if<abc::RegisterId>(&a);
  const auto* right = std::get_if<abc::RegisterId>(&b);
  return left && right ? left->value == right->value : !left && !right;
}
}  // namespace

std::variant<RegisterValueFlow, ValueFlowFailure> RegisterValueFlow::Build(
    const abc::MethodBody& body, const RegisterSsa& ssa,
    std::uint64_t frame_size, std::span<const EntryValueFact> entries) {
  return Analyze(body, ssa, frame_size, entries, {});
}

std::variant<RegisterValueFlow, ValueFlowFailure>
RegisterValueFlow::BuildWithLanguageLoads(
    const abc::MethodBody& body, const RegisterSsa& ssa,
    std::uint64_t frame_size, std::span<const EntryValueFact> entries,
    std::span<const LanguageLoadFact> loads, std::span<const SemanticInstruction> semantics,
    CallResultValues calls, FrameReceiver receiver, ArithmeticSemantics arithmetic, GlobalReadValues globals) {
  return Analyze(body, ssa, frame_size, entries, loads, semantics, calls, receiver, arithmetic, globals);
}

std::variant<RegisterValueFlow, ValueFlowFailure> RegisterValueFlow::Analyze(
    const abc::MethodBody& body, const RegisterSsa& ssa,
    std::uint64_t frame_size, std::span<const EntryValueFact> entries,
    std::span<const LanguageLoadFact> loads, std::span<const SemanticInstruction> semantics,
    CallResultValues calls, FrameReceiver receiver, ArithmeticSemantics arithmetic, GlobalReadValues globals) {
  using Kind = detail::ValueRuleKind;
  using Error = ValueFlowError;
  try {
    if (!semantics.empty() && semantics.size() != body.instructions.size())
      return ValueFlowFailure{Error::kInvalidSemantics, {}, {}};
    if ((calls != CallResultValues::kUnknown || receiver != FrameReceiver::kUnknown) && semantics.empty() &&
        !body.instructions.empty())
      return ValueFlowFailure{Error::kInvalidSemantics, {}, {}};
    const auto value_count = ssa.ValueCount();
    // Keep graph edges as compact as register-only SSA IDs. A graph beyond
    // this representable range cannot fit the engine's process memory bound.
    if (value_count > UINT32_MAX) throw std::bad_alloc{};
    const auto count = value_count;
    std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
    // Values follow dominance order, writes follow instruction order. Record
    // the checked inverse while the definition is already in hand. Consume
    // these marks before reusing the array for entry facts and propagation.
    std::pmr::vector<std::uint8_t> marked(count, 0, &memory);
    const auto writes = ssa.AllWrites();
    std::size_t write_cursor = 0;
    for (std::size_t i = 0; i < semantics.size(); ++i) {
      if (i > UINT32_MAX || semantics[i].pc != body.instructions[i].offset)
        return ValueFlowFailure{Error::kInvalidSemantics, {}, {}};
      const InstructionId id{static_cast<std::uint32_t>(i)};
      if (write_cursor == writes.size() || writes[write_cursor].instruction != id) continue;
      const auto write = writes[write_cursor++].value;
      const auto& slot = semantics[i].effects.normal_registers.write;
      // Unreachable sites have no renamed value. For every published value,
      // the typed rule must describe precisely the slot defined by this SSA.
      if (!slot || write.value >= value_count)
        return ValueFlowFailure{Error::kInvalidSemantics, id, {}};
      const auto definition = ssa.ValueAt(write.value);
      if (!SameSlot(*slot, definition.slot))
        return ValueFlowFailure{Error::kInvalidSemantics, id, {}};
      const auto* origin = std::get_if<InstructionValue>(&definition.origin);
      if (origin && origin->instruction == id) marked[write.value] = 1;
    }
    std::pmr::vector<ValueNode> nodes{&memory};
    RegisterValueFlow result;
    if (count) result.facts_ = std::make_unique<ValueKinds[]>(count);
    result.count_ = count;
    std::span<ValueKinds> facts(result.facts_.get(), count);
    std::pmr::vector<std::uint8_t> trusted{&memory};
    if (!loads.empty()) trusted.resize(body.instructions.size());
    for (const auto load : loads) {
      const auto id = load.instruction;
      if (id.value >= body.instructions.size())
        return ValueFlowFailure{Error::kInvalidLoadFact, id, {}};
      if (trusted[id.value])
        return ValueFlowFailure{Error::kDuplicateLoadFact, id, {}};
      bool supported;
      if (semantics.empty()) {
        const auto& decoded = body.instructions[id.value].decoded;
        supported = std::holds_alternative<LexicalLoad>(
                        LiftLexicalInstruction(decoded, frame_size)) ||
                    std::holds_alternative<ModuleLoad>(LiftModuleLoad(decoded));
      } else {
        const auto& operation = semantics[id.value].operation;
        supported = std::holds_alternative<LexicalLoad>(operation) ||
                    std::holds_alternative<ModuleLoad>(operation);
      }
      const auto value = ssa.Write(id);
      if (!supported || !value || value->value >= value_count)
        return ValueFlowFailure{Error::kInvalidLoadFact, id, {}};
      const auto definition = ssa.ValueAt(value->value);
      const auto* origin = std::get_if<InstructionValue>(&definition.origin);
      if (!origin || origin->instruction != id)
        return ValueFlowFailure{Error::kInvalidLoadFact, id, {}};
      trusted[id.value] = 1;
    }
    std::pmr::vector<ValueDependency> edges{&memory};
    for (std::size_t i = 0; i < value_count; ++i) {
      const auto value = ssa.ValueAt(i);
      const SsaValueId target{static_cast<std::uint32_t>(i)};
      if (std::holds_alternative<MethodEntry>(value.origin)) {
        facts[i] = ValueKinds::Unknown();
      } else if (std::holds_alternative<PhiValue>(value.origin)) {
        if (nodes.empty()) nodes.resize(count);
        nodes[i].kind = Kind::kJoin;
        for (const auto& input : ssa.Inputs(target)) {
          if (input.value.value >= value_count ||
              !SameSlot(ssa.ValueAt(input.value.value).slot, value.slot))
            return ValueFlowFailure{Error::kInvalidSsa, {}, {}};
          edges.push_back({{input.value.value}, {target.value}});
        }
      } else {
        const auto instruction =
            std::get<InstructionValue>(value.origin).instruction;
        if (instruction.value >= body.instructions.size() ||
            (semantics.empty() ? ssa.Write(instruction) != target : !marked[i]))
          return ValueFlowFailure{Error::kInvalidSsa, instruction, {}};
        marked[i] = 0;
        if (!trusted.empty() && trusted[instruction.value]) {
          facts[i] = ValueKinds::Language();
          continue;
        }
        const auto lifted = semantics.empty()
            ? detail::DescribeRegisterValue(
                  body.instructions[instruction.value].decoded, frame_size, arithmetic)
            : detail::DescribeRegisterValue(semantics[instruction.value], calls, receiver, arithmetic, globals);
        if (const auto* error = std::get_if<ScalarError>(&lifted))
          return ValueFlowFailure{Error::kInstruction, instruction, *error};
        const auto rule = std::get<detail::ValueRule>(lifted);
        if (rule.kind == Kind::kFixed) { facts[i] = rule.seed; continue; }
        if (nodes.empty()) nodes.resize(count);
        nodes[i].kind = rule.kind;
        nodes[i].arithmetic = rule.arithmetic;
        // Refined normal results depend on checked input facts; seeding a
        // Boolean/String result early could certify an unproved input cycle.
        nodes[i].normal_result = rule.seed.IsEmpty() ? ValueKinds::Language() : rule.seed;
        auto reads = ssa.Reads(instruction);
        if (rule.input) {
          if (*rule.input >= reads.size()) return ValueFlowFailure{Error::kInvalidSsa, instruction, {}};
          reads = reads.subspan(*rule.input, 1);
        }
        if (reads.empty() || reads.size() > kScalarInputs ||
            (rule.kind == Kind::kJoin && reads.size() != 1))
          return ValueFlowFailure{Error::kInvalidSsa, instruction, {}};
        for (const auto& read : reads) {
          if (read.value.value >= value_count)
            return ValueFlowFailure{Error::kInvalidSsa, instruction, {}};
          nodes[i].inputs[nodes[i].input_count++] = read.value;
          edges.push_back({{read.value.value}, {target.value}});
        }
      }
    }
    for (const auto& entry : entries) {
      const auto id = entry.value.value;
      if (id >= value_count || entry.kinds.IsEmpty() ||
          !std::holds_alternative<MethodEntry>(ssa.ValueAt(id).origin))
        return ValueFlowFailure{Error::kInvalidEntryFact, {}, {}};
      if (marked[id])
        return ValueFlowFailure{Error::kDuplicateEntryFact, {}, {}};
      marked[id] = 1;
      facts[id] = entry.kinds;
    }
    detail::PropagateValues(nodes, edges, facts, marked, memory, result.work);
    return result;
  } catch (const ValueFlowFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return ValueFlowFailure{Error::kResourceLimit, {}, {}};
  } catch (const std::length_error&) {
    return ValueFlowFailure{Error::kResourceLimit, {}, {}};
  }
}
}  // namespace abcd::analysis
