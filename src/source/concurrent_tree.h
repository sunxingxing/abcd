// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_CONCURRENT_TREE_H_
#define ABCD_SOURCE_CONCURRENT_TREE_H_
#include "tree_flow.h"
namespace abcd::source {
void VerifyConcurrentTree(const analysis::ValueProgram&,const EvaluationPlan&,const FunctionTree&,TreeFlow&);
void VerifyOriginalConcurrent(const FunctionTree&,const OriginalFlow&);
bool MatchesConcurrentCaptureSyntax(const FunctionTree&, bool require_signature);
}
#endif
