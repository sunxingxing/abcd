// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PARAMETER_EXPRESSION_TREE_H_
#define ABCD_SOURCE_PARAMETER_EXPRESSION_TREE_H_
#include "abcd/source/source_tree.h"
#include "expression_constants.h"
#include "parameter_expression.h"
namespace abcd::source {
class DefaultBody;
struct DefaultSignatureContext;
class TreeCheckBudget;
class ParameterTreeBuilder;
using ParameterBufferValue = std::variant<TreeLiteral, std::u16string>;
struct ParameterBufferUse {
  analysis::OpId operation;
  std::uint32_t buffer;
};
struct ParameterBufferData {
  PropertyRange properties;  // Range in the resolved method constant arena.
  std::vector<ParameterBufferValue> values;
  std::vector<std::u16string> keys;
};
class ParameterExpressionSource {
 public:
  const auto& Input() const { return *input_->graph; }
  const auto& Certificate() const { return input_->certificate; }
  const auto& Operations() const { return operations_; }
  const auto& Roots() const { return roots_; }
  const auto& Names() const { return names_; }
  const auto& Bindings() const { return bindings_; }
  const auto& Buffers() const { return buffers_; }
  const auto& BufferData() const { return buffer_data_; }
  const auto& Fields() const { return fields_; }

 private:
  friend class ParameterTreeBuilder;
  ParameterExpressionSource() = default;
  std::shared_ptr<const ParameterExpressionInput> input_;
  std::vector<std::optional<ExprId>> operations_, roots_;
  std::vector<std::optional<std::u16string>> names_;
  std::vector<std::optional<SymbolId>> bindings_;
  std::vector<ParameterBufferUse> buffers_;
  std::vector<std::optional<PropertyId>> fields_;
  std::vector<ParameterBufferData> buffer_data_;
};
void BuildParameterExpressionSignature(const DefaultBody&, FunctionTree&,
                                       const DefaultSignatureContext&,
                                       TreeCheckBudget&);
void VerifyParameterExpressionTree(const FunctionTree&, TreeCheckBudget&);
void VerifyParameterExpressionTree(const FunctionTree&, TreeCheckBudget&,
                                   const ExpressionConstants&);
}  // namespace abcd::source
#endif
