// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/function_abi.h"
#include "../../../src/analysis/value_operands.h"
#include "abcd/analysis/semantic_ir.h"
#include "analysis/ssa_fixture.h"
#include <iostream>
using namespace abcd;using namespace abcd::source;using namespace abcd::analysis;using test::Check;
ValueProgram Graph(std::uint32_t n) {
  ValueProgram g;
  for(std::uint32_t i=0;i<n;++i){g.values.push_back({OpResult{{i}},ValueKinds::Language(),{}});g.origins.push_back({{i},{i},{}});g.ops.push_back({ValueNewTarget{},{0},i,{0},0,ValueId{i},LanguageEffect::kArgumentsRead,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{i}});}
  g.values.back().first_use=UseId{0};g.uses.push_back({OpId{n},OperandRole::kReturnValue,ReadPurpose::kOperand,ValueId{n-1},{},{},{},{}});
  g.origins.push_back({{n},{n},{}});g.ops.push_back({ValueReturn{},{0},n,{0},1,{},LanguageEffect::kNone,LanguageEffect::kNone,ExceptionalCompletion::kImpossible,{n}});g.blocks={{{0},n+1,{0},0}};return g;
}
int main(){
  abc::DecodedInstruction d{};d.opcode=abc::Opcode::kLDNEWTARGET;
  auto lifted=std::get<SemanticInstruction>(LiftSemanticInstruction({{0},d},abc::ProfileId::kDynamic1206,0));
  Check(std::holds_alternative<NewTargetLoad>(lifted.operation)&&lifted.effects.normal==LanguageEffect::kArgumentsRead);
  Check(std::holds_alternative<ValueNewTarget>(ImportValueOperation(lifted.operation)));
  d.operand_count=1;Check(std::get<SemanticFailure>(LiftSemanticInstruction({{0},d},abc::ProfileId::kDynamic1206,0)).kind==SemanticError::kMalformedInstruction);
}
