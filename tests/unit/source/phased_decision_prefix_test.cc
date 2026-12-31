// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/object_descriptor_file.h"
#include "abcd/analysis/exception_captures.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/exception_copy_emission.h"
#include "../../../src/source/class_key_operands.h"
#include "../../../src/source/phase_evaluation.h"
#include "../../../src/source/class_key_operands.h"
#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/logical_regions.h"
#include "../../../src/source/tree_checks.h"
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/source_variables.h"
#include "../../support/analysis/ssa_fixture.h"
#include <iostream>
#include <string_view>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
using test::Check;
namespace {
template<class T, class V> T Take(V v, std::source_location at = std::source_location::current()) {
  if (!std::holds_alternative<T>(v)) {
    std::cerr << at.line() << " variant " << v.index() << '\n';
    std::visit([](const auto& x) { if constexpr (requires { x.kind; }) std::cerr << unsigned(x.kind) << '\n'; }, v);
    std::abort();
  }
  return std::get<T>(std::move(v));
}
abc::MethodBody Body(unsigned count, bool copies, bool split, bool reverse, unsigned saved, bool statement, bool boolean_prefix=false) {
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](abc::Opcode op) {
    if(boolean_prefix && (op==abc::Opcode::kISTRUE || op==abc::Opcode::kISFALSE)) {
      const auto runtime=op==abc::Opcode::kISTRUE?abc::Opcode::kCALLRUNTIME_ISTRUE_PREF_IMM8:abc::Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8;
      const auto encoded=static_cast<std::uint16_t>(runtime);
      bytes.push_back(static_cast<std::uint8_t>(encoded));bytes.push_back(static_cast<std::uint8_t>(encoded>>8));bytes.push_back(0);
    } else bytes.push_back(static_cast<std::uint8_t>(op));
  };
  const auto load = [&](unsigned r) { emit(abc::Opcode::kLDA_V8); bytes.push_back(r); };
  const auto read = [&](unsigned name) { load(3); emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16); bytes.insert(bytes.end(), {0, static_cast<std::uint8_t>(name), 0}); };
  const auto jump = [&](abc::Opcode op) { auto pc = bytes.size(); emit(op); bytes.push_back(0); return pc; };
  const auto patch = [&](std::size_t pc) { Check(bytes.size() - pc < 128); bytes[pc + 1] = bytes.size() - pc; };
  for (unsigned i = 0; i < count; ++i) {
    if (count > 1 || boolean_prefix) {
      // Scale the retained boolean-selection prefix itself, rather than the
      // unrelated call-reference machinery of the effect-rich unit fixture.
      load(3); emit(abc::Opcode::kISTRUE);
      const auto shared = jump(abc::Opcode::kJNEZ_IMM8);
      if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}
      if(boolean_prefix){emit(abc::Opcode::kLDLEXVAR_IMM4_IMM4);bytes.push_back(0);}else read(1);
      if(copies){emit(abc::Opcode::kSTA_V8);bytes.push_back(saved);load(saved);}
      emit(abc::Opcode::kISTRUE);
      if(boolean_prefix){emit(abc::Opcode::kSTA_V8);bytes.push_back(saved);read(2);load(saved);}
      const auto no = jump(abc::Opcode::kJEQZ_IMM8);
      emit(abc::Opcode::kLDTRUE); const auto join = jump(abc::Opcode::kJMP_IMM8);
      patch(no); emit(abc::Opcode::kLDFALSE); patch(join);
      emit(abc::Opcode::kISFALSE); const auto yes = jump(reverse?abc::Opcode::kJNEZ_IMM8:abc::Opcode::kJEQZ_IMM8);
      const auto end = jump(abc::Opcode::kJMP_IMM8);
      patch(shared); patch(yes); read(5); patch(end);
      continue;
    }
    read(0); emit(abc::Opcode::kISTRUE);
    const auto shared = jump(reverse ? abc::Opcode::kJEQZ_IMM8 : abc::Opcode::kJNEZ_IMM8);
    if (split) { emit(abc::Opcode::kJMP_IMM8); bytes.push_back(2); }
    if (statement) emit(abc::Opcode::kDEBUGGER);
    read(1); emit(abc::Opcode::kISTRUE);
    const auto alternate = jump(abc::Opcode::kJEQZ_IMM8);
    read(2); const auto merge = jump(abc::Opcode::kJMP_IMM8);
    patch(alternate); read(3); patch(merge);
    emit(abc::Opcode::kSTA_V8); bytes.push_back(saved);
    if (copies) { emit(abc::Opcode::kMOV_V8_V8); bytes.insert(bytes.end(), {2, static_cast<std::uint8_t>(saved)}); load(2); emit(abc::Opcode::kSTA_V8); bytes.push_back(saved); }
    read(4); emit(abc::Opcode::kSTRICTEQ_IMM8_V8); bytes.insert(bytes.end(), {0, static_cast<std::uint8_t>(saved)});
    const auto yes = jump(abc::Opcode::kJNEZ_IMM8);
    read(6); emit(abc::Opcode::kCALLTHIS0_IMM8_V8); bytes.insert(bytes.end(), {0, 3});
    const auto end = jump(abc::Opcode::kJMP_IMM8);
    patch(shared); patch(yes); read(5); emit(abc::Opcode::kCALLTHIS0_IMM8_V8); bytes.insert(bytes.end(), {0, 3});
    patch(end); read(7);
  }
  emit(abc::Opcode::kRETURN);
  const auto handler_pc = static_cast<std::uint32_t>(bytes.size()); emit(abc::Opcode::kRETURN);
  auto body = test::Body(bytes);
  abc::TryRegion region; region.offset={0}; region.length=handler_pc; region.handler_count=1;
  abc::CatchHandler handler; handler.offset={handler_pc}; handler.length=1;
  body.tries.push_back(region); body.handlers.push_back(handler); return body;
}
std::uint64_t StagedDecision(unsigned count, bool copies, bool split, unsigned saved, bool multiple = false, bool nested = false, bool single = false) {
  const bool local_condition = single && !nested;
  std::vector<std::uint8_t> bytes;
  const auto emit=[&](abc::Opcode op){bytes.push_back(static_cast<std::uint8_t>(op));};
  const auto load=[&](unsigned r){emit(abc::Opcode::kLDA_V8);bytes.push_back(r);};
  const auto store=[&](unsigned r){emit(abc::Opcode::kSTA_V8);bytes.push_back(r);};
  const auto read=[&](unsigned name){emit(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);bytes.insert(bytes.end(),{0,static_cast<std::uint8_t>(name),0});};
  emit(abc::Opcode::kLDAI_IMM32);bytes.insert(bytes.end(),{0,0,0,0});store(saved);
  if(multiple)store(1-saved);
  const auto begin=static_cast<std::uint32_t>(bytes.size());
  for(unsigned i=0;i<count;++i) {
    load(3);read(0);store(saved);
    if(multiple){load(3);read(6);store(1-saved);}
    load(3);read(1);emit(abc::Opcode::kISTRUE);
    const auto branch=bytes.size();emit(abc::Opcode::kJEQZ_IMM8);bytes.push_back(0);
    if(split){emit(abc::Opcode::kJMP_IMM8);bytes.push_back(2);}
    load(3);read(2);
    if(copies){store(2);load(2);}
    if (!local_condition) read(3);
    if(nested) {
      store(2); emit(abc::Opcode::kISTRUE);
      const auto selected=bytes.size();emit(abc::Opcode::kJNEZ_IMM8);bytes.push_back(0);
      load(3);read(6);if(!single)read(3);store(2);
      bytes[selected+1]=bytes.size()-selected;load(2);
    }
    emit(abc::Opcode::kISTRUE);
    const auto second=bytes.size();emit(abc::Opcode::kJEQZ_IMM8);bytes.push_back(0);
    load(3);read(4);
    const auto end=bytes.size();emit(abc::Opcode::kJMP_IMM8);bytes.push_back(0);
    Check(bytes.size()-branch<128);bytes[branch+1]=bytes.size()-branch;bytes[second+1]=bytes.size()-second;
    load(3);read(5);bytes[end+1]=bytes.size()-end;
  }
  load(saved);emit(abc::Opcode::kRETURN);
  const auto handler_pc=static_cast<std::uint32_t>(bytes.size());
  if(multiple){load(1-saved);read(7);}
  load(saved);emit(abc::Opcode::kRETURN);
  auto body=test::Body(bytes);
  abc::TryRegion region;region.offset={begin};region.length=handler_pc-begin;region.handler_count=1;
  abc::CatchHandler handler;handler.offset={handler_pc};handler.length=static_cast<std::uint32_t>(bytes.size())-handler_pc;
  body.tries.push_back(region);body.handlers.push_back(handler);
  const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(3, 1, {}));
  RouteInputIdentity identity; identity.profile = abc::ProfileId::kDynamic1206;
  const auto flow=Take<ExceptionFlow>(BuildExceptionFlow(body,identity.profile,frame.registers));
  const auto ssa=Take<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  const auto environments=Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  std::vector<EntryValueFact> entries;
  for(std::size_t i=0;i<ssa.Values().size();++i) {
    const auto& value=ssa.Values()[i];const auto* reg=std::get_if<abc::RegisterId>(&value.slot);
    if(std::holds_alternative<MethodEntry>(value.origin)&&reg&&reg->value>=frame.locals)
      entries.push_back({{static_cast<std::uint32_t>(i)},ValueKinds::Language()});
  }

  const auto values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,
      PendingExceptionValues::kLanguage,{}, {},CallResultValues::kLanguage));
  const auto proof=Take<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,environments,values));
  const PhasedValueInput input{flow,ssa,environments,values,proof,frame};
  const auto graph=Take<ValueProgram>(ImportPhasedValues(input));
  auto evaluation=Take<EvaluationPlan>(BuildPhasedEvaluationPlan(graph));
  evaluation.exception_stage_domain=ExceptionStageDomain::kUniform;
  Take<PhaseEvaluationCost>(BuildPhaseExpressions(graph, evaluation, ClassKeyOperands(graph, evaluation)));
  evaluation.exception_emission=BuildExceptionCopyEmission(graph,evaluation);
  const auto regions=Take<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=Take<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));
  const ExceptionTreeInput exceptions{body,input,regions,control};

  FunctionSyntax syntax{};syntax.identity=identity;syntax.callable=CallableKind::kFunction;
  syntax.strictness=Strictness::kStrict;syntax.names={u"start",u"flag",u"left",u"q",u"yes",u"no",u"other",u"probe"};syntax.parameters.resize(1);
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for(std::size_t i=0;i<graph.ops.size();++i)if(const auto* read=std::get_if<ValueNamedRead>(&graph.ops[i].operation))constants[i]=NameId{read->name.value};
  const ExpressionConstants resolved{constants,syntax.names.size(),0};
  const auto draft=Take<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(graph,exceptions,evaluation,syntax,resolved));
  const auto semantics=Take<TreeSemantics>(VerifyExceptionTreeSemantics(graph,exceptions,evaluation,draft.tree,resolved));
  if(single && nested)Check(std::any_of(semantics.flow.copies.begin(),semantics.flow.copies.end(),
      [](const auto& copies){return copies.embedded_stage;}));
  // This fixture constructs the evaluation proof directly to isolate fresh
  // TreeFlow consumption. Full variable recovery is exercised by SDK fixtures;
  // this synthetic retained-cell schedule still exposes a downstream gap.
  std::vector<std::uint8_t> staged(draft.tree.expressions.size());
  for(const auto expression:semantics.flow.shared_stages)staged[expression.value]=1;
  for (std::size_t bundle = 0; bundle < semantics.flow.copies.size(); ++bundle) {
    const auto& copies = semantics.flow.copies[bundle];
    if (copies.embedded_stage || (local_condition &&
        std::holds_alternative<ThrowCopies>(evaluation.exceptions->placements[bundle])))
      for (const auto expression : copies.expressions) staged[expression.value] = 1;
  }
  unsigned prefixes=0,hoisted_count=0,foreign_edge_count=0;
  for(std::size_t i=0;i<draft.tree.expressions.size();++i) {
    const auto* sequence=std::get_if<SequenceExpr>(&draft.tree.expressions[i].expression);
    if(!sequence || !staged[sequence->left.value])continue;
    ++prefixes;
    if(count==1) {
      auto wrong=draft.tree;auto& comma=std::get<SequenceExpr>(wrong.expressions[i].expression);std::swap(comma.left,comma.right);
      Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph,exceptions,evaluation,wrong,resolved)));
      const auto origin = draft.tree.expressions[sequence->left.value].origin;
      if (const auto* edge = std::get_if<EdgeOrigin>(&draft.tree.origins[origin.value])) {
        for (const auto& placement : evaluation.exceptions->placements) {
          const auto* other = std::get_if<ThrowCopies>(&placement);
          if (!other || other->edge == edge->edge) continue;
          wrong = draft.tree;
          wrong.expressions[sequence->left.value].origin = {
              static_cast<std::uint32_t>(wrong.origins.size())};
          wrong.origins.push_back(EdgeOrigin{other->edge});
          Check(!std::holds_alternative<TreeSemantics>(
              VerifyExceptionTreeSemantics(graph, exceptions, evaluation, wrong, resolved)));
          ++foreign_edge_count;
          break;
        }
      }
      if(nested && !semantics.flow.staged_values.empty() && semantics.flow.staged_values[i]) {
        wrong=draft.tree;
        const auto saved_value=std::get<AssignmentExpr>(wrong.expressions[sequence->left.value].expression).value;
        wrong.expressions[saved_value.value].expression=SymbolExpr{wrong.parameters.front().symbol};
        Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph,exceptions,evaluation,wrong,resolved)));
      }
      // Preserve every occurrence but execute the save before the short circuit.
      bool hoisted=false;
      for(std::size_t j=0;j<draft.tree.expressions.size();++j) {
        const auto* logical=std::get_if<LogicalExpr>(&draft.tree.expressions[j].expression);
        if(!logical || logical->right!=ExprId{static_cast<std::uint32_t>(i)})continue;
        wrong=draft.tree;
        wrong.expressions[i].expression=LogicalExpr{logical->operation,logical->left,sequence->right};
        wrong.expressions[j].expression=SequenceExpr{sequence->left,ExprId{static_cast<std::uint32_t>(i)}};
        Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph,exceptions,evaluation,wrong,resolved)));hoisted=true;
      }
      hoisted_count+=hoisted;
    }
  }
  if(nested) {
    Check(prefixes>count*(multiple?2U:1U));
    Check(std::count_if(semantics.flow.staged_values.begin(),semantics.flow.staged_values.end(),[](const auto& value){return value.has_value();})>=count);
  } else Check(prefixes==count*(multiple?2U:1U));
  if(count==1)Check(hoisted_count!=0 && foreign_edge_count!=0);
  if(count==1 && (multiple || (!copies && !split && saved==0))) {
    const auto build=[&](){return BuildExceptionFunctionDraft(graph,exceptions,evaluation,syntax,resolved);};
    Take<ExceptionFunctionDraft>(build());
    Take<ExceptionFunctionDraft>(build());
  }
  return draft.tree.operations.size();
}
void CheckProtectedEntry(const ExceptionTreeInput& exceptions) {
  const auto& original = exceptions.regions.regions.front();
  const auto wrapper = exceptions.control.regions.front()->wrapper;
  Check(ExceptionNodeBlock(exceptions, {wrapper.value}) == original.body);
  Check(ExceptionNodeBlock(exceptions, {wrapper.value}) != original.handler);
  auto changed = exceptions.control;
  const ExceptionTreeInput changed_input{exceptions.body, exceptions.input, exceptions.regions, changed};
  changed.units[wrapper.value] = TryExitUnit{TryId{0}, CatchPart::kProtected, EdgeId{0}, original.body};
  Check(!ExceptionNodeBlock(changed_input, {wrapper.value}));
  changed.units[wrapper.value] = TryControlUnit{TryId{static_cast<std::uint32_t>(exceptions.regions.regions.size())}};
  Check(!ExceptionNodeBlock(changed_input, {wrapper.value}));
}
void AccessorDecision(bool member_call) {
  // The getter is installed while evaluating the lazy operand of a branch
  // inside a try. Neither the getter nor its installation is an eager root.
  using O = abc::Opcode;
  constexpr std::uint8_t home = 0, key = 1, getter = 2, setter = 3, callee = 4, input_reg = 5;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](O op) { bytes.push_back(static_cast<std::uint8_t>(op)); };
  const auto load = [&](std::uint8_t r) { emit(O::kLDA_V8); bytes.push_back(r); };
  const auto save = [&](std::uint8_t r) { emit(O::kSTA_V8); bytes.push_back(r); };
  const auto branch = [&] {
    emit(O::kISTRUE);
    const auto at = bytes.size();
    emit(O::kJEQZ_IMM8); bytes.push_back(0);
    return at;
  };
  load(input_reg);
  const auto first = branch();
  if (member_call) {
    load(input_reg); emit(O::kLDOBJBYNAME_IMM8_ID16); bytes.insert(bytes.end(), {0,1,0}); save(callee);
  }
  emit(O::kCREATEEMPTYOBJECT); save(home);
  emit(O::kLDA_STR_ID16); bytes.insert(bytes.end(), {1,0}); save(key);
  load(home); emit(O::kDEFINEMETHOD_IMM8_ID16_IMM8);
  bytes.insert(bytes.end(), {0,2,0,0}); save(getter);
  emit(O::kLDUNDEFINED); save(setter);
  emit(O::kLDFALSE); emit(O::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8);
  bytes.insert(bytes.end(), {home,key,getter,setter});
  if (member_call) {
    load(input_reg); emit(O::kSTOWNBYNAME_IMM8_ID16_V8); bytes.insert(bytes.end(), {0,3,0,home});
    load(callee); emit(O::kCALLTHIS1_IMM8_V8_V8); bytes.insert(bytes.end(), {0,input_reg,home});
  } else {
    load(input_reg); emit(O::kCALLARG1_IMM8_V8); bytes.insert(bytes.end(), {0,home});
  }
  const auto second = branch();
  emit(O::kLDTRUE); emit(O::kRETURN);
  bytes[first + 1] = static_cast<std::uint8_t>(bytes.size() - first);
  bytes[second + 1] = static_cast<std::uint8_t>(bytes.size() - second);
  emit(O::kLDFALSE); emit(O::kRETURN);
  const auto handler = static_cast<std::uint32_t>(bytes.size());
  emit(O::kRETURN);
  auto body = test::Body(bytes);
  body.tries.push_back({{0}, handler, 0, 1});
  body.handlers.push_back({{}, {handler}, 1});
  const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(input_reg, 1, {}));
  RouteInputIdentity identity; identity.profile = abc::ProfileId::kDynamic1206;
  const auto flow=Take<ExceptionFlow>(BuildExceptionFlow(body,identity.profile,frame.registers));
  const auto ssa=Take<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  const auto environments=Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures=Take<ExceptionCaptures>(PlanExceptionCaptures(flow,environments));
  std::vector<EntryValueFact> entries;
  for(std::size_t i=0;i<ssa.Values().size();++i) {
    const auto& value=ssa.Values()[i];const auto* reg=std::get_if<abc::RegisterId>(&value.slot);
    if(std::holds_alternative<MethodEntry>(value.origin)&&reg&&reg->value>=frame.locals)
      entries.push_back({{static_cast<std::uint32_t>(i)},ValueKinds::Language()});
  }

  const auto values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,
      PendingExceptionValues::kLanguage,captures.loads, {},CallResultValues::kLanguage));
  const auto proof=Take<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,environments,values));
  const PhasedValueInput input{flow,ssa,environments,values,proof,frame};
  const auto graph=Take<ValueProgram>(ImportPhasedValues(input));
  ObjectDescriptorPlan plan;
  plan.revision = graph.revision;
  plan.cfg_revision = graph.cfg_revision;
  plan.sites = Take<MemberDefinitionSites>(FindMemberDefinitions(graph, DefinitionReceiver::kObject)).sites;
  Check(plan.sites.size() == 1);
  const auto& site = plan.sites.front();
  const auto member = std::get<AccessorDefinition>(site.members);
  Check(member.getter.has_value());
  plan.projection = Take<MemberDefinitionProjection>(ProjectObjectDefinitions(graph, plan.sites));
  plan.buffers.push_back({site.creation, {}});
  const ObjectDescriptorUpdate update{site.creation, u"value", site.order, member};
  plan.state = Take<ObjectDescriptorState>(FoldObjectDescriptors({&update, 1}));
  plan.property_order = Take<ObjectPropertyOrder>(OrderObjectProperties(plan.state));
  const FunctionBinding binding{*member.getter, {1}};
  const auto regions = Take<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto control = Take<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
  const ExceptionTreeInput exceptions{body, input, regions, control};
  auto evaluation = Take<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, IncomingCells::kReject,
      {&binding, 1}, {}, {}, {}, ClosureWrites::kLanguage, {}, {}, nullptr, nullptr, {}, {}, plan.sites, {},
      PhaseSelectionDomain{control}, EvaluationPlan::CellCoverage::kAccesses, ReceiverUses::kMemberReference, &regions.layout));
  FunctionSyntax syntax{};
  syntax.identity = identity;
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"value", u"data"};
  syntax.texts = {u"value"};
  syntax.parameters.resize(1);
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{0};
    if (std::holds_alternative<ValueOwnWrite>(graph.ops[i].operation)) constants[i] = NameId{1};
    if (std::holds_alternative<ValueString>(graph.ops[i].operation)) constants[i] = TextId{0};
  }
  const NameId name{0};
  ExpressionConstants resolved{constants, 2, 1};
  resolved.object_descriptors = &plan;
  resolved.object_keys = {&name, 1};
  const auto draft = Take<ExceptionFunctionDraft>(
      BuildExceptionFunctionDraft(graph, exceptions, evaluation, syntax, resolved));
  const auto verified = Take<TreeSemantics>(
      VerifyExceptionTreeSemantics(graph, exceptions, evaluation, draft.tree, resolved));
  Check(evaluation.operations[site.creation.value].kind ==
      (member_call ? EvaluationKind::kInline : EvaluationKind::kRoot));
  Check(verified.flow.expressions[member.getter->value].has_value());
  auto wrong = draft.tree;
  const auto at = std::find_if(wrong.operations.begin(), wrong.operations.end(),
      [&](const auto& placement) { return placement.operation == *member.getter; });
  Check(at != wrong.operations.end() && std::holds_alternative<AnchorId>(at->node));
  at->node = *verified.flow.expressions[member.getter->value];
  Check(!std::holds_alternative<TreeSemantics>(
      VerifyExceptionTreeSemantics(graph, exceptions, evaluation, wrong, resolved)));
}

