// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/family_route_failure.h"
#include "../../../src/source/class_self_initialization_json.h"
#include "../../../src/source/internal_value_json.h"
#include "../../../tools/record_failure_json.h"
#include "../../../src/source/cell_initialization.h"
#include "abcd/analysis/exception_inputs.h"
#include "abcd/analysis/exception_modules.h"
#include "abcd/analysis/value_import.h"
#include "analysis/ssa_fixture.h"
#include <bit>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
using test::Check;
namespace {
constexpr auto W(abc::Opcode x) { return static_cast<std::uint8_t>(x); }
abc::MethodBody Loop(std::size_t count, unsigned variant=0, bool store=true, bool reset=false, bool capture=false) {
  std::vector<std::uint8_t> code;
  const auto emit=[&](std::initializer_list<std::uint8_t> bytes) { code.insert(code.end(),bytes); };
  const auto jump=[&](abc::Opcode op) { const auto at=code.size(); emit({W(op),0,0,0,0}); return at; };
  const auto bind=[&](std::size_t at,std::size_t target) {
    const auto delta=static_cast<std::uint32_t>(static_cast<std::int32_t>(target)-static_cast<std::int32_t>(at));
    for(unsigned j=0;j<4;++j) code[at+j+1]=static_cast<std::uint8_t>(delta>>(8*j));
  };
  emit({W(abc::Opcode::kNEWLEXENV_IMM8),1,W(abc::Opcode::kLDAI_IMM32),7,0,0,0});
  if(store)emit({0x3d,0});
  if(capture)emit({W(abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8),0,0,0,0});
  const auto initial=jump(abc::Opcode::kJMP_IMM32);
  const auto head=code.size();bind(initial,head);
  emit({0x60,0});const auto exit=jump(abc::Opcode::kJEQZ_IMM32);
  if(reset)emit({W(abc::Opcode::kNEWLEXENV_IMM8),1});
  for(std::size_t i=0;i<count;++i) {
    emit({0x3c,0});
    if(variant==1)emit({0x61,1,0x60,1});
    if(variant==2){const auto split=jump(abc::Opcode::kJMP_IMM32);bind(split,code.size());}
    emit({0x61,static_cast<std::uint8_t>(variant==1?2:1)});
  }
  emit({W(abc::Opcode::kLDFALSE),0x61,0});
  const auto back=jump(abc::Opcode::kJMP_IMM32);bind(back,head);bind(exit,code.size());
  emit({0x3c,0,W(abc::Opcode::kRETURN)});
  return test::Body(code);
}
void Diagnostic() {
  static_assert(std::is_trivially_copyable_v<InternalValueEvidence>);
  for(auto kinds:{ValueKinds{},ValueKinds::Hole(),ValueKinds::Environment(),ValueKinds::OtherInternal(),
      ValueKinds::PropertyEnumerator(),ValueKinds::PatternRecord(),ValueKinds::Unknown(),ValueKinds::Language()}) {
    InternalValueEvidence e{InternalReason(kinds),SsaValueId{0},{0},0,InstructionValue{{0}},kinds};
    for(unsigned origin=0;origin<3;++origin) {
      if(origin==0)e.producer=MethodEntry{};if(origin==1)e.producer=InstructionValue{{0}};if(origin==2)e.producer=PhiValue{{0}};
      auto j=InternalValueJson(e);auto decoded=ParseInternalValue(nlohmann::json::parse(j.dump()));
      Check(decoded && InternalValueJson(*decoded)==j);
      auto bad=j;bad["reason"]=99U;Check(!ParseInternalValue(bad));
      bad=j;bad["read_ordinal"]=-1;Check(!ParseInternalValue(bad));
      bad=j;bad["domains"].push_back(99U);Check(!ParseInternalValue(bad));
      SemanticProofFailure proof{SemanticProofError::kInternalValue,{0},0,0,e};
      auto route=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{FunctionFileFailure{
          FunctionInputFailure{proof,abc::EntityOffset{42},abc::CodeOffset{17}}}}});
      Check(route.internal_value && route.pc==abc::CodeOffset{0} && route.working_pc==abc::CodeOffset{17});
      Check(route.failure_class==RouteFailureClass::kUnproved && route.causes.count==2);
      MethodRouteReceipt receipt;
      receipt.identity.file_size=4096;receipt.identity.file_hash.bytes[0]=1;
      receipt.identity.abc_version={{12,0,6,0}};receipt.identity.profile=abc::ProfileId::kDynamic1206;
      receipt.method=abc::EntityOffset{777};receipt.record=abc::EntityOffset{111};
      receipt.route=SourceRoute::kValueTree;receipt.stage=SourceStage::kValuesVerified;
      receipt.work_revision=0;receipt.coverage=Coverage::kUnsupported;receipt.failure=route;
      auto encoded=SerializeRouteReceipt(receipt);
      Check(std::holds_alternative<std::string>(encoded));
      const auto wire=std::get<std::string>(encoded);
      auto decoded_receipt=ParseRouteReceipt(wire);
      if (!std::holds_alternative<MethodRouteReceipt>(decoded_receipt)) std::cerr<<wire<<"\n";
      Check(std::holds_alternative<MethodRouteReceipt>(decoded_receipt));
      const auto round=std::get<MethodRouteReceipt>(decoded_receipt);
      Check(InternalValueJson(*round.failure->internal_value)==j);
      nlohmann::json manifest,entry,omitted;
      tools::DescribeRecordFailure(RouteRefusal{route},manifest);
      RecordProgramFailure f{RecordProgramError::kBody,abc::CodeOffset{0}};
      f.causes=route.causes;f.internal_value=e;
      tools::DescribeRecordFailure(f,entry);
      Check(manifest["source_failure"]["internal_value"]==entry["source_internal_value"]);
      PrintedSource partial;partial.incomplete=true;
      partial.omitted_members.push_back({.constructor = {1}, .member = {2}, .method = {42},
          .cause = SemanticProofError::kInternalValue, .pc = abc::CodeOffset{0},
          .working_pc = abc::CodeOffset{17}, .internal_value = e});
      tools::DescribeRecordFailure(std::move(partial),omitted);
      Check(omitted["source_omitted_members"][0]["internal_value"]==j);
      Check(omitted["source_omitted_members"][0]["causes"]==entry["source_causes"]);
    }
  }
  for(auto reason:{InternalValueReason::kCyclicCellInitialization,InternalValueReason::kCellInitialization,InternalValueReason::kCellPreservation}) {
    InternalValueEvidence e{reason,{}, {0}, {}, {}, {}, LocalCell{{0},{0}},InstructionId{0},{}};
    auto j=InternalValueJson(e);Check(ParseInternalValue(nlohmann::json::parse(j.dump())).has_value());
    j["value"]=0U;Check(!ParseInternalValue(j));
  }
  const auto body=test::Body({W(abc::Opcode::kLDHOLE),W(abc::Opcode::kRETURN)});
  const auto method=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,3));
  const auto f=std::get<SemanticProofFailure>(VerifySemanticSource(body,method,3,0));
  Check(f.internal_value && f.internal_value->reason==InternalValueReason::kHole);
  Check(f.internal_value->observer.value==1 && std::get<InstructionValue>(*f.internal_value->producer).instruction.value==0);
  InternalValueEvidence missing{InternalValueReason::kMissingFact,SsaValueId{0},{0},0,MethodEntry{},{}};
  Check(ParseInternalValue(nlohmann::json::parse(InternalValueJson(missing).dump())).has_value());
  const auto limited=std::get<SemanticProofFailure>(VerifySemanticSource(body,method,3,0,{0,0}));
  Check(limited.kind==SemanticProofError::kResourceLimit && !limited.internal_value);
  const auto resource=FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{FunctionFileFailure{
      FunctionInputFailure{limited}}}});
  Check(resource.failure_class==RouteFailureClass::kMemoryLimit);
  const auto guarded=test::Body({0x3c,0,0xfe,0x09,0,0,W(abc::Opcode::kRETURN)});
  const auto guarded_method=std::get<SemanticMethod>(BuildSemanticMethod(guarded,abc::ProfileId::kDynamic1206,3));
  const auto rejected=std::get<SemanticProofFailure>(VerifySemanticSource(guarded,guarded_method,3,0));
  Check(rejected.pc.value==2 && rejected.internal_value && rejected.internal_value->reason==InternalValueReason::kMixed);
  Check(rejected.internal_value->input &&
      std::holds_alternative<UnprovedLexicalInput>(*rejected.internal_value->input));
}
void MixedInputs() {
  const auto prove = [](std::initializer_list<std::uint8_t> bytes) {
    const auto body = test::Body(bytes);
    const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 3));
    return VerifySemanticSource(body, method, 3, 1);
  };
  const auto entry = std::get<SemanticProofFailure>(prove({W(abc::Opcode::kRETURN)}));
  Check(entry.pc.value == 0 && entry.internal_value && entry.internal_value->input &&
      std::holds_alternative<EntryAccumulatorInput>(*entry.internal_value->input));
  const auto reg = std::get<SemanticProofFailure>(prove({W(abc::Opcode::kLDA_V8), 0, W(abc::Opcode::kRETURN)}));
  Check(reg.internal_value && reg.internal_value->input &&
      std::get<UnprovedEntryRegisterInput>(*reg.internal_value->input).reg == abc::RegisterId{0});
  Check(std::holds_alternative<SemanticProof>(prove({W(abc::Opcode::kLDUNDEFINED),
      W(abc::Opcode::kSTA_V8), 0, W(abc::Opcode::kLDA_V8), 0, W(abc::Opcode::kRETURN)})));
  const auto external = W(abc::Opcode::kLDEXTERNALMODULEVAR_IMM8);
  const auto module = std::get<SemanticProofFailure>(prove({external, 2, W(abc::Opcode::kRETURN)}));
  Check(module.pc.value == 2 && module.internal_value && module.internal_value->input);
  const auto load = std::get<UnprovedModuleInput>(*module.internal_value->input);
  Check(load.instruction.value == 0 && load.space == ModuleSpace::kExternal && load.slot.value == 2);
  Check(std::holds_alternative<SemanticProof>(prove({external, 2, 0xfe, 0x09, 0, 0, W(abc::Opcode::kRETURN)})));
  constexpr auto narrow = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_LDSENDABLEVAR_PREF_IMM4_IMM4);
  constexpr auto wide = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_WIDELDSENDABLEVAR_PREF_IMM16_IMM16);
  const auto sendable = [&](std::initializer_list<std::uint8_t> bytes, abc::CodeOffset pc,
                            unsigned depth, unsigned slot) {
    const auto failure = std::get<SemanticProofFailure>(prove(bytes));
    Check(failure.pc == pc && failure.internal_value && failure.internal_value->reason == InternalValueReason::kMixed);
    const auto encoded = InternalValueJson(*failure.internal_value);
    Check(encoded.contains("input"));
    constexpr auto kind = InternalValueInput::kUnprovedSendableRead;
    Check(encoded["input"] == (nlohmann::json{{"kind", static_cast<unsigned>(kind)},
        {"instruction", 0U}, {"depth", depth}, {"slot", slot}}));
    const auto decoded = ParseInternalValue(encoded);
    Check(decoded && decoded->input && std::holds_alternative<UnprovedSendableInput>(*decoded->input) &&
        InternalValueJson(*decoded) == encoded);
    auto malformed = encoded;
    malformed["input"]["depth"] = 65536U;
    Check(!ParseInternalValue(malformed));
    const auto route = FamilyRouteFailure(FamilyPrepareFailure{
        FamilyFileFailure{FunctionFileFailure{FunctionInputFailure{failure}}}});
    Check(route.causes.count == 3 && route.causes.View().back().domain == FailureDomain<InternalValueInput>() &&
        route.causes.View().back().value == static_cast<unsigned>(kind));
  };
  sendable({static_cast<std::uint8_t>(narrow), static_cast<std::uint8_t>(narrow >> 8), 0x10,
      W(abc::Opcode::kSTA_V8), 0, 0xfe, 0x09, 0, 0, W(abc::Opcode::kRETURN)}, {3}, 0, 1);
  sendable({static_cast<std::uint8_t>(wide), static_cast<std::uint8_t>(wide >> 8), 0x02, 0x01, 0x04, 0x03,
      W(abc::Opcode::kRETURN)}, {6}, 0x0102, 0x0304);
  for (const auto* failure : {&entry, &module, &reg}) {
    const auto encoded = InternalValueJson(*failure->internal_value);
    const auto decoded = ParseInternalValue(encoded);
    Check(decoded && InternalValueJson(*decoded) == encoded);
    auto malformed = encoded;
    malformed["input"]["slot"] = 65536U;
    Check(!ParseInternalValue(malformed));
    const auto route = FamilyRouteFailure(FamilyPrepareFailure{
        FamilyFileFailure{FunctionFileFailure{FunctionInputFailure{*failure}}}});
    Check(route.failure_class == RouteFailureClass::kUnproved && route.causes.count == 3);
    Check(route.causes.View().back().domain == FailureDomain<InternalValueInput>());
  }
}
void EntryAccumulatorCopies() {
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  constexpr auto save = W(abc::Opcode::kSTA_V8), load = W(abc::Opcode::kLDA_V8);
  constexpr auto ret = W(abc::Opcode::kRETURN), unused = W(abc::Opcode::kRETURNUNDEFINED);
  constexpr std::uint32_t registers = 3;
  const auto normal = [&](const abc::MethodBody& body) {
    const auto method = std::get<SemanticMethod>(BuildSemanticMethod(body, profile, registers));
    return VerifySemanticSource(body, method, registers, 2);
  };
  const auto phased = [&](const abc::MethodBody& body, bool prove_modules = false) {
    const auto flow = std::get<ExceptionFlow>(BuildExceptionFlow(body, profile, registers));
    IdfQuota quota{kDefaultSemanticWork};
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, registers, quota));
    const auto environments = std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
    std::vector<EntryValueFact> entries;
    for (std::uint32_t i = 0; i < ssa.Values().size(); ++i) {
      const auto& value = ssa.Values()[i];
      const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
      if (reg && reg->value == 2 && std::holds_alternative<MethodEntry>(value.origin))
        entries.push_back({{i}, ValueKinds::Language()});
    }
    const auto modules = prove_modules ? std::get<ExceptionModules>(ProveExceptionModules(flow, ssa)) :
        ExceptionModules{};
    const auto values = std::get<ExceptionValueFlow>(ExceptionValueFlow::Build(
        flow, ssa, entries, quota, {}, PendingExceptionValues::kLanguage, modules.loads));
    return VerifyExceptionInputs(flow, ssa, environments, values, kDefaultSemanticWork,
        nullptr, ExceptionInputDomain::kHoleTransport);
  };
  for (const auto split : {false, true}) {
    std::vector<std::uint8_t> bytes{save, 1, W(abc::Opcode::kLDUNDEFINED)};
    if (split) bytes.insert(bytes.end(), {W(abc::Opcode::kJMP_IMM8), 2});
    bytes.insert(bytes.end(), {load, 1, save, 0, load, 0, unused});
    const auto dead = test::Body(bytes);
    Check(std::holds_alternative<SemanticProof>(normal(dead)));
    Check(std::holds_alternative<ExceptionInputProof>(phased(dead)));
    bytes.back() = ret;
    const auto observed = test::Body(bytes);
    const auto pc = observed.instructions.back().offset;
    const auto direct = std::get<SemanticProofFailure>(normal(observed));
    Check(direct.pc == pc && direct.internal_value && direct.internal_value->input &&
        std::holds_alternative<EntryAccumulatorInput>(*direct.internal_value->input));
    const auto refused = std::get<ExceptionInputFailure>(phased(observed));
    Check(refused.pc == pc && refused.internal_value && refused.internal_value->input &&
        std::holds_alternative<EntryAccumulatorInput>(*refused.internal_value->input));
  }
  const auto ordinary = test::Body({W(abc::Opcode::kLDEXTERNALMODULEVAR_IMM8), 2, save, 0, unused});
  Check(std::get<SemanticProofFailure>(normal(ordinary)).pc == abc::CodeOffset{2});
  const auto refused = std::get<ExceptionInputFailure>(phased(ordinary));
  Check(refused.pc == abc::CodeOffset{2} && refused.internal_value && refused.internal_value->input);
  const auto& witness = *refused.internal_value;
  const auto& module = std::get<UnprovedModuleInput>(*witness.input);
  Check(module.instruction == InstructionId{0} && module.space == ModuleSpace::kExternal &&
        module.slot == ModuleSlot{2} && module.domain == ModuleDomain::kOrdinary);
  Check(witness.observer == InstructionId{1} &&
        std::get<InstructionValue>(*witness.producer).instruction == InstructionId{0});
  const auto route = FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{
      PhasedFileFailure{PhasedInputFailure{refused, 0, refused.work_units, refused.pc}}}});
  Check(route.internal_value && route.causes.count == 3 &&
        route.causes.View().back().domain == FailureDomain<InternalValueInput>());

  const auto guarded = test::Body({W(abc::Opcode::kLDEXTERNALMODULEVAR_IMM8), 2,
      0xfe, 0x09, 0, 0, ret});
  Check(std::holds_alternative<ExceptionInputProof>(phased(guarded, true)));

  constexpr auto branch = W(abc::Opcode::kJEQZ_IMM8), jump = W(abc::Opcode::kJMP_IMM8);
  const auto join = [&](std::uint8_t second_source) {
    return test::Body({save, 1, load, 2, branch, 8, load, 1, save, 0,
                      jump, 6, load, second_source, save, 0, load, 0, unused});
  };
  Check(std::holds_alternative<SemanticProof>(normal(join(1))));
  Check(std::holds_alternative<ExceptionInputProof>(phased(join(1))));
  Check(std::get<SemanticProofFailure>(normal(join(2))).pc == abc::CodeOffset{16});
  const auto joined = std::get<ExceptionInputFailure>(phased(join(2)));
  Check(joined.pc == abc::CodeOffset{16} && !joined.internal_value);
  const auto loop = test::Body({save, 0, load, 2, branch, 8, load, 0, save, 0,
                               jump, static_cast<std::uint8_t>(-8), load, 0, unused});
  Check(std::holds_alternative<SemanticProof>(normal(loop)));
  Check(std::holds_alternative<ExceptionInputProof>(phased(loop)));

  const auto caught = [&](std::uint8_t tail) {
    auto body = test::Body({save, 1, W(abc::Opcode::kLDUNDEFINED), 0xfe, 0, load, 1, tail});
    body.tries.push_back({{3}, 2, 0, 1});
    body.handlers.push_back({{}, {5}, 3});
    return body;
  };
  Check(std::holds_alternative<ExceptionInputProof>(phased(caught(unused))));
  const auto handler_read = std::get<ExceptionInputFailure>(phased(caught(ret)));
  Check(handler_read.kind == ExceptionInputError::kInternalValue &&
      handler_read.pc == abc::CodeOffset{7});
}
void ClassFallback() {
  FamilyFileFailure member{FamilyFileError::kUnsupportedFlow, abc::EntityOffset{21}};
  ClassSelfInitializationFailure scope{ClassSelfInitializationError::kScope};
  scope.location.method = abc::EntityOffset{20};
  scope.input_failure = ClassSelfInputCause(member);
  Check(scope.input_failure && scope.input_failure->location.method == abc::EntityOffset{21});
  const auto encoded = ClassSelfFailureJson(scope);
  const auto decoded = ParseClassSelfFailure(encoded);
  Check(decoded && ClassSelfFailureJson(*decoded) == encoded);
  auto malformed = encoded;
  malformed["input_failure"]["causes_truncated"] = true;
  Check(!ParseClassSelfFailure(malformed));
  FamilyFileFailure closed{FamilyFileError::kUnsupportedFlow, abc::EntityOffset{20}};
  closed.class_self_initialization.emplace().failure = scope;
  const auto route = FamilyRouteFailure(FamilyPrepareFailure{closed});
  Check(route.failure_class == RouteFailureClass::kUnproved && route.method == abc::EntityOffset{20});
  Check(route.causes.count == 3 && route.causes.View()[1].domain == FailureDomain<ClassSelfInitializationError>());
}
void Cyclic(std::size_t n,unsigned variant) {
  const auto body=Loop(n,variant);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(0,3,{}));
  const auto method=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,3));
  const auto prove=[&](SemanticBudget budget=SemanticBudget{}) {return VerifySemanticSource(body,method,3,0,budget);};
  const auto proof=std::get<SemanticProof>(prove());
  Check(!proof.locals.initializations.empty());
  const auto graph=std::get<ValueProgram>(ImportNormalValues(body,method,proof,frame));
  Check(!VerifyImportedValues(graph,method,proof,frame));
  const auto environments=std::get<ValueEnvironments>(BuildValueEnvironments(graph));
  const auto cells=std::get<CellPlan>(BuildCellPlan(graph,environments));
  const auto facts=std::get<CellInitializations>(BuildCellInitializations(graph,environments,cells));
  Check(std::holds_alternative<std::uint64_t>(VerifyCellInitializations(graph,environments,cells,ClosureWrites::kUnknown,facts)));
  auto bad=facts;
  for(auto& fact:bad.reads)if(auto* store=std::get_if<StoredInitialization>(&fact)){store->store=OpId{0};break;}
  Check(std::holds_alternative<CellInitializationError>(VerifyCellInitializations(graph,environments,cells,ClosureWrites::kUnknown,bad)));
  std::size_t lo=0,hi=64*1024*1024;
  while(lo<hi){const auto mid=lo+(hi-lo)/2;if(std::holds_alternative<SemanticProof>(prove({mid,kDefaultSemanticWork})))hi=mid;else lo=mid+1;}
  Check(std::holds_alternative<SemanticProof>(prove({lo,kDefaultSemanticWork})));
  Check(std::get<SemanticProofFailure>(prove({lo-1,kDefaultSemanticWork})).kind==SemanticProofError::kResourceLimit);
  std::uint64_t low=0,high=kDefaultSemanticWork;
  while(low<high){const auto mid=low+(high-low)/2;if(std::holds_alternative<SemanticProof>(prove({64*1024*1024,mid})))high=mid;else low=mid+1;}
  Check(std::holds_alternative<SemanticProof>(prove({64*1024*1024,low})));
  Check(std::get<SemanticProofFailure>(prove({64*1024*1024,low-1})).kind==SemanticProofError::kResourceLimit);
  std::cout<<n<<' '<<variant<<" bytes="<<lo<<" work="<<low<<'\n';
}
}
int main(){
  Diagnostic();
  MixedInputs();
  EntryAccumulatorCopies();
  ClassFallback();
  for(auto n:{200U,201U,400U,800U})for(unsigned variant=0;variant<3;++variant)Cyclic(n,variant);
  const auto captured=Loop(1,0,true,false,true);
  const auto captured_method=std::get<SemanticMethod>(BuildSemanticMethod(captured,abc::ProfileId::kDynamic1206,3));
  const auto capture_failure=std::get<SemanticProofFailure>(VerifySemanticSource(captured,captured_method,3,0));
  Check(capture_failure.internal_value && capture_failure.internal_value->reason==InternalValueReason::kCellPreservation);
  Check(std::holds_alternative<SemanticProof>(VerifySemanticSource(captured,captured_method,3,0,{},
      CapturedValues::kReject,{},ClosureWrites::kLanguage)));
  // A literal Hole reset is still an illegal store input, including after a
  // successful allocation/store/read dominance proof. Never bless all writes
  // because one initialization dominates a load.
  const auto hole_store=test::Body({W(abc::Opcode::kNEWLEXENV_IMM8),1,
      W(abc::Opcode::kLDHOLE),0x3d,0,W(abc::Opcode::kRETURNUNDEFINED)});
  const auto hole_method=std::get<SemanticMethod>(BuildSemanticMethod(hole_store,abc::ProfileId::kDynamic1206,3));
  const auto hole_failure=std::get<SemanticProofFailure>(VerifySemanticSource(hole_store,hole_method,3,0));
  Check(hole_failure.internal_value && hole_failure.internal_value->reason==InternalValueReason::kHole);
  for(const auto body:{Loop(1,0,false),Loop(1,0,true,true)}) {
    const auto method=std::get<SemanticMethod>(BuildSemanticMethod(body,abc::ProfileId::kDynamic1206,3));
    const auto result=VerifySemanticSource(body,method,3,0);
    Check(std::holds_alternative<SemanticProofFailure>(result));
  }
}
