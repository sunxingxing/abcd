// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "default_signature.h"
#include "default_functions.h"

#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

#include "operand_literal.h"
#include "parameter_expression_tree.h"
#include "tree_checks.h"
#include "tree_flow.h"

namespace abcd::source {
namespace {
using Error = DefaultSignatureError;
void Require(bool condition, Error error) { if (!condition) throw error; }
template <class T>
void Grow(std::vector<T>& items, std::size_t extra) {
  constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
  Require(items.size() <= kMaxId && extra <= kMaxId - items.size(), Error::kResourceLimit);
  const auto count = items.size() + extra;
  if (count <= items.capacity()) return;
  // Retain old storage in the peak charge while reserve replaces the arena.
  items.reserve(count);
}
}  // namespace

std::variant<DefaultSignatureProof, DefaultSignatureError> BuildDefaultSignature(
    const DefaultBody& body, FunctionTree& tree, const DefaultSignatureContext* capture) {
  try {
    Require(body.SignatureCreations().empty() ? (!capture || capture->functions.empty()) : capture != nullptr, Error::kContext);
    const auto& graph = body.Graph();
    Require(tree.value_revision == graph.revision && tree.cfg_revision == graph.cfg_revision, Error::kRevision);
    Require(tree.signature.empty(), Error::kPlacement);
    if (body.Expressions()) {
      Require(capture != nullptr, Error::kContext);
      BuildParameterExpressionSignature(body, tree, *capture);
      return DefaultSignatureProof{graph.revision, graph.cfg_revision,
                                   std::size_t{}, std::uint64_t{}};
    }
    for (const auto& parameter : tree.parameters) {
      Require(!parameter.initializer, Error::kParameter);
    }
    std::optional<SymbolId> captured_symbol;
    if (const auto* binding = body.Capture()) {
      Require(capture && capture->evaluation.cells, Error::kContext);
      const auto result = VerifyTreeFlow(graph, capture->control, capture->evaluation, tree);
      const auto* flow = std::get_if<TreeFlow>(&result);
      if (!flow) {
        const auto error = std::get<TreeFlowError>(result);
        if (error == TreeFlowError::kResourceLimit) throw Error::kResourceLimit;
        if (error == TreeFlowError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kContext;
      }
      const auto cell = FindCell(capture->evaluation.cells->cells, binding->storage);
      Require(cell && cell->value < flow->cells.size() && flow->cells[cell->value], Error::kContext);
      captured_symbol = flow->cells[cell->value];
    }
    const auto functions = IndexSignatureFunctions(body,
        capture ? capture->functions : std::span<const SignatureFunctionBinding>{}, tree.parameters.size());
    std::vector<std::optional<SymbolId>> function_cells;
    std::vector<std::optional<SymbolId>> joint_symbols;
    if(body.CellParameters()) {
      joint_symbols.resize(tree.parameters.size());
      Require(capture&&capture->evaluation.cells,Error::kContext);
      auto flow=VerifyTreeFlow(graph,capture->control,capture->evaluation,tree);
      auto* proof=std::get_if<TreeFlow>(&flow);
      if(!proof){const auto error=std::get<TreeFlowError>(flow);throw error==TreeFlowError::kResourceLimit?Error::kResourceLimit:error==TreeFlowError::kWorkLimit?Error::kWorkLimit:Error::kContext;}
      for(const auto& item:body.SignatureCaptures()) {
        const auto cell=FindCell(capture->evaluation.cells->cells,item.storage);
        Require(item.parameter<joint_symbols.size()&&cell&&cell->value<proof->cells.size()&&proof->cells[cell->value],Error::kContext);
        joint_symbols[item.parameter]=proof->cells[cell->value];
      }
      if (!functions.empty()) function_cells = std::move(proof->cells);
    }
    std::size_t captures = 0;
    for (const auto* function : functions) {
      if (!function) continue;
      Require(function->binding.captures.size() <= std::numeric_limits<std::uint32_t>::max() - captures, Error::kResourceLimit);
      captures += function->binding.captures.size();
    }
    Grow(tree.closure_captures, captures);
    Grow(tree.expressions, body.Signature().Defaults().size());
    Grow(tree.signature, body.Signature().Operations().size());
    for (const auto& candidate : body.Signature().Defaults()) {
      Require(candidate.parameter < tree.parameters.size() &&
          !tree.parameters[candidate.parameter].rest && candidate.initializer.value < graph.ops.size(),
              Error::kParameter);
      const auto origin = graph.ops[candidate.initializer.value].origin;
      const ExprId expression{static_cast<std::uint32_t>(tree.expressions.size())};
      if (candidate.parameter < functions.size() && functions[candidate.parameter]) {
        const auto& function = functions[candidate.parameter]->binding;
        const CaptureRange range{static_cast<std::uint32_t>(tree.closure_captures.size()),
                                 static_cast<std::uint32_t>(function.captures.size())};
        for (const auto cell : function.captures) {
          Require(cell.value < function_cells.size() && function_cells[cell.value], Error::kContext);
          tree.closure_captures.push_back(*function_cells[cell.value]);
        }
        tree.expressions.push_back({FunctionExpr{function.child, range}, {origin.value}});
      } else if (candidate.empty_aggregate) {
        const TreeExpression aggregate = *candidate.empty_aggregate == AggregateKind::kArray
            ? TreeExpression{EmptyArrayExpr{}} : TreeExpression{EmptyObjectExpr{}};
        tree.expressions.push_back({aggregate, {origin.value}});
      } else if (candidate.text) {
        Require(capture && capture->constants && candidate.initializer.value < capture->constants->operations.size(), Error::kLiteral);
        const auto* text = std::get_if<TextId>(&capture->constants->operations[candidate.initializer.value]);
        Require(text && text->value < tree.texts.size(), Error::kLiteral);
        tree.expressions.push_back({TreeLiteral{*text},{origin.value}});
      } else if(body.CaptureParameter(candidate.parameter)) {
        Require(joint_symbols[candidate.parameter].has_value(),Error::kContext);
        tree.expressions.push_back({SymbolExpr{*joint_symbols[candidate.parameter]},{origin.value}});
      } else if (body.Capture() && body.Capture()->candidate.shape.parameter == candidate.parameter) {
        Require(captured_symbol.has_value(), Error::kContext);
        tree.expressions.push_back({SymbolExpr{*captured_symbol}, {origin.value}});
      } else {
        const auto literal = OperandLiteral(candidate.fallback);
        Require(literal.has_value(), Error::kLiteral);
        tree.expressions.push_back({*literal, {origin.value}});
      }
      tree.parameters[candidate.parameter].initializer = expression;
    }
    for (const auto placement : body.Signature().Operations()) {
      Require(placement.operation.value < graph.ops.size(), Error::kPlacement);
      tree.signature.push_back({placement.operation, {placement.parameter},
                                {graph.ops[placement.operation.value].origin.value}});
    }
    // Conservatively keep construction allocations charged during independent
    // validation. No default becomes publishable solely by this constructor.
    const auto verified = VerifyDefaultSignature(body, tree, capture);
    const auto* proof = std::get_if<DefaultSignatureProof>(&verified);
    if (!proof) return std::get<Error>(verified);
    return DefaultSignatureProof{graph.revision, graph.cfg_revision, std::size_t{}, std::uint64_t{}};
  } catch (Error error) { return error;
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit       ? Error::kWorkLimit
           : error == TreeStructureError::kResourceLimit ? Error::kResourceLimit
                                                         : Error::kContext;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
