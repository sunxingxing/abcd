// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_PREDICATE_PROJECTION_H_
#define ABCD_SOURCE_PREDICATE_PROJECTION_H_

#include "abcd/source/source_tree.h"

namespace abcd::source {
inline std::optional<bool> BooleanLiteralValue(const FunctionTree& tree, ExprId id) {
  const auto* literal = std::get_if<TreeLiteral>(&tree.expressions[id.value].expression);
  const auto* boolean = literal ? std::get_if<BooleanLiteral>(literal) : nullptr;
  return boolean ? std::optional{boolean->value} : std::nullopt;
}
}  // namespace abcd::source
#endif
