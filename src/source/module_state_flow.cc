// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_state_flow.h"

#include <new>
#include <stdexcept>
#include <type_traits>

#include "../analysis/register_value_rule.h"
#include "../analysis/value_flow.h"
namespace abcd::source {
std::variant<analysis::ModuleInitialization, ModuleGuardError>
BuildWorkingModuleState(const analysis::ValueProgram& graph) {
  using namespace analysis;
  using Error = ModuleGuardError;
  try {
    const auto require = [](bool ok, Error error = Error::kRead) {
      if (!ok) throw error;
    };
    require(graph.phases.empty(), Error::kUnsupportedProof);
    auto verified = VerifyValueFlow(graph);
    if (const auto* error = std::get_if<ValueAvailabilityError>(&verified)) {
      if (*error == ValueAvailabilityError::kWorkLimit) throw Error::kWorkLimit;
      if (*error == ValueAvailabilityError::kResourceLimit)
        throw Error::kResourceLimit;
      throw Error::kRead;
    }
    const auto& proof = std::get<ValueFlowProof>(verified);
    std::vector<ModuleStateSite> sites(graph.ops.size());
    NormalFlow flow;
    flow.blocks.resize(graph.blocks.size());
    for (std::size_t b = 0; b < graph.blocks.size(); ++b) {
      const auto& block = graph.blocks[b];
      auto& region = flow.blocks[b];
      region.first_instruction = block.first_op.value;
      region.instruction_count = block.op_count;
      require(block.edge_count <= kMaxNormalSuccessors);
      region.successor_count = block.edge_count;
      for (std::uint8_t e = 0; e < block.edge_count; ++e) {
        const auto& edge = graph.edges[block.first_edge.value + e];
        require(edge.kind == FlowEdgeKind::kTaken ||
                edge.kind == FlowEdgeKind::kFallthrough);
        region.successors[e] = {{edge.target.value}, edge.kind};
      }
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != ValueLife::kLive) continue;
      require(op.origin.value < graph.origins.size(), Error::kOrigin);
      sites[i].pc = graph.origins[op.origin.value].pc;
      if (const auto* read = std::get_if<ValueModuleRead>(&op.operation))
        sites[i].snapshot = read->space == ModuleSpace::kLocal;
      const auto* write = std::get_if<ValueModuleWrite>(&op.operation);
      if (!write) continue;
      require(!op.result && op.use_count == 1 &&
              op.first_use.value < graph.uses.size());
      const auto& use = graph.uses[op.first_use.value];
      const auto* owner = std::get_if<OpId>(&use.owner);
      require(owner && owner->value == i &&
              use.role == OperandRole::kStoredValue &&
              use.purpose == ReadPurpose::kOperand);
      const auto language = std::visit(
          [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, ValueId>)
              return value.value < graph.values.size() &&
                     graph.values[value.value].life == ValueLife::kLive &&
                     graph.values[value.value].domain.IsLanguage();
            else
              return detail::DescribeScalarValue(
                         {Accumulator{}, ScalarValue{value}})
                  .seed.IsLanguage();
          },
          use.operand);
      require(language);
      sites[i].store = write->slot;
    }
    auto built = BuildModuleInitialization(sites, flow, {});
    if (const auto* error = std::get_if<ModuleInitializationError>(&built)) {
      if (*error == ModuleInitializationError::kWorkLimit)
        throw Error::kWorkLimit;
      if (*error == ModuleInitializationError::kResourceLimit)
        throw Error::kResourceLimit;
      throw Error::kRead;
    }
    auto result = std::get<ModuleInitialization>(std::move(built));
    return result;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source
