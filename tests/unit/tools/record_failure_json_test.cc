// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_failure_json.h"
#include "abcd/structure/source_details.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>

namespace {
void Check(bool value) {
  if (!value) std::abort();
}
}  // namespace

int main() {
  using namespace abcd;
  static_assert(source::FailureDomain<analysis::SemanticError>() == "abcd::analysis::SemanticError");
  static_assert(source::FailureDomain<source::ValueRouteError>() == "abcd::source::ValueRouteError");
  {
    const abc::AnnotationIndex annotations;
    structure::SourceDetails details{annotations, abc::EntityOffset{11}, {}, {}};
    details.positions[{11}] = {{4, 3, 1, {}, {}}, {4, 3, 7, {}, {}}, {8, {}, 0, {}, {}}};
    Check(!details.Original({11}, 3) && !details.Original({12}, 4));
    Check(details.Original({11}, 6)->column == 7 && !details.Original({11}, 8));
    source::GeneratedSpan gap{{6}, {}, {}, source::SpanOrigin::kRecoveryGap};
    std::ostringstream output;
    tools::WriteRecordSpan(output, gap, {}, &details);
    Check(!nlohmann::json::parse(output.str()).contains("original"));
  }
  for (const auto origin : {source::SpanOrigin::kInstruction, source::SpanOrigin::kAwaitProtocol}) {
    const source::GeneratedSpan span{{42}, {0, 1, 0},
        {std::numeric_limits<std::size_t>::max(), 21, 37}, origin};
    nlohmann::json row{{"begin", {0, 1, 0}}, {"end", {span.end.byte, 21, 37}},
                       {"origin_kind", source::SpanOriginName(origin)}, {"pc", 42}};
    std::ostringstream entry, methods;
    entry << std::hex;
    tools::WriteRecordSpan(entry, span);
    Check(entry.str() == row.dump());
    const source::MethodGeneratedSpan mapped[] = {{{11}, span}, {{12}, span}};
    tools::WriteRecordMethodSpans(methods, mapped, abc::EntityOffset{12});
    row["method"] = 12;
    Check(methods.str() == "[" + row.dump() + "]");
  }
  const auto non_executable = analysis::NonExecutable(abc::Opcode::kJSTRICTEQZ_IMM8);
  Check(non_executable.has_value());
  source::RouteFailure branch{source::RouteFailureClass::kUnproved, source::ValueRouteError::kTreeStage, abc::CodeOffset{0}};
  branch.non_executable = non_executable;
  source::AppendFailureCause(branch.causes, analysis::SemanticError::kNonExecutableInstruction);
  nlohmann::json branch_route;
  tools::DescribeRecordFailure(source::RouteRefusal{branch}, branch_route);
  source::RecordProgramFailure branch_entry{source::RecordProgramError::kEntry, abc::CodeOffset{0}};
  branch_entry.non_executable = non_executable; branch_entry.causes = branch.causes;
  nlohmann::json branch_record;
  tools::DescribeRecordFailure(branch_entry, branch_record);
  Check(branch_route["source_failure"]["non_executable"] == branch_record["source_non_executable"]);
  Check(branch_record["source_causes"] == branch_route["source_failure"]["causes"]);
  // A route refusal names its domain, class, reason and optional pc.
  nlohmann::json refused;
  tools::DescribeRecordFailure(source::RouteRefusal{{source::RouteFailureClass::kUnproved,
      source::ValueRouteError::kTreeStage, abc::CodeOffset{13}}}, refused);
  Check(refused["source_failure_domain"] == "route_refusal");
  Check(refused["source_failure"]["class"] == "unproved");
  Check(refused["source_failure"]["reason"] == "tree_stage");
  Check(refused["source_failure"]["pc"] == 13);
  Check(!refused.contains("source_error") && !refused.contains("shared_failure_variant"));
  // Typed causes serialize outermost first; the last entry is the leaf.
  source::RouteFailure chained{source::RouteFailureClass::kUnsupported,
      source::ValueRouteError::kTreeStage, {}};
  source::AppendFailureCause(chained.causes, source::RouteFailureClass::kUnproved);
  source::AppendFailureCause(chained.causes, source::ValueRouteError::kPrintStage);
  chained.method = abc::EntityOffset{91};
  chained.pc = abc::CodeOffset{73};
  chained.working_pc = abc::CodeOffset{31};
  chained.creation_method = abc::EntityOffset{13};
  chained.creation_pc = abc::CodeOffset{7};
  chained.call_reference = source::CallReferenceEvidence{source::CallReferenceError::kNotInline,
      {17}, analysis::OpId{4}, source::EvaluationKind::kRoot, source::TemporaryReason::kEffectSnapshot, {}};
  chained.call_reference->checked = source::GuardedCallFailure{source::GuardedCallError::kCatchState, {17}, {5}, {6}, {9}};
  chained.call_reference->checked->read_pc = abc::CodeOffset{0};
  chained.call_reference->checked->guard_pc = abc::CodeOffset{73};
  chained.call_reference->checked->guard_working_pc = abc::CodeOffset{31};
  chained.control = source::ControlOwnershipEvidence{
      {17, source::ControlOriginKind::kPhase, 17, abc::CodeOffset{73}, abc::CodeOffset{31}}, 19,
      {{5, source::ControlOriginKind::kPhase, 5}, source::ControlLocation{13, source::ControlOriginKind::kTryExit, 2}},
      {{0, source::ControlOriginKind::kPhase, 0}, {}}};
  chained.exception_region=source::ExceptionRegionEvidence{{2},abc::CodeOffset{0},{},{12},{19}};
  chained.exception_region->exits = std::array<source::ExceptionExitEvidence,2>{
      source::ExceptionExitEvidence{analysis::EdgeId{0}, analysis::WorkBlockId{0}, {1}, {2},
          abc::CodeOffset{0}, abc::CodeOffset{12}},
      source::ExceptionExitEvidence{analysis::TryId{3}, {}, {4}, {4}}};
  nlohmann::json with_causes;
  tools::DescribeRecordFailure(source::RouteRefusal{chained}, with_causes);
  Check(with_causes["source_failure"]["exception_region"]["body_pc"] == 0);
  Check(with_causes["source_failure"]["exception_region"]["working_body_pc"] == 12);
  Check(!with_causes["source_failure"]["exception_region"].contains("handler_pc"));
  const auto& checked_read = with_causes["source_failure"]["call_reference"]["checked"];
  Check(checked_read["call"] == 17 && checked_read["read"] == 5 && checked_read["guard"] == 6 &&
      checked_read["use"] == 9 && checked_read["read_pc"] == 0 && checked_read["guard_pc"] == 73 &&
      checked_read["guard_working_pc"] == 31 && !checked_read.contains("read_working_pc"));
  const auto& control = with_causes["source_failure"]["control"];
  Check(control["node"]["pc"] == 73 && control["node"]["working_pc"] == 31 && control["arc"] == 19);
  Check(control["current"]["stop"]["origin"] == static_cast<unsigned>(source::ControlOriginKind::kTryExit));
  Check(!control["current"]["stop"].contains("pc") && control["previous"]["stop"].is_null());
  const auto& causes = with_causes["source_failure"]["causes"];
  Check(causes.size() == 2 && causes[1]["domain"] == "abcd::source::ValueRouteError" &&
        causes[1]["value"] == static_cast<unsigned>(source::ValueRouteError::kPrintStage));
  Check(causes[0]["domain"] == "abcd::source::RouteFailureClass");
  Check(with_causes["source_failure"]["causes_truncated"] == false);
  Check(with_causes["source_failure"]["method"] == 91 &&
      with_causes["source_failure"]["pc"] == 73 &&
      with_causes["source_failure"]["working_pc"] == 31 &&
      with_causes["source_failure"]["creation_method"] == 13 &&
      with_causes["source_failure"]["creation_pc"] == 7);
  Check(with_causes["source_failure"]["call_reference"]["kind"] == 1 &&
      with_causes["source_failure"]["call_reference"]["call"] == 17 &&
      with_causes["source_failure"]["call_reference"]["property"] == 4 &&
      with_causes["source_failure"]["call_reference"]["placement"] == 1 &&
      with_causes["source_failure"]["call_reference"]["temporary"] == 1 &&
      !with_causes["source_failure"]["call_reference"].contains("consumer"));
  source::RouteFailure full{source::RouteFailureClass::kUnproved, source::ValueRouteError::kTreeStage, {}};
  for (std::size_t i = 0; i <= source::kMaxFailureCauses; ++i)
    source::AppendFailureCause(full.causes, source::ValueRouteError::kTreeStage);
  Check(full.causes.count == source::kMaxFailureCauses && full.causes.truncated);
  nlohmann::json unlocated;
  tools::DescribeRecordFailure(source::RouteRefusal{{source::RouteFailureClass::kWorkLimit,
      source::ValueRouteError::kContextStage, {}}}, unlocated);
  Check(!unlocated["source_failure"].contains("pc"));
  // A record-level failure carries its typed error and pc, never route fields.
  nlohmann::json allocation_failure;
  tools::DescribeRecordFailure(source::RecordProgramFailure{
      source::RecordProgramError::kResourceLimit, abc::CodeOffset{7}}, allocation_failure);
  Check(allocation_failure["source_failure_domain"] == "record_program");
  Check(allocation_failure["source_error"] == static_cast<unsigned>(source::RecordProgramError::kResourceLimit));
  Check(allocation_failure["source_pc"] == 7 && !allocation_failure.contains("source_failure"));
  Check(allocation_failure["source_causes"].empty() && allocation_failure["source_causes_truncated"] == false);
  source::RecordProgramFailure located{source::RecordProgramError::kValue, abc::CodeOffset{73}};
  located.method=abc::EntityOffset{91}; located.working_pc=abc::CodeOffset{31};
  located.call_reference=chained.call_reference;
  located.exception_region=chained.exception_region;
  nlohmann::json record_reference;
  tools::DescribeRecordFailure(located, record_reference);
  Check(record_reference["source_method"]==91 && record_reference["source_working_pc"]==31 &&
      record_reference["source_call_reference"]==with_causes["source_failure"]["call_reference"]);
  Check(record_reference["source_exception_region"] == with_causes["source_failure"]["exception_region"]);
  const auto& exits = record_reference["source_exception_region"]["exits"];
  Check(exits[0]["origin"] == 0 && exits[0]["source"] == 0 && exits[0]["from"] == 0 &&
      exits[0]["pc"] == 0 && exits[0]["working_pc"] == 12 && exits[0]["continuation"] == 2);
  Check(exits[1]["origin"] == 1 && exits[1]["source"] == 3 &&
      !exits[1].contains("from") && !exits[1].contains("pc") && !exits[1].contains("working_pc"));
  // Printed source is not a failure and adds no failure fields.
  nlohmann::json printed = nlohmann::json::object();
  tools::DescribeRecordFailure(source::PrintedSource{}, printed);
  Check(printed.empty());
  {
    std::stringstream diagnostics;
    auto* previous = std::cerr.rdbuf(diagnostics.rdbuf());
    tools::ReportSlowMethod({42}, std::chrono::milliseconds(2000));
    tools::ReportSlowMethod({42}, std::chrono::milliseconds(2001));
    std::cerr.rdbuf(previous);
#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
    Check(diagnostics.str().empty());
#else
    for (const auto elapsed : {2000, 2001}) {
      nlohmann::json warning;
      diagnostics >> warning;
      Check(warning.at("warning") == "slow_method" && warning.at("method") == 42);
      Check(warning.at("elapsed_ms") == elapsed && warning.at("baseline_ms") == 2000);
      Check(warning.at("baseline_exceeded") == (elapsed > 2000));
    }
#endif
  }
  const auto fatal = [](source::RecordProgramError kind, bool process_fault) {
    return tools::RecordFailureIsFatal(source::RecordProgramFailure{kind, {}}, process_fault);
  };
  using Error = source::RecordProgramError;
  for (const auto kind : {Error::kOutputLimit, Error::kEntry,
                          Error::kResourceLimit, Error::kExport, Error::kFileIndex,
                          Error::kSourcePath, Error::kRead, Error::kWrite, Error::kFileChanged}) {
    Check(!fatal(kind, false));
    Check(fatal(kind, true));
  }
  Check(fatal(Error::kAllocationFailure, false) && fatal(Error::kAllocationFailure, true));
  const source::RouteRefusal memory{{source::RouteFailureClass::kMemoryLimit,
      source::ValueRouteError::kTreeStage, {}}};
  Check(!tools::RecordFailureIsFatal(memory, false) && tools::RecordFailureIsFatal(memory, true));
  Check(!tools::RecordFailureIsFatal(source::PrintedSource{}, false));
  Check(tools::RecordFailureIsFatal(source::PrintedSource{}, true));
  std::cout << "record_failure_json_test: ok\n";
  return EXIT_SUCCESS;
}
