// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/phased_body.h"
#include "../../support/analysis/ssa_fixture.h"
#include "../../../src/source/family_route_failure.h"
#include "../../../src/source/tree_failure_json.h"
#include "../../../src/source/tree_print_failure_json.h"
#include "../../../src/source/tree_print_trace.h"
#include "../../../tools/record_failure_json.h"
#include <cstdlib>
#include <iostream>
#include <source_location>
using namespace abcd;
using namespace abcd::source;
namespace {
void Check(bool v, std::source_location at = std::source_location::current()) {
  if (!v) { std::cerr << "tree_failure_test:" << at.line() << '\n'; std::abort(); }
}
MethodRouteReceipt Receipt(RouteFailure failure) {
  MethodRouteReceipt r;
  r.identity.file_size=4096; r.identity.file_hash.bytes[0]=1;
  r.identity.abc_version={{12,0,6,0}}; r.identity.profile=abc::ProfileId::kDynamic1206;
  r.method=abc::EntityOffset{777}; r.record=abc::EntityOffset{111};
  r.route=SourceRoute::kValueTree;
  r.stage=failure.reason==ValueRouteError::kPrintStage ? SourceStage::kTreeVerified : SourceStage::kValuesVerified;
  r.work_revision=0; r.coverage=Coverage::kUnsupported;
  r.failure=failure; return r;
}
void RoundTrip(const RouteFailure& failure) {
  auto encoded=SerializeRouteReceipt(Receipt(failure));
  Check(std::holds_alternative<std::string>(encoded));
  auto decoded=ParseRouteReceipt(std::get<std::string>(encoded));
  Check(std::holds_alternative<MethodRouteReceipt>(decoded));
  const auto& actual=*std::get<MethodRouteReceipt>(decoded).failure;
  Check(actual.tree==failure.tree);
  Check(actual.evaluation==failure.evaluation);
  if (failure.printing) {
    Check(actual.printing.has_value());
    Check(TreePrintFailureJson(*actual.printing)==TreePrintFailureJson(*failure.printing));
  }
  Check(actual.pc==failure.pc && actual.working_pc==failure.working_pc && actual.method==failure.method);
  if(failure.deferred) Check(DeferredCellJson(*actual.deferred)==DeferredCellJson(*failure.deferred));
  Check(actual.causes.count==failure.causes.count);
  nlohmann::json routed; tools::DescribeRecordFailure(RouteRefusal{failure},routed);
  RecordProgramFailure entry{RecordProgramError::kFunction, failure.pc};
  entry.evaluation=failure.evaluation;entry.tree=failure.tree;entry.deferred=failure.deferred;entry.causes=failure.causes;
  entry.printing=failure.printing;
  entry.method=failure.method;entry.working_pc=failure.working_pc;
  nlohmann::json recorded; tools::DescribeRecordFailure(entry,recorded);
  if(failure.evaluation) Check(recorded["source_evaluation"]==routed["source_failure"]["evaluation"]);
  if(failure.tree) {
    Check(recorded["source_tree"]==routed["source_failure"]["tree"]);
    const auto parsed=ParseTreeFailure(nlohmann::json::parse(recorded["source_tree"].dump()));
    Check(parsed==failure.tree);
  }
  if(failure.deferred) Check(recorded["source_deferred"]==routed["source_failure"]["deferred"]);
  if(failure.printing) Check(recorded["source_printing"]==routed["source_failure"]["printing"]);
  Check(recorded.contains("source_pc")==failure.pc.has_value());
  Check(recorded["source_causes"]==routed["source_failure"]["causes"]);
}
void RenewalSlotLocation(bool load, bool normalized) {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  // Slot 1 exists in the parent but not in either generation of the
  // current one-slot environment. Never redirect the access to its parent.
  const std::uint8_t bytes[] = {
      byte(Op::kNEWLEXENV_IMM8), 2, byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDUNDEFINED), byte(Op::kSTLEXVAR_IMM4_IMM4), 0,
      byte(Op::kLDA_V8), 1, byte(Op::kJEQZ_IMM8), 17,
      byte(load ? Op::kLDLEXVAR_IMM4_IMM4 : Op::kSTLEXVAR_IMM4_IMM4), 0x10,
      byte(Op::kLDLEXVAR_IMM4_IMM4), 0, byte(Op::kSTA_V8), 0,
      byte(Op::kPOPLEXENV), byte(Op::kNEWLEXENV_IMM8), 1,
      byte(Op::kLDA_V8), 0, byte(Op::kSTLEXVAR_IMM4_IMM4), 0,
      byte(Op::kJMP_IMM8), static_cast<std::uint8_t>(-17), byte(Op::kRETURNUNDEFINED)};
  const auto body = test::Body(bytes);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1, 1, {}));
  RouteInputIdentity identity; identity.profile = abc::ProfileId::kDynamic1206;
  const FunctionContext context(EntryTreeContext(identity, {0}, {15}, frame, RecordEntryKind::kAsyncModule));
  std::vector<abc::CodeOffset> origins;
  if (normalized) for (const auto& site : body.instructions) origins.push_back({site.offset.value + 80});
  const auto result = PhasedBody::Build(context, body, nullptr, analysis::CapturedValues::kLanguage,
      analysis::ClosureWrites::kLanguage, {}, origins);
  const auto* failure = std::get_if<PhasedFlowFailure>(&result);
  Check(failure && failure->renewal && failure->renewal->kind == analysis::EnvironmentRenewalError::kSlotMap);
  Check(std::get<analysis::EnvironmentFlowFailure>(failure->cause).offset != failure->renewal->pc);
  Check(failure->working_pc == abc::CodeOffset{11} && failure->pc == abc::CodeOffset{normalized ? 91U : 11U});
}
}
int main() {
  RenewalSlotLocation(true, true);
  RenewalSlotLocation(false, false);
  {
    TreePrintTrace printer;
    const TreeLocation site{.method = abc::EntityOffset{7}, .operation = analysis::OpId{2},
        .edge = analysis::EdgeId{3}, .pc = abc::CodeOffset{0}, .working_pc = abc::CodeOffset{4}};
    {
      TreePrintTrace names(true);
      {
        TreePrintTrace variables(true);
        PrintObligation(TreeObligation::kCatchStaging, site, FunctionOwnerId{1});
        variables.failure.cause = TreeStructureError::kOwnership;
        variables.Propagate();
      }
      names.Propagate();
    }
    const auto failure=printer.Capture(TreePrintError::kUnsupportedContext);
    Check(failure.obligation==TreeObligation::kCatchStaging && failure.location==site &&
        failure.owner==FunctionOwnerId{1});
    auto encoded=TreePrintFailureJson(failure);
    const auto decoded=ParseTreePrintFailure(encoded);
    Check(decoded && TreePrintFailureJson(*decoded)==encoded);
    encoded["obligation"]=UINT32_MAX;
    Check(!ParseTreePrintFailure(encoded));
    const auto route=FamilyRouteFailure(failure);
    Check(route.causes.count==3 && route.causes.View().back().domain==FailureDomain<TreeObligation>());
    RoundTrip(route);
    {
      TreePrintTrace successful(true);
      Check(!successful.failure.obligation);
    }
    Check(printer.failure.obligation==TreeObligation::kCatchStaging);
  }
  static_assert(std::is_trivially_copyable_v<EvaluationFailure>);
  static_assert(static_cast<unsigned>(EvaluationError::kOwnership)==5);
  static_assert(static_cast<unsigned>(EvaluationError::kWorkLimit)==8);
  static_assert(static_cast<unsigned>(EvaluationError::kResourceLimit)==9);
  // Evaluation subanalyses retain their stable enum domain on both JSON
  // publication paths. Real PC zero, normalized PC, and absent origins differ.
  for (const EvaluationPlanCause cause : {
      EvaluationPlanCause{HoleProtocolError::kEscape},
      EvaluationPlanCause{CellEvaluationError::kInternalIdentity},
      EvaluationPlanCause{LiteralError::kDefinition},
      EvaluationPlanCause{EvaluationShapeError::kMissingShape}}) {
    EvaluationFailure f{EvaluationError::kUnsupportedOperation};
    f.evaluation.plan_cause = cause;
    f.evaluation.location.method = abc::EntityOffset{77};
    f.evaluation.location.operation = analysis::OpId{0};
    f.evaluation.location.pc = abc::CodeOffset{0};
    f.evaluation.location.working_pc = abc::CodeOffset{17};
    f.evaluation.use = analysis::UseId{0};
    RoundTrip(FamilyRouteFailure(f));
    f.evaluation.location = {}; RoundTrip(FamilyRouteFailure(f));
    for (auto kind : {EvaluationError::kResourceLimit, EvaluationError::kWorkLimit}) {
      f.kind = kind;
      const auto r = FamilyRouteFailure(f);
      RoundTrip(r);
    }
  }
  // Every obligation travels through both publication paths. Zero is a real
  // PC/ID; absence and synthetic origins must survive independently.
  for(unsigned tag=0;tag<=static_cast<unsigned>(TreeObligation::kForOfRecovery);++tag) {
    FunctionTreeFailure f{FunctionTreeError::kControl};
    f.tree=TreeFailureEvidence{static_cast<TreeObligation>(tag),{}};
    auto& loc=f.tree->location;loc.method=abc::EntityOffset{77};loc.operation=analysis::OpId{0};
    loc.block=analysis::WorkBlockId{0};loc.edge=analysis::EdgeId{0};loc.expression=ExprId{0};loc.statement=StmtId{0};
    loc.control=ControlId{0};loc.pc=abc::CodeOffset{0};loc.working_pc=abc::CodeOffset{17};
    f.tree->ownership=ExpressionOwnershipError::kMissingExpression;
    f.tree->placement=tag>=static_cast<unsigned>(TreeObligation::kForOfCorrespondence)?EvaluationKind::kForOfEvent:EvaluationKind::kCellGuard;f.tree->decision_entry=TreeLocation{};
    f.tree->expected_owner=loc;f.tree->actual_owner=TreeLocation{};
    f.cause=ControlError::kUncoveredBlock;
    auto projected=FamilyRouteFailure(f);
    Check(projected.pc==abc::CodeOffset{0} && projected.working_pc==abc::CodeOffset{17});
    Check(projected.causes.count==4 && projected.failure_class==RouteFailureClass::kUnproved);
    RoundTrip(projected);
    f.tree->location={};f.tree->location.method=abc::EntityOffset{77};
    f.tree->location.synthetic=TreeSyntheticLocation{ControlOriginKind::kTryExit,0};
    f.tree->location.control=ControlId{0};
    projected=FamilyRouteFailure(f);Check(!projected.pc && !projected.working_pc);RoundTrip(projected);
    auto forged=TreeFailureJson(*f.tree);forged["location"]["pc"]=0U;
    Check(!ParseTreeFailure(forged));
  }
  static_assert(std::is_trivially_copyable_v<TreeFailureEvidence>);
  for (unsigned tag = 0; tag <= static_cast<unsigned>(DecisionPrefixError::kStatementExpression); ++tag) {
    FunctionTreeFailure f{FunctionTreeError::kControl};
    f.tree = TreeFailureEvidence{TreeObligation::kDecisionPrefix, {}};
    f.tree->decision_prefix = static_cast<DecisionPrefixError>(tag);
    f.tree->location.method = abc::EntityOffset{77};
    f.tree->location.control = ControlId{0};
    f.tree->prefix_event = TreeLocation{};
    f.tree->prefix_event->operation = analysis::OpId{0};
    f.tree->prefix_event->pc = abc::CodeOffset{0};
    f.tree->prefix_event->working_pc = abc::CodeOffset{17};
    RoundTrip(FamilyRouteFailure(f));
    f.tree->prefix_event = TreeLocation{};
    f.tree->prefix_event->synthetic = TreeSyntheticLocation{ControlOriginKind::kTry, 0};
    RoundTrip(FamilyRouteFailure(f));
    f.tree->prefix_event.reset(); RoundTrip(FamilyRouteFailure(f));
    auto forged = TreeFailureJson(*f.tree);
    forged["decision_prefix"] = static_cast<unsigned>(DecisionPrefixError::kStatementExpression) + 1;
    Check(!ParseTreeFailure(forged));
    forged["decision_prefix"] = "prefix"; Check(!ParseTreeFailure(forged));
    for (auto kind : {FunctionTreeError::kResourceLimit, FunctionTreeError::kWorkLimit}) {
      f.kind = kind;
    }
  }
  for(auto reason:{DeferredCellError::kExternalRoot,DeferredCellError::kPhasedParent,DeferredCellError::kPlacement,DeferredCellError::kBinding}) {
    RouteFailure f{RouteFailureClass::kUnproved,ValueRouteError::kTreeStage,{}};
    f.deferred=DeferredCellEvidence{reason};auto& d=*f.deferred;
    d.creator=abc::EntityOffset{91};d.child=abc::EntityOffset{77};d.cell=CellId{0};d.requested=analysis::CaptureDomain::kGuarded;
    d.occurrence=CaptureOccurrence{0,{{0},{0}},analysis::CaptureDomain::kGuarded,CaptureOrigin{{77},abc::CodeOffset{0},abc::CodeOffset{5}}};
    d.allocation.operation=analysis::OpId{0};d.store.operation=analysis::OpId{3};d.creation.operation=analysis::OpId{1};
    RoundTrip(f);
  }
  for(unsigned tag=0;tag<=static_cast<unsigned>(EvaluationObligation::kProtocolContext);++tag) {
    EvaluationFailure f{EvaluationError::kOwnership}; auto& e=f.evaluation;
    e.obligation=static_cast<EvaluationObligation>(tag);e.location.method=abc::EntityOffset{77};
    e.location.operation=analysis::OpId{0};e.location.pc=abc::CodeOffset{0};e.location.working_pc=abc::CodeOffset{17};
    e.use=analysis::UseId{0};e.value=analysis::ValueId{0};e.expected_consumer=analysis::UseId{1};
    e.actual_consumer=analysis::UseId{2};e.placement=EvaluationKind::kInline;e.temporary=TemporaryReason::kCrossRegionValue;
    e.expected_owner=e.location;e.actual_owner=TreeLocation{};
    e.selection_exit=SelectionExitReason::kCrossBlock;e.selection_edge=analysis::EdgeId{0};
    RoundTrip(FamilyRouteFailure(f));
    e.location={};e.location.synthetic=TreeSyntheticLocation{ControlOriginKind::kTryExit,0};
    RoundTrip(FamilyRouteFailure(f));
    for(auto kind:{EvaluationError::kResourceLimit,EvaluationError::kWorkLimit}) {
      f.kind=kind;const auto route=FamilyRouteFailure(f);
      Check(route.causes.count==2);RoundTrip(route);
    }
  }
  {
    EvaluationEvidence evidence;evidence.obligation=EvaluationObligation::kProtocolEvaluationPending;
    evidence.location.method=abc::EntityOffset{77};evidence.location.operation=analysis::OpId{0};
    evidence.location.pc=abc::CodeOffset{0};evidence.location.working_pc=abc::CodeOffset{17};
    const PhasedControlFailure gated{PhasedMethodError::kEvaluation,
        EvaluationFailure{EvaluationError::kProtocolOperand,evidence},abc::EntityOffset{77},abc::CodeOffset{0},abc::CodeOffset{17}};
    const auto route=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{PhasedFileFailure{gated}}});Check(route.evaluation==evidence);
    Check(route.method==abc::EntityOffset{77} && route.pc==abc::CodeOffset{0});RoundTrip(route);
    evidence.location={};evidence.location.synthetic=TreeSyntheticLocation{ControlOriginKind::kProtocolClose,0};
    RoundTrip(FamilyRouteFailure(EvaluationFailure{EvaluationError::kProtocolOperand,evidence}));
  }
  for (const auto check : {ProtocolContextCheck::kMissingInput, ProtocolContextCheck::kMissingPlan}) {
    EvaluationFailure f{EvaluationError::kOwnership};
    f.evaluation.obligation = EvaluationObligation::kProtocolContext;
    f.evaluation.protocol_context = check;
    f.evaluation.location.method = abc::EntityOffset{77};
    f.evaluation.location.operation = analysis::OpId{0};
    f.evaluation.location.pc = abc::CodeOffset{0};
    f.evaluation.location.working_pc = abc::CodeOffset{17};
    RoundTrip(FamilyRouteFailure(f));
    f.evaluation.location = {}; RoundTrip(FamilyRouteFailure(f));
  }
  for(unsigned tag=0;tag<=static_cast<unsigned>(SnapshotCandidateReason::kConsumerPlacement);++tag) {
    EvaluationFailure f{EvaluationError::kOwnership};auto& e=f.evaluation;
    e.obligation=EvaluationObligation::kSnapshotCandidate;
    e.location.method=abc::EntityOffset{77};e.location.pc=abc::CodeOffset{0};e.location.working_pc=abc::CodeOffset{17};
    e.snapshot_candidate=SnapshotCandidateEvidence{static_cast<SnapshotCandidateReason>(tag),analysis::UseId{0},EvaluationKind::kRoot,EvaluationKind::kLogicalLeft};
    RoundTrip(FamilyRouteFailure(f));
    e.location.pc.reset();e.location.working_pc.reset();e.snapshot_candidate->occurrence.reset();
    RoundTrip(FamilyRouteFailure(f));
  }
  for (unsigned tag = 0; tag <= static_cast<unsigned>(LogicalCoverageCheck::kConsumedEvent); ++tag) {
    EvaluationFailure f{EvaluationError::kOwnership}; auto& e = f.evaluation;
    e.obligation = EvaluationObligation::kLogicalCoverage;
    e.location.operation = analysis::OpId{0}; e.location.pc = abc::CodeOffset{0};
    e.location.working_pc = abc::CodeOffset{17};
    e.logical_coverage = LogicalCoverageEvidence{static_cast<LogicalCoverageCheck>(tag),
        analysis::OpId{0}, analysis::OpId{1}, analysis::OpId{2}, true, false};
    RoundTrip(FamilyRouteFailure(f));
    e.location = {}; e.logical_coverage = LogicalCoverageEvidence{static_cast<LogicalCoverageCheck>(tag)};
    RoundTrip(FamilyRouteFailure(f));
  }
  // The original leaf is retained, including resource/work classification.
  for(auto cause:{ControlError::kUncoveredBlock,ControlError::kResourceLimit,ControlError::kWorkLimit}) {
    FunctionTreeFailure f{cause==ControlError::kResourceLimit?FunctionTreeError::kResourceLimit:
        cause==ControlError::kWorkLimit?FunctionTreeError::kWorkLimit:FunctionTreeError::kControl}; f.cause=cause;
    auto route=FamilyRouteFailure(f);
    Check(route.causes.count==2);
  }
  for(auto cause:{ExceptionControlError::kResourceLimit,ExceptionControlError::kWorkLimit}) {
    FunctionTreeFailure f{cause==ExceptionControlError::kResourceLimit?FunctionTreeError::kResourceLimit:FunctionTreeError::kWorkLimit};f.cause=cause;
  }
  FunctionTreeFailure completion{FunctionTreeError::kWorkLimit};completion.cause=CompletionError::kWorkLimit;
  FunctionTreeFailure flow{FunctionTreeError::kSemantics};
  flow.cause=TreeSemanticFailure{TreeSemanticError::kFlow,TreeFlowError::kPlacement};
  Check(FamilyRouteFailure(flow).causes.count==3);
  flow.cause=TreeFlowError::kWorkLimit;
  Check(FamilyRouteFailure(flow).failure_class==RouteFailureClass::kUnproved); // historical completion catch
  for (const auto cause : std::vector<decltype(PhasedFlowFailure::cause)>{
      analysis::SemanticFailure{analysis::SemanticError::kUnsupportedInstruction,{0}},
      analysis::FlowFailure{analysis::FlowError::kInvalidTarget,{0}},
      analysis::DispatchFailure{analysis::DispatchError::kInvalidBoundary,{0}}}) {
    PhasedFlowFailure input{PhasedMethodError::kInput,cause,{91},abc::CodeOffset{0},abc::CodeOffset{17}};
    auto route=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{PhasedFileFailure{input},
        abc::EntityOffset{99},abc::EntityOffset{111},abc::CodeOffset{9}}});
    Check(route.method==abc::EntityOffset{91} && route.pc==abc::CodeOffset{0} && route.working_pc==abc::CodeOffset{17});
    Check(route.creation_method==abc::EntityOffset{111} && route.creation_pc==abc::CodeOffset{9});
    Check(route.causes.count==2);
    input.kind=PhasedMethodError::kResourceLimit;
    input.cause=analysis::SemanticFailure{analysis::SemanticError::kResourceLimit,{0}};
    input.pc.reset();input.working_pc.reset();
    route=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{PhasedFileFailure{input}}});
    Check(route.failure_class==RouteFailureClass::kMemoryLimit && !route.pc && !route.working_pc);
  }
  for (const auto kind : {ForInError::kEscape,ForInError::kResourceLimit,ForInError::kWorkLimit}) {
    EvaluationFailure f{kind == ForInError::kResourceLimit ? EvaluationError::kResourceLimit :
        kind == ForInError::kWorkLimit ? EvaluationError::kWorkLimit : EvaluationError::kUnsupportedOperation};
    f.evaluation.for_in = ForInFailure{kind,analysis::OpId{0},analysis::OpId{2},analysis::ValueId{3},analysis::UseId{4}};
    f.evaluation.location.method = abc::EntityOffset{77};
    f.evaluation.location.pc = abc::CodeOffset{0}; f.evaluation.location.working_pc = abc::CodeOffset{9};
    const auto projected = FamilyRouteFailure(f);
    Check(projected.causes.count == 3);
    RoundTrip(projected);
  }
  // The initializer's leaf owner must override the stale enclosing method.
  FunctionInputFailure input{analysis::SemanticProofFailure{analysis::SemanticProofError::kInternalValue,{12}},
      abc::EntityOffset{91},abc::CodeOffset{12}};
  auto actual=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{FunctionFileFailure{input},abc::EntityOffset{99}}});
  Check(actual.method==abc::EntityOffset{91} && actual.pc==abc::CodeOffset{12});
  // Normalize PC once using immutable origin identity; no guessed byte offset.
  analysis::ValueProgram graph;graph.origins.push_back({{0},{5},abc::CodeOffset{0}});
  analysis::ValueOp op{};op.origin={0};op.block={3};graph.ops.push_back(op);
  auto loc=OperationLocation(graph,{0},abc::EntityOffset{77});
  Check(loc.pc==abc::CodeOffset{0} && loc.working_pc==abc::CodeOffset{5} && loc.block==analysis::WorkBlockId{3});
  graph.origins[0].original.reset();loc=OperationLocation(graph,{0});
  Check(loc.pc==abc::CodeOffset{5} && loc.working_pc==abc::CodeOffset{5});
  Check(!OperationLocation(graph,{9}).pc);
  std::cout<<"tree_failure_test: ok\n";
}
