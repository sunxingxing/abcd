// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../src/source/phased_body.h"
#include "../src/source/class_self_initialization_json.h"
#include "../src/source/failure_cause_json.h"
#include "../src/source/non_executable_json.h"
#include "../src/source/cell_parameter_default_json.h"
#include "../src/source/sendable_failure_json.h"
#include "../src/source/concurrent_failure_json.h"
#include "../src/source/async_failure_json.h"
#include "../src/source/internal_value_json.h"
#include "../src/source/family_creation_json.h"
#include "../src/source/exception_region_json.h"
#include "../src/source/tree_print_failure_json.h"
#include "record_failure_json.h"
#include "abcd/structure/source_details.h"
#include "../src/source/guarded_call_json.h"
#include "../src/source/control_failure_json.h"
#include "../src/source/tree_failure_json.h"
#include "../src/source/evaluation_failure_json.h"

#include <charconv>
#include <iostream>
#include <limits>
#include <mutex>
#include <type_traits>

namespace abcd::tools {
namespace {
nlohmann::json DescribeReference(const source::CallReferenceEvidence& evidence) {
  nlohmann::json reference = {{"kind", static_cast<unsigned>(evidence.kind)}, {"call", evidence.call.value}};
  if (evidence.property) reference["property"] = evidence.property->value;
  if (evidence.placement) reference["placement"] = static_cast<unsigned>(*evidence.placement);
  if (evidence.temporary) reference["temporary"] = static_cast<unsigned>(*evidence.temporary);
  if (evidence.consumer) reference["consumer"] = evidence.consumer->value;
  if (evidence.checked) reference["checked"] = source::GuardedCallJson(*evidence.checked);
  if (evidence.route) reference["route"] = source::CallRouteJson(*evidence.route);
  return reference;
}
void DescribeArrivals(nlohmann::json& item, std::span<const source::FrameCloseArrival> edges) {
  auto& arrivals = item["frame_close_arrivals"] = nlohmann::json::array();
  for (const auto& arrival : edges) {
    const auto kind = [&] {
      switch (arrival.kind) {
        case source::FrameCloseArrivalKind::kCloseFailure: return "close_failure";
        case source::FrameCloseArrivalKind::kNonThrowingComparison: return "non_throwing_comparison";
      }
      std::terminate();
    }();
    arrivals.push_back({{"pc", arrival.pc.value}, {"kind", kind},
        {"source", arrival.source.value}, {"successor", arrival.successor}});
  }
}
nlohmann::json DescribeSlotRange(const source::FrameSlotRangeEvidence& range) {
  return {{"pc", range.pc.value}, {"creator", range.creator.value},
      {"creation_pc", range.creation_pc.value}, {"slot", range.slot.value}, {"slots", range.slots}};
}
}  // namespace

// A method warning can arrive while the writer reports another record.
void WriteExportDiagnostic(const nlohmann::json& value) {
  const auto line = value.dump();
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  std::cerr << line << '\n';
}

#if defined(ABCD_NO_RESOURCE_DIAGNOSTICS)
void ReportSlowMethod(abc::EntityOffset, std::chrono::milliseconds) {}
#else
void ReportSlowMethod(abc::EntityOffset method, std::chrono::milliseconds elapsed) {
  WriteExportDiagnostic({{"warning", "slow_method"},
                            {"baseline_exceeded", elapsed > source::kMethodTimeout},
                            {"baseline_ms", std::chrono::milliseconds(source::kMethodTimeout).count()},
                            {"method", method.value},
                            {"elapsed_ms", elapsed.count()}});
}
#endif

void DescribeRecordFailure(const source::RecordSourceResult& result,
                           nlohmann::json& record) {
  std::visit([&](const auto& failure) {
    using T = std::decay_t<decltype(failure)>;
    if constexpr (std::is_same_v<T, source::PrintedSource>) {
      if(failure.arkts)record["source_language"]="arkts";
      for (const auto& [gap, entry_access] : failure.conditional_bindings) {
        nlohmann::json item{{"method", gap->method.value}, {"pc", gap->join.value},
            {"frame_binding_candidates", gap->bindings},
            {"frame_capture_ancestry_required", gap->preserve_ancestry}};
        if (gap->ordinary_frame_approximation) {
          item["approximation"] = "ordinary-lexical-bindings";
          item[gap->approximation_at_join ? "approximation_join_pc" : "approximation_read_pc"] =
              gap->ordinary_frame_approximation->value;
        }
        DescribeArrivals(item, gap->arrivals);
        if (entry_access) item["frame_entry_access_pc"] = entry_access->value;
        if (gap->frame_slot_range) item["frame_slot_range"] = DescribeSlotRange(*gap->frame_slot_range);
        record["source_conditional_bindings"].push_back(std::move(item));
      }
      for (const auto& range : failure.capture_slot_gaps)
        record["source_capture_slot_gaps"].push_back(DescribeSlotRange(range));
      if (failure.omitted_members.empty()) return;
      auto& omissions = record["source_omitted_members"];
      omissions = nlohmann::json::array();
      for (const auto& member : failure.omitted_members) {
        source::FailureCauseChain chain;
        if (member.control) {
          source::AppendFailureCause(chain, source::PhasedMethodError::kControl);
          source::AppendFailureCause(chain, *member.control);
        } else {
          if (std::holds_alternative<analysis::EnvironmentFlowError>(member.cause))
            source::AppendFailureCause(chain, source::PhasedMethodError::kEnvironment);
          std::visit([&](auto cause) { source::AppendFailureCause(chain, cause); }, member.cause);
        }
        if (member.internal_value) source::AppendInternalValueCauses(chain, *member.internal_value);
        if (member.additional_causes) chain.Extend(*failure.omission_causes.at(member.additional_causes->value));
        nlohmann::json item{{"constructor", member.constructor.value}, {"member", member.member.value},
            {"method", member.method.value}, {"causes", source::FailureCausesJson(chain)}};
        if (member.pc) item["pc"] = member.pc->value;
        if (member.call_reference) item["call_reference"] = DescribeReference(*member.call_reference);
        if (member.elapsed) {
          item["class"] = source::RouteFailureClassName(source::RouteFailureClass::kTimeout);
          item["elapsed_ms"] = member.elapsed->count();
        }
        if(member.protocol_location)item["protocol_location"]=source::TreeLocationJson(*member.protocol_location);
        if(member.later_causes) {
          auto& later=item["later_failure"];
          later["causes"]=source::FailureCausesJson(*failure.omission_causes.at(member.later_causes->value));
          if(member.later_location)later["location"]=source::TreeLocationJson(*member.later_location);
          if(member.later_reference)later["call_reference"]=DescribeReference(*member.later_reference);
        }
        if (member.exception_region) item["exception_region"] = source::ExceptionRegionJson(*member.exception_region);
        if (member.internal_value) item["internal_value"] = source::InternalValueJson(*member.internal_value);
        if (member.working_pc) item["working_pc"] = member.working_pc->value;
        if (member.creation_method) item["creation_method"] = member.creation_method->value;
        if (member.creation_pc) item["creation_pc"] = member.creation_pc->value;
        if (member.node) item["exception_node"] = member.node->value;
        if (member.value) item["value"] = member.value->value;
        if (member.frame_binding_candidates)
          item["frame_binding_candidates"] = *member.frame_binding_candidates;
        if (member.frame_capture_ancestry_required)
          item["frame_capture_ancestry_required"] = true;
        if (const auto& range = member.frame_slot_range)
          item["frame_slot_range"] = DescribeSlotRange(*range);
        if (!member.frame_close_arrivals.empty()) {
          DescribeArrivals(item, member.frame_close_arrivals);
        }
        omissions.push_back(std::move(item));
      }
    } else if constexpr (std::is_same_v<T, source::RouteRefusal>) {
      record["source_failure_domain"] = "route_refusal";
      record["source_failure"] = {
          {"class", source::RouteFailureClassName(failure.failure.failure_class)},
          {"reason", source::ValueRouteErrorName(failure.failure.reason)}};
      if (failure.failure.pc) record["source_failure"]["pc"] = failure.failure.pc->value;
      if (failure.failure.method) record["source_failure"]["method"] = failure.failure.method->value;
      if (failure.failure.method_timeout)
        record["source_failure"]["elapsed_ms"] = failure.failure.method_timeout->elapsed.count();
      if (failure.failure.working_pc) record["source_failure"]["working_pc"] = failure.failure.working_pc->value;
      if (failure.failure.creation_method) record["source_failure"]["creation_method"] = failure.failure.creation_method->value;
      if (failure.failure.creation_pc) record["source_failure"]["creation_pc"] = failure.failure.creation_pc->value;
      if (failure.failure.sendable) record["source_failure"]["sendable"] = source::SendableJson(*failure.failure.sendable);
      if (failure.failure.shared_module) record["source_failure"]["shared_module"] = source::SharedModuleJson(*failure.failure.shared_module);
      if (failure.failure.concurrent) record["source_failure"]["concurrent"] = source::ConcurrentJson(*failure.failure.concurrent);
      if (failure.failure.async) record["source_failure"]["async"] = source::AsyncCompletionJson(*failure.failure.async);
      if (failure.failure.exception_region) record["source_failure"]["exception_region"] = source::ExceptionRegionJson(*failure.failure.exception_region);
      if (failure.failure.family_creation) record["source_failure"]["family_creation"] = source::FamilyCreationJson(*failure.failure.family_creation);
      if (failure.failure.non_executable) record["source_failure"]["non_executable"] = source::NonExecutableJson(*failure.failure.non_executable);
      if (failure.failure.internal_value) record["source_failure"]["internal_value"] = source::InternalValueJson(*failure.failure.internal_value);
      if (failure.failure.printing) record["source_failure"]["printing"] = source::TreePrintFailureJson(*failure.failure.printing);
      if (failure.failure.evaluation) record["source_failure"]["evaluation"] = source::EvaluationFailureJson(*failure.failure.evaluation);
      if (failure.failure.tree) record["source_failure"]["tree"] = source::TreeFailureJson(*failure.failure.tree);
      if (failure.failure.class_self_initialization) record["source_failure"]["class_self_initialization"]=source::ClassSelfInitializationJson(*failure.failure.class_self_initialization);
      if (failure.failure.cell_parameter_default) record["source_failure"]["cell_parameter_default"]=source::CellParameterDefaultJson(*failure.failure.cell_parameter_default);
      if (failure.failure.deferred) record["source_failure"]["deferred"] = source::DeferredCellJson(*failure.failure.deferred);
      if (failure.failure.control) record["source_failure"]["control"] = source::ControlJson(*failure.failure.control);
      if (failure.failure.capture) {
        const auto& use = *failure.failure.capture;
        auto& capture = record["source_failure"]["capture"];
        capture = {{"ordinal", use.ordinal}, {"depth", use.cell.depth.value},
            {"slot", use.cell.slot.value}, {"requested", static_cast<unsigned>(use.requested)}};
        if (use.source) {
          capture["method"] = use.source->method.value;
          if (use.source->pc) capture["pc"] = use.source->pc->value;
          if (use.source->working_pc) capture["working_pc"] = use.source->working_pc->value;
        }
      }
      if (failure.failure.call_reference) {
        record["source_failure"]["call_reference"] = DescribeReference(*failure.failure.call_reference);
      }
      record["source_failure"]["causes"] = source::FailureCausesJson(failure.failure.causes);
      record["source_failure"]["causes_truncated"] = failure.failure.causes.truncated;
    } else if constexpr (std::is_same_v<T, source::RecordProgramFailure>) {
      record["source_failure_domain"] = "record_program";
      record["source_error"] = static_cast<unsigned>(failure.kind);
      if (failure.sendable) record["source_sendable"] = source::SendableJson(*failure.sendable);
      if (failure.shared_module) record["source_shared_module"] = source::SharedModuleJson(*failure.shared_module);
      if (failure.concurrent) record["source_concurrent"] = source::ConcurrentJson(*failure.concurrent);
      if (failure.async) record["source_async"] = source::AsyncCompletionJson(*failure.async);
      if (failure.exception_region) record["source_exception_region"] = source::ExceptionRegionJson(*failure.exception_region);
      if (failure.family_creation) record["source_family_creation"] = source::FamilyCreationJson(*failure.family_creation);
      if (failure.non_executable) record["source_non_executable"] = source::NonExecutableJson(*failure.non_executable);
      if (failure.internal_value) record["source_internal_value"] = source::InternalValueJson(*failure.internal_value);
      if (failure.printing) record["source_printing"] = source::TreePrintFailureJson(*failure.printing);
      if (failure.evaluation) record["source_evaluation"] = source::EvaluationFailureJson(*failure.evaluation);
      if (failure.tree) record["source_tree"] = source::TreeFailureJson(*failure.tree);
      if (failure.class_self_initialization) record["source_class_self_initialization"]=source::ClassSelfInitializationJson(*failure.class_self_initialization);
      if (failure.cell_parameter_default) record["source_cell_parameter_default"]=source::CellParameterDefaultJson(*failure.cell_parameter_default);
      if (failure.deferred) record["source_deferred"] = source::DeferredCellJson(*failure.deferred);
      if (failure.call_reference) record["source_call_reference"] = DescribeReference(*failure.call_reference);
      if (failure.method) record["source_method"] = failure.method->value;
      if (failure.working_pc) record["source_working_pc"] = failure.working_pc->value;
      if (failure.pc) record["source_pc"] = failure.pc->value;
      record["source_causes"] = source::FailureCausesJson(failure.causes);
      record["source_causes_truncated"] = failure.causes.truncated;
    }
  }, result);
}

void DescribeModuleContextFailure(const source::RecordModuleFailure& failure, nlohmann::json& record) {
  source::FailureCauseChain chain;
  std::visit([&](const auto& reason) {
    using T=std::decay_t<decltype(reason)>;
    if constexpr(std::is_enum_v<T>)source::AppendFailureCause(chain,reason);
    else {
      source::AppendFailureCause(chain,reason.kind);
      if constexpr(std::is_same_v<T,abc::AttributeFailure>)
        if(reason.metadata_error)source::AppendFailureCause(chain,*reason.metadata_error);
    }
  },failure.reason);
  // Preserve the historical status/index fields, add the actual typed leaf.
  record["source_error"]=failure.reason.index();
  record["source_failure_domain"]="module_context";
  record["source_causes"]=source::FailureCausesJson(chain);
  record["source_causes_truncated"]=chain.truncated;
}

bool RecordFailureIsFatal(const source::RecordSourceResult& result,
                          bool process_fault) {
  if (process_fault) return true;
  const auto* failure = std::get_if<source::RecordProgramFailure>(&result);
  return failure && failure->kind == source::RecordProgramError::kAllocationFailure;
}

void WriteRecordSpan(std::ostream& output, const source::GeneratedSpan& span,
                     std::optional<abc::EntityOffset> method, const structure::SourceDetails* details) {
  // These rows contain only unsigned coordinates and a closed enum of ASCII
  // identifiers. Stream the same sorted keys without allocating a JSON tree
  // per span. Decimal conversion must not depend on the stream locale or flags.
  const auto number = [&](std::uint64_t value) {
    char digits[std::numeric_limits<std::uint64_t>::digits10 + 1];
    const auto end = std::to_chars(digits, digits + sizeof(digits), value).ptr;
    output.write(digits, end - digits);
  };
  const auto position = [&](const source::GeneratedPosition& point) {
    output << '[';
    number(point.byte);
    output << ',';
    number(point.line);
    output << ',';
    number(point.column);
    output << ']';
  };
  output << "{\"begin\":";
  position(span.begin);
  output << ",\"end\":";
  position(span.end);
  if (method) {
    output << ",\"method\":";
    number(method->value);
  }
  output << ",\"origin_kind\":\"" << source::SpanOriginName(span.origin) << "\",\"pc\":";
  number(span.pc.value);
  if (details && span.origin != source::SpanOrigin::kRecoveryGap) {
    const auto owner = method ? method : details->entry;
    if (const auto* original = owner ? details->Original(*owner, span.pc.value) : nullptr) {
      output << ",\"original\":{\"method\":";
      number(owner->value);
      output << ",\"pc\":";
      number(original->pc);
      output << ",\"line\":";
      number(*original->line);
      output << ",\"column\":";
      number(original->column);
      if (original->file) {
        output << ",\"file_ref\":";
        number(original->file->value);
      }
      output << '}';
    }
  }
  output << '}';
}

void WriteRecordMethodSpans(std::ostream& output, std::span<const source::MethodGeneratedSpan> spans,
                           std::optional<abc::EntityOffset> method, const structure::SourceDetails* details) {
  output << '[';
  bool comma = false;
  for (const auto& mapped : spans) {
    if (method && mapped.method != *method) continue;
    if (comma) output << ',';
    comma = true;
    WriteRecordSpan(output, mapped.span, mapped.method, details);
  }
  output << ']';
}
}  // namespace abcd::tools