enum class DecisionCheck { kComplete, kProtectedEntry, kStorage };
std::pair<std::uint64_t, std::size_t> Run(unsigned count, bool copies = false, bool split = false, bool reverse = false, unsigned saved = 0, bool statement = false, bool boolean_prefix=false, DecisionCheck check=DecisionCheck::kComplete) {
  const auto body = Body(count, copies, split, reverse, saved, statement,boolean_prefix);
  const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(3, 1, {}));
  RouteInputIdentity identity; identity.profile = abc::ProfileId::kDynamic1206;
  const auto flow=Take<ExceptionFlow>(BuildExceptionFlow(body,identity.profile,frame.registers));
  const auto ssa=Take<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers));
  const auto environments=Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures=Take<ExceptionCaptures>(PlanExceptionCaptures(flow,environments));
  std::vector<EntryValueFact> entries;
  for(std::size_t i=0;i<ssa.Values().size();++i) {
    const auto& value=ssa.Values()[i];const auto* reg=std::get_if<abc::RegisterId>(&value.slot);
    if(std::holds_alternative<MethodEntry>(value.origin)&&reg&&reg->value>=frame.locals)
      entries.push_back({{static_cast<std::uint32_t>(i)},ValueKinds::Language()});
  }

  const auto values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,
      PendingExceptionValues::kLanguage,captures.loads, {},CallResultValues::kLanguage));
  const auto proof=Take<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,environments,values));
  const PhasedValueInput input{flow,ssa,environments,values,proof,frame};
  const auto graph=Take<ValueProgram>(ImportPhasedValues(input));
  const auto evaluation=Take<EvaluationPlan>(BuildPhasedEvaluationPlan(graph,boolean_prefix?IncomingCells::kConditional:IncomingCells::kReject));
  const auto regions=Take<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=Take<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));
  const ExceptionTreeInput exceptions{body,input,regions,control};
  if (check == DecisionCheck::kProtectedEntry) {
    CheckProtectedEntry(exceptions);
    return {};
  }
  const auto legacy=FindSelectionExpressions(graph,control.skeleton,evaluation);
  const auto projected=FindSelectionExpressions(graph,control.skeleton,evaluation,&exceptions);
  Check(legacy.size()==projected.size());
  for(std::size_t i=0;i<legacy.size();++i) {
    Check(legacy[i].branch==projected[i].branch && legacy[i].header==projected[i].header &&
        legacy[i].join==projected[i].join && legacy[i].keep_path==projected[i].keep_path &&
        legacy[i].evaluate_path==projected[i].evaluate_path && legacy[i].condition_blocks==projected[i].condition_blocks);
  }

  FunctionSyntax syntax{}; syntax.identity = identity; syntax.method = {100}; syntax.owner = {0};
  syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
  syntax.names = {u"o", u"first", u"flag", u"left", u"right", u"test", u"yes", u"no", u"later"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  if(boolean_prefix){syntax.names.push_back(u"captured");syntax.captures.push_back({CellId{0},{{1},{0}},{9}});}
  std::vector<ExpressionConstant> constants(graph.ops.size());
  for (std::size_t i = 0; i < graph.ops.size(); ++i) if (const auto* r = std::get_if<ValueNamedRead>(&graph.ops[i].operation)) constants[i] = NameId{r->name.value + 1};
  const ExpressionConstants resolved{constants, syntax.names.size(), 0};
  const auto build = [&]() { return BuildExceptionFunctionDraft(graph, exceptions, evaluation, syntax, resolved); };
  const auto built = Take<ExceptionFunctionDraft>(build());
  const auto verified = Take<TreeSemantics>(VerifyExceptionTreeSemantics(graph, exceptions, evaluation, built.tree, resolved));
  if (check == DecisionCheck::kStorage) {
    Check(std::any_of(verified.flow.conditional_operations.begin(), verified.flow.conditional_operations.end(),
        [](auto operation) { return operation != 0; }));
    Check(verified.flow.logical_operations.empty() && verified.flow.selection_truths.empty());
    Check(verified.flow.initializers.empty());
    return {};
  }
  const auto retained_decision = [&](const auto& placement) {
    const auto operation = placement.operation.value;
    const auto* expression = std::get_if<ExprId>(&placement.node);
    if (!expression || !std::holds_alternative<ValueBranch>(graph.ops[operation].operation)) return false;
    const auto& node = built.tree.expressions[expression->value].expression;
    const auto kind = evaluation.operations[operation].kind;
    if (kind == EvaluationKind::kRoot) return std::holds_alternative<AssignmentExpr>(node);
    return kind == EvaluationKind::kLogicalValue &&
        !verified.flow.conditional_operations.empty() && verified.flow.conditional_operations[operation] &&
        verified.flow.expressions[operation] == *expression && std::holds_alternative<ConditionalExpr>(node);
  };
  Check(std::ranges::count_if(built.tree.operations, retained_decision) == count);
  if (count == 1) {
    Check(built.flow && built.flow->original);
    const auto& original = *built.flow->original;
    // Recovery accepts an already checked immutable tree; structural/edge
    // mutations must fail TreeFlow before reaching that API, below.
    Take<SourceVariables>(PrepareSourceVariables(built.tree, &original));
    auto stale = original; ++stale.cfg_revision.value;
    Check(std::get<TreeStructureError>(PrepareSourceVariables(built.tree, &stale)) == TreeStructureError::kOwnership);
    unsigned changed = 0;
    for (std::size_t i = 0; i < built.tree.expressions.size(); ++i) if (std::holds_alternative<ConditionalExpr>(built.tree.expressions[i].expression)) {
      auto bad = built.tree; auto& choice = std::get<ConditionalExpr>(bad.expressions[i].expression);
      std::swap(choice.consequent, choice.alternate);
      Check(!std::holds_alternative<TreeStructureError>(VerifyTreeStructure(bad)));
      Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph, exceptions, evaluation, bad, resolved)));
      ++changed;
    }
    Check(changed != 0);
    // Changing an original exception edge must not be hidden by the selected
    // prefix's comma representation or by the builder's preverified control.
    auto wrong = graph;
    const auto thrown = std::find_if(wrong.edges.begin(),wrong.edges.end(),[](const auto& e){return e.kind==FlowEdgeKind::kException;});
    Check(thrown!=wrong.edges.end()); thrown->target=wrong.ops.front().block;
    Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(wrong,exceptions,evaluation,built.tree,resolved)));
    // Moving the selection relative to surrounding roots changes the event
    // order even if its operands and its phi destination are unchanged.
    unsigned moved=0;
    for (std::size_t i=0;i<built.tree.expressions.size();++i) {
      const auto* sequence=std::get_if<SequenceExpr>(&built.tree.expressions[i].expression);
      if(!sequence)continue;
      auto bad=built.tree;
      auto& swapped=std::get<SequenceExpr>(bad.expressions[i].expression);
      std::swap(swapped.left,swapped.right);
      Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph,exceptions,evaluation,bad,resolved)));
      ++moved;
    }
    Check(moved!=0);
    // Missing/duplicated original event placements must not be excused by the
    // selected region's prefix role (the independent coverage check owns this).
    const auto retained = std::ranges::find_if(built.tree.operations, retained_decision);
    Check(retained != built.tree.operations.end());
    auto missing = built.tree; missing.operations.erase(missing.operations.begin() + (retained - built.tree.operations.begin()));
    Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph, exceptions, evaluation, missing, resolved)));
    auto duplicate = built.tree; duplicate.operations.push_back(*retained);
    Check(!std::holds_alternative<TreeSemantics>(VerifyExceptionTreeSemantics(graph, exceptions, evaluation, duplicate, resolved)));
  }
  return {built.tree.operations.size(), built.tree.expressions.size()};
}
}
int main(int argc,char** argv) {
  if (argc == 1) {
    AccessorDecision(true);
    AccessorDecision(false);
  }
  if (argc == 2 && std::string_view{argv[1]} == "--protected-entry") {
    Run(1, false, false, false, 0, false, true, DecisionCheck::kProtectedEntry);
    return 0;
  }
  if (argc == 2 && std::string_view{argv[1]} == "--verified-columns") {
    for (bool copies : {false, true}) for (bool split : {false, true})
      for (bool reverse : {false, true}) for (unsigned saved : {0U, 1U})
        Run(1, copies, split, reverse, saved, false, true, DecisionCheck::kStorage);
    for (const unsigned count : {200U, 201U, 400U, 800U})
      Run(count, false, false, false, 0, false, false, DecisionCheck::kStorage);
    return 0;
  }
  if (argc == 2 && std::string_view{argv[1]} == "--stages-only") {
    for (bool copies : {false, true}) for (bool split : {false, true})
      for (unsigned saved : {0U, 1U}) {
        StagedDecision(1, copies, split, saved, true, false, true);
        StagedDecision(1, copies, split, saved, false, true, true);
      }
    StagedDecision(1, true, true, 1, true, true);
    return 0;
  }
  for(bool copies:{false,true})for(bool split:{false,true})for(bool reverse:{false,true})for(unsigned saved:{0U,1U})Run(1,copies,split,reverse,saved,false,true);
  if(argc>2)return 0;
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned saved:{0U,1U})
    StagedDecision(1,copies,split,saved,true,false,true);
  std::uint64_t condition_work = 0;
  for (unsigned count : {200U, 201U, 400U, 800U}) {
    const auto work = StagedDecision(count, false, false, 0, false, false, true);
    if (condition_work) Check(work < 3 * condition_work);
    condition_work = work;
    std::cout << count << " local condition stage work=" << work << '\n';
  }
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned saved:{0U,1U})StagedDecision(1,copies,split,saved,false,true,true);
  std::uint64_t local_work=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    const auto work=StagedDecision(count,false,false,0,false,true,true);
    if(count>=400)Check(work<3*local_work);local_work=work;
    std::cout<<count<<" local stage work="<<work<<'\n';
  }
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned saved:{0U,1U})StagedDecision(1,copies,split,saved,false,true);
  for(unsigned count:{1U,200U,201U})StagedDecision(count,true,true,1,true,true);
  std::uint64_t nested_work=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    const auto work=StagedDecision(count,false,false,0,false,true);
    if(count>=400)Check(work<3*nested_work);nested_work=work;
    std::cout<<count<<" nested stage work="<<work<<'\n';
  }
  for(bool copies:{false,true})for(bool split:{false,true})for(unsigned saved:{0U,1U})StagedDecision(1,copies,split,saved);
  for(unsigned count:{1U,200U,201U})StagedDecision(count,true,true,1,true);
  std::uint64_t previous_stage_work=0;
  for(unsigned count:{200U,201U,400U,800U}) {
    const auto work=StagedDecision(count,false,false,0);
    if(previous_stage_work)Check(work<3*previous_stage_work);
    previous_stage_work=work;std::cout<<count<<" stage work="<<work<<'\n';
  }
  if(argc>1)return 0;
  for (bool copies : {false, true}) for (bool split : {false, true}) for (bool reverse : {false, true}) for (unsigned saved : {0U, 1U}) Run(1, copies, split, reverse, saved);
  std::pair<std::uint64_t, std::size_t> previous{};
  for (unsigned n : {200, 201, 400, 800}) {
    const auto cost = Run(n); if (previous.first) Check(cost.first < 3 * previous.first && cost.second < 3 * previous.second);
    previous = cost; std::cout << n << " work=" << cost.first << " bytes=" << cost.second << '\n';
  }
}
