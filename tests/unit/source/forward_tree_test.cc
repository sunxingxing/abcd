// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../tools/tree_position_json.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/forward_control.h"
#include "../../../src/source/tree_semantics.h"
#include "abcd/source/tree_printer.h"
#include "analysis/ssa_fixture.h"
#include <algorithm>
#include <sstream>
#include <nlohmann/json.hpp>
using namespace abcd;
using namespace abcd::source;
int main() {
  using namespace analysis;
  bool checked_transfer = false, checked_structured_branch = false;
  for(unsigned copies:{0u,1u,200u,201u})for(bool split:{false,true})for(bool phi:{false,true})for(bool cell:{false,true})for(bool loop:{false,true}) {
    const auto op=[](abc::Opcode code){return static_cast<std::uint8_t>(code);};
    std::vector<std::uint8_t> bytes{op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kCALLARG0_IMM8),0,op(abc::Opcode::kSTA_V8),0};
    if(cell){bytes.insert(bytes.begin(),{op(abc::Opcode::kNEWLEXENV_IMM8),1});bytes.insert(bytes.end(),{op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});}
    for(unsigned i=0;i<copies;++i)bytes.insert(bytes.end(),{op(abc::Opcode::kMOV_V8_V8),1,0,op(abc::Opcode::kMOV_V8_V8),0,1});
    if(split)bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),2});
    const auto header=bytes.size();
    if(loop)bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),4,op(abc::Opcode::kCALLARG0_IMM8),0,op(abc::Opcode::kJEQZ_IMM8),0});
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),4,op(abc::Opcode::kJEQZ_IMM8),static_cast<std::uint8_t>(phi?(cell?10:8):7)});
    if(phi)bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kCALLARG0_IMM8),0,op(abc::Opcode::kSTA_V8),0});
    else bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),3,op(abc::Opcode::kCALLARG1_IMM8_V8),0,0});
    if(cell&&phi)bytes.insert(bytes.end(),{op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});
    if(cell)bytes.insert(bytes.end(),{op(abc::Opcode::kLDLEXVAR_IMM4_IMM4),0,op(abc::Opcode::kSTA_V8),0});
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),3,op(abc::Opcode::kCALLARG1_IMM8_V8),0,0});
    if(loop) {
      const auto back=bytes.size();bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),static_cast<std::uint8_t>(header-back)});
      test::Check(bytes.size()-(header+4)<128 && back-header<128);
      bytes[header+5]=static_cast<std::uint8_t>(bytes.size()-(header+4));
    }
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),0,op(abc::Opcode::kRETURN)});
    const auto body=test::Body(bytes);
    const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,3,{}));
    RouteInputIdentity identity;identity.profile=abc::ProfileId::kDynamic1206;
    const auto input=std::get<FunctionInput>(FunctionInput::Build(identity,{200},{100},body,frame,InputCaptureMode::kConditional));
    const auto graph=std::get<FunctionValues>(BuildFunctionValues(input,body,frame)).graph;
    ControlQuota quota({});const auto control=loop?BuildLoopForwardControl(graph,quota):BuildForwardControl(graph,quota);
    test::Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    const auto evaluation=std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    FunctionSyntax syntax{};syntax.identity=identity;syntax.method={200};syntax.callable=CallableKind::kFunction;syntax.strictness=Strictness::kStrict;
    syntax.names={u"seed",u"report",u"flag"};syntax.parameters={{NameId{0},NameEvidence::kDebugRange},{NameId{1},NameEvidence::kDebugRange},{NameId{2},NameEvidence::kDebugRange}};
    std::vector<ExpressionConstant> constants(graph.ops.size());const ExpressionConstants resolved{constants,syntax.names.size()};
    const auto built=BuildFunctionTree(graph,control,evaluation,syntax,resolved);
    if(!std::holds_alternative<ConstructedFunction>(built))std::cerr<<"tree failed\n";
    test::Check(std::holds_alternative<ConstructedFunction>(built));const auto& tree=std::get<ConstructedFunction>(built).tree;
    const auto valid=[&](const FunctionTree& candidate){return std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(graph,control,evaluation,candidate,resolved));};
    test::Check(valid(tree));bool has_transfer=false;
    for(std::size_t i=0;i<tree.statements.size();++i)if(std::holds_alternative<BreakStmt>(tree.statements[i].statement)) {
      auto bad=tree;std::get<BreakStmt>(bad.statements[i].statement).target=tree.body;test::Check(!valid(bad));
      bad=tree;bad.statements[i].origin=tree.statements[tree.body.value].origin;test::Check(!valid(bad));has_transfer=true;
    }
    checked_transfer |= has_transfer;
    if (!has_transfer) {
      const auto branch = std::ranges::find_if(tree.statements, [](const auto& node) {
        return std::holds_alternative<IfStmt>(node.statement);
      });
      test::Check(branch != tree.statements.end());
      auto bad = tree;
      bad.statements[branch - tree.statements.begin()].origin = tree.statements[tree.body.value].origin;
      test::Check(!valid(bad));
      checked_structured_branch = true;
    }
    if(phi&&!cell) {
      bool reordered=false;
      for(const auto& statement:tree.statements)if(const auto* block=std::get_if<BlockStmt>(&statement.statement))
        for(std::uint32_t i=1;i<block->child_count;++i) {
          const auto previous=tree.children[block->first_child+i-1],next=tree.children[block->first_child+i];
          const auto& first = tree.statements[previous.value];
          const auto& second = tree.statements[next.value];
          const bool edge_copy = std::holds_alternative<ExpressionStmt>(first.statement) &&
              std::holds_alternative<EdgeOrigin>(tree.origins[first.origin.value]) &&
              std::holds_alternative<BreakStmt>(second.statement);
          // A structured branch can own the same Phi copy. Moving it after
          // the following observation loses the original edge's value order.
          const bool structured_copy = std::holds_alternative<IfStmt>(first.statement) &&
              std::holds_alternative<ExpressionStmt>(second.statement);
          if (!edge_copy && !structured_copy) continue;
          auto bad=tree;std::swap(bad.children[block->first_child+i-1],bad.children[block->first_child+i]);
          test::Check(!valid(bad));reordered=true;
        }
      test::Check(reordered);
    }
    std::ostringstream output;const auto printed=PrintFunctionTree(tree,output);test::Check(std::holds_alternative<PrintedFunction>(printed));
    std::ostringstream positions;tools::WriteTreePositions(positions,tree,std::get<PrintedFunction>(printed));
    const auto locations=nlohmann::json::parse(positions.str());test::Check(locations.contains("origins"));
    bool region_origin=false;
    for(const auto& origin:locations["origins"])if(origin["kind"]=="forward_region") {
      test::Check(origin.contains("entry") && origin.contains("target"));region_origin=true;
    }
    test::Check(region_origin);
    std::cout<<nlohmann::json{{"source",output.str()},{"copies",copies},{"split",split},{"phi",phi},{"cell",cell},{"loop",loop}}<<'\n';
  }
  test::Check(checked_transfer && checked_structured_branch);
}
