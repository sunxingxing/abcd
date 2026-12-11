// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../tools/record_failure_json.h"
#include "abcd/analysis/exception_inputs.h"
#include "abcd/analysis/semantic_validation.h"
#include "../../../src/source/exception_control.h"
#include "../../../src/source/phased_body.h"
#include "../../../src/source/family_route_failure.h"
#include "../../../src/source/method_timing.h"
#include "../../../src/source/tree_checks.h"
#include "abcd/analysis/class_method_sites.h"
#include "abcd/analysis/method_roles.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
using namespace abcd;
namespace {
void Check(bool value, std::source_location at = std::source_location::current()) {
  if (!value) { std::cerr << "class_omissions_test:" << at.line() << '\n'; std::abort(); }
}

template <class T, class... E> T Take(std::variant<T, E...> result) {
  Check(std::holds_alternative<T>(result));
  return std::get<T>(std::move(result));
}

abc::EntityOffset slow_method;
std::chrono::milliseconds delay;
std::size_t delay_after = 1;
std::size_t clock_reads = 0, warnings = 0;
source::MethodTimingSession::Clock::time_point Clock(abc::EntityOffset method) noexcept {
  const bool advance = method == slow_method && clock_reads++ >= delay_after;
  return source::MethodTimingSession::Clock::time_point{} + (advance ? delay : std::chrono::milliseconds{});
}
void Warn(abc::EntityOffset method, std::chrono::milliseconds elapsed) {
  Check(method == slow_method && elapsed == delay);
  ++warnings;
}

source::MethodTimingSession::Clock::time_point manual_now;
source::MethodTimingSession::Clock::time_point ManualClock(abc::EntityOffset) noexcept {
  return manual_now;
}

void TimedScopes() {
  using namespace std::chrono_literals;
  const abc::EntityOffset outer{1}, inner{2};
  source::MethodElapsed outer_time, inner_time;
  source::MethodTimingSession session(Warn, ManualClock);
  manual_now = {};
  warnings = 0;
  {
    source::MethodTiming parent(outer, outer_time);
    manual_now += 600ms;
    slow_method = inner;
    delay = 2500ms;
    try {
      source::MethodTiming child(inner, inner_time);
      manual_now += delay;
      child.Finish();
      Check(false);
    } catch (const source::MethodTimeout& failure) {
      Check(failure.method == inner && failure.elapsed == delay && warnings == 1);
    }
    slow_method = outer;
    delay = 1s;
    manual_now += 400ms;
    parent.Finish();
  }
  Check(outer_time.time == 1s && inner_time.time == 2500ms && warnings == 2);
  manual_now += 10s;
  try {
    source::MethodTiming retry(outer, outer_time);
    manual_now += 1001ms;
    retry.Finish();
    Check(false);
  } catch (const source::MethodTimeout& failure) {
    Check(failure.method == outer && failure.elapsed == 2001ms && warnings == 2);
  }
}

void TimedAnalysisPolling() {
  using namespace std::chrono_literals;
  constexpr unsigned visits = 256;
  source::MethodElapsed elapsed;
  source::MethodTimingSession session(Warn, ManualClock);
  source::TreeCheckBudget budget({0, visits * 2});
  slow_method = {1};
  manual_now = {};
  warnings = 0;
  source::MethodTiming timing(slow_method, elapsed);
  delay = 1s;
  manual_now += delay;
  for (unsigned i = 0; i < visits; ++i) budget.Step();
  Check(warnings == 1 && budget.Work() == visits);
  delay = 2001ms;
  manual_now += 1001ms;
  try {
    for (unsigned i = 0; i < visits; ++i) budget.Step();
    Check(false);
  } catch (const source::MethodTimeout& failure) {
    Check(failure.method == slow_method && failure.elapsed == delay && warnings == 1);
  }
}

source::RecordSourceResult Recover(const char* filename, std::string_view delayed_name,
                                  std::chrono::milliseconds elapsed, std::size_t after = 1) {
  auto file = Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(filename));
  const auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = Take<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto lookup = Take<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = Take<analysis::MethodRoleIndex>(analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  const auto functions = Take<analysis::FunctionCreationSites>(analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  const auto classes = Take<analysis::ClassMethodSites>(analysis::ClassMethodSites::Build(*file, header, index, lookup));
  const auto entry = std::find_if(index.methods.begin(), index.methods.end(),
      [](const auto& method) { return method.name == "func_main_0"; });
  Check(entry != index.methods.end());
  const auto record = std::find_if(index.records.begin(), index.records.end(),
      [&](const auto& candidate) { return candidate.offset == entry->owner_offset; });
  Check(record != index.records.end());
  slow_method = {};
  if (!delayed_name.empty()) {
    const auto method = std::find_if(index.methods.begin(), index.methods.end(),
        [&](const auto& entry) { return entry.name.ends_with(delayed_name); });
    Check(method != index.methods.end());
    slow_method = method->offset;
  }
  delay = elapsed;
  delay_after = after;
  clock_reads = warnings = 0;
  const auto context = Take<source::RecordModuleContext>(source::ReadRecordModuleContext(
      *file, header, index, *record, abc::FilePackaging::kMerged));
  source::MethodTimingSession timing(Warn, Clock);
  return source::BuildRecordSource(*file, header, index, lookup, *record, context, roles,
      source::MakeRouteInputIdentity(hash, header), &functions, &classes);
}

source::PrintedSource Source(source::RecordSourceResult recovered) {
  if (!std::holds_alternative<source::PrintedSource>(recovered)) {
    nlohmann::json failure;
    tools::DescribeRecordFailure(recovered, failure);
    std::cerr << failure.dump() << '\n';
  }
  return Take<source::PrintedSource>(std::move(recovered));
}

void TimedExport(const char* klass, const char* following) {
  using namespace std::chrono_literals;
  const auto on_time = Source(Recover(klass, "#ok", 999ms));
  Check(!on_time.incomplete && warnings == 0);
  const auto warned = Source(Recover(klass, "#ok", 1s));
  Check(!warned.incomplete && warnings == 1 && warned.text.View() == on_time.text.View());
  const auto boundary = Source(Recover(klass, "#ok", 2s));
  Check(!boundary.incomplete && warnings == 1 && boundary.text.View() == on_time.text.View());
  auto expired = Source(Recover(klass, "#ok", 2001ms));
  Check(expired.incomplete && warnings == 1 && expired.omitted_members.size() == 1);
  const auto& gap = expired.omitted_members.front();
  Check(gap.method == slow_method && gap.elapsed == 2001ms &&
        std::get<source::MethodLimitError>(gap.cause) == source::MethodLimitError::kTimeout && !gap.pc);
  Check(expired.text.find("timeout after 2001 ms") != std::string::npos &&
        expired.text.find("get ok(") == std::string::npos &&
        expired.text.find("get size(") != std::string::npos &&
        expired.text.find("get name(") != std::string::npos);
  nlohmann::json manifest;
  const source::RecordSourceResult result{std::move(expired)};
  Check(!tools::RecordFailureIsFatal(result, false));
  tools::DescribeRecordFailure(result, manifest);
  const auto& omission = manifest.at("source_omitted_members").at(0);
  Check(omission.at("class") == "timeout" && omission.at("elapsed_ms") == 2001 &&
        omission.at("method") == slow_method.value && !omission.contains("pc"));
  const auto timed_entry = Recover(following, "func_main_0", 2001ms);
  Check(warnings == 1 && !tools::RecordFailureIsFatal(timed_entry, false));
  const auto& route = std::get<source::RouteRefusal>(timed_entry).failure;
  Check(route.failure_class == source::RouteFailureClass::kTimeout &&
        route.method == slow_method && route.method_timeout &&
        route.method_timeout->elapsed == 2001ms && !route.pc);
  const auto next = Source(Recover(following, {}, 0ms));
  Check(!next.incomplete && warnings == 0 && !next.text.View().empty());
}

void TimedClosure(const char* fixture) {
  using namespace std::chrono_literals;
  constexpr std::string_view closure = "@1*#";
  const auto included = Source(Recover(fixture, closure, 1s));
  Check(!included.incomplete && warnings == 1 &&
        included.text.find("static forward(") != std::string::npos);

  // Exercise time advances throughout the actual traversal. A clock advance
  // at the start of a scope can be entirely outside the method's active time.
  const auto observations = clock_reads;
  std::size_t timed_observations = 0;
  for (std::size_t at = 1; at < observations; ++at) {
    const auto warned = Source(Recover(fixture, closure, 1s, at));
    Check(!warned.incomplete && warnings <= 1 && warned.text.View() == included.text.View());
    if (!warnings) continue;
    ++timed_observations;
    auto result = Recover(fixture, closure, 2001ms, at);
    Check(!tools::RecordFailureIsFatal(result, false));
    nlohmann::json manifest;
    tools::DescribeRecordFailure(result, manifest);
    const auto recovered = Source(std::move(result));
    if (!recovered.incomplete || warnings != 1 || recovered.omitted_members.size() != 1)
      std::cerr << "closure clock observation " << at << '/' << observations << ", warnings " << warnings
                << ", clock reads " << clock_reads << ", manifest " << manifest.dump() << '\n';
    Check(recovered.incomplete && warnings == 1 && recovered.omitted_members.size() == 1);
    const auto& gap = recovered.omitted_members.front();
    Check(gap.method == slow_method && gap.member != gap.method &&
          gap.creation_method == gap.member && gap.creation_pc && !gap.pc &&
          gap.elapsed == 2001ms);
    const auto& omission = manifest.at("source_omitted_members").at(0);
    Check(omission.at("class") == "timeout" && omission.at("elapsed_ms") == 2001 &&
          omission.at("method") == slow_method.value &&
          omission.at("creation_method") == gap.member.value &&
          omission.at("creation_pc") == gap.creation_pc->value && !omission.contains("pc"));
    Check(recovered.text.find("timeout after 2001 ms") != std::string::npos &&
          recovered.text.find("static forward(") == std::string::npos &&
          recovered.text.find("static read(") != std::string::npos &&
          recovered.text.find("as \"probe\"") != std::string::npos);
  }
  Check(timed_observations >= 4);
}
}
int main(int argc, char** argv) {
  if (argc == 4) {
    TimedScopes();
    TimedAnalysisPolling();
    TimedExport(argv[1], argv[2]);
    TimedClosure(argv[3]);
    return 0;
  }
  Check(argc == 1);
  using namespace source;
  PrintedSource source;
  source.incomplete = true;
  source.omitted_members.push_back({{1}, {2}, {2}, analysis::SemanticProofError::kInternalValue,
      abc::CodeOffset{0}, {}, {}, {}, {}, {}});
  source.omitted_members.push_back({{1}, {3}, {4}, analysis::ExceptionInputError::kInternalValue,
      abc::CodeOffset{44}, abc::CodeOffset{41}, abc::EntityOffset{3}, abc::CodeOffset{0},
      analysis::ExceptionNodeId{0}, analysis::SsaValueId{5}});
  auto progressed = source.omitted_members.back();
  progressed.control = ExceptionControlError::kMultipleExits;
  progressed.pc = abc::CodeOffset{91}; progressed.working_pc = abc::CodeOffset{90};
  progressed.exception_region = ExceptionRegionEvidence{{2}, abc::CodeOffset{91}, abc::CodeOffset{112}, {90}, {111}, {}};
  progressed.node.reset(); progressed.value.reset();
  source.omitted_members.push_back(progressed);
  auto extended=progressed;
  auto extra=std::make_shared<FailureCauseChain>();
  AppendFailureCause(*extra,ForOfIterationError::kAdvance);
  extended.additional_causes=OmissionCauseId{0};
  TreeLocation location;location.method=abc::EntityOffset{4};
  location.pc=abc::CodeOffset{123};location.working_pc=abc::CodeOffset{120};
  extended.protocol_location=location;
  source.omission_causes.push_back(std::move(extra));
  source.omitted_members.push_back(extended);
  auto refined=extended;
  refined.later_causes=OmissionCauseId{1};refined.later_location=TreeLocation{.method=abc::EntityOffset{4},.pc=abc::CodeOffset{220},.working_pc=abc::CodeOffset{180}};
  auto later=std::make_shared<FailureCauseChain>();
  AppendFailureCause(*later,FunctionTreeError::kExpression);AppendFailureCause(*later,CallReferenceError::kNotInline);
  source.omission_causes.push_back(std::move(later));source.omitted_members.push_back(refined);
  analysis::ExceptionInputFailure input{analysis::ExceptionInputError::kInternalValue,{17}};input.node=analysis::ExceptionNodeId{1};input.value=analysis::SsaValueId{2};
  FamilyTreeFailure later_tree{{0},FunctionTreeFailure{FunctionTreeError::kExpression}};
  later_tree.method=abc::EntityOffset{9};
  Check(FamilyRouteFailure(later_tree).method==FamilyRouteFailure(FamilyPrepareFailure{later_tree}).method);
  Check(FamilyRouteFailure(later_tree).causes.View().size()==FamilyRouteFailure(FamilyPrepareFailure{later_tree}).causes.View().size());
  PhasedInputFailure legacy{input};Check(IsOmittablePhasedRefusal(legacy));
  legacy.cause.kind=analysis::ExceptionInputError::kMismatchedAnalysis;Check(!IsOmittablePhasedRefusal(legacy));
  PhasedControlFailure control{PhasedMethodError::kControl,ExceptionControlRegionFailure{ExceptionControlError::kMultipleExits,{0},{}},{4}};
  control.input_gap=PhasedInputFailure{input};Check(!IsOmittablePhasedRefusal(control));
  std::get<ExceptionControlRegionFailure>(control.cause).exception_region=ExceptionRegionEvidence{};
  Check(IsOmittablePhasedRefusal(control));control.kind=PhasedMethodError::kResourceLimit;Check(!IsOmittablePhasedRefusal(control));
  RecordSourceResult result{std::move(source)};
  nlohmann::json manifest{{"source_status",4}}, cli{{"source_complete",false}};
  tools::DescribeRecordFailure(result, manifest);
  tools::DescribeRecordFailure(result, cli);
  Check(manifest["source_omitted_members"] == cli["source_omitted_members"]);
  const auto decoded = nlohmann::json::parse(manifest.dump());
  Check(decoded == manifest);
  const auto& items = decoded["source_omitted_members"];
  Check(items.size()==5 && items[0]["pc"]==0 && !items[0].contains("working_pc"));
  Check(items[0]["method"]==2 && !items[0].contains("creation_method"));
  Check(items[0]["causes"]==nlohmann::json::array({{{"domain","abcd::analysis::SemanticProofError"},{"value",3}}}));
  Check(items[1]["method"]==4 && items[1]["member"]==3 && items[1]["constructor"]==1);
  Check(items[1]["working_pc"]==41 && items[1]["pc"]==44 && items[1]["creation_pc"]==0);
  Check(items[1]["exception_node"]==0 && items[1]["value"]==5);
  Check(items[1]["causes"]==nlohmann::json::array({{{"domain","abcd::analysis::ExceptionInputError"},{"value",1}}}));
  Check(items[2]["causes"] == nlohmann::json::array({
      {{"domain", "abcd::source::PhasedMethodError"}, {"value", 6}},
      {{"domain", "abcd::source::ExceptionControlError"}, {"value", 4}}}));
  Check(items[2]["pc"] == 91 && items[2]["working_pc"] == 90);
  Check(items[2]["exception_region"]["handler_pc"] == 112);
  Check(!items[2].contains("exception_node"));
  Check(items[3]["causes"].back()==nlohmann::json{{"domain","abcd::source::ForOfIterationError"},{"value",3}});
  Check(items[3]["protocol_location"]["pc"]==123);
  Check(items[3]["protocol_location"]["working_pc"]==120);
  Check(items[4]["pc"]==91 && items[4]["later_failure"]["location"]["pc"]==220);
  Check(items[4]["later_failure"]["causes"].back()["domain"]=="abcd::source::CallReferenceError");
  Check(!manifest.contains("source_failure"));
  nlohmann::json complete;
  tools::DescribeRecordFailure(PrintedSource{},complete);
  Check(!complete.contains("source_omitted_members"));
}
