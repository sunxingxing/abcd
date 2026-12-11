// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../src/source/tree_print_failure_json.h"
#include "value_source_inspect.h"
#include "record_failure_json.h"
#include "family_value_inspect.h"
#include "tree_position_json.h"

#include <algorithm>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <ostream>
#include <sstream>
#include <type_traits>

#include "abcd/source/tree_printer.h"
#include "abcd/source/class_method.h"
#include "abcd/source/record_source.h"
#include "../src/source/function_file.h"
#include "../src/source/module_aliases.h"
#include "../src/source/family_emission.h"
#include "../src/source/family_route_failure.h"

namespace {
using namespace abcd;
using namespace abcd::source;
enum class InspectionError : std::uint8_t {
  kLookup, kRoles, kSites, kMissingSite, kAmbiguousSite, kPrepare, kPrint,
  kChanged, kEmission, kFunctionSites
};

template <class T> RouteFailureClass IndexClass(const T& error) {
  using Class = RouteFailureClass;
  if constexpr (std::is_same_v<T, abc::BodyFailure>) {
    if (error.kind == abc::BodyError::kResourceLimit) return Class::kMemoryLimit;
    return error.kind == abc::BodyError::kUnsupportedProfile ? Class::kUnsupported : Class::kInvalidInput;
  } else if constexpr (std::is_same_v<T, abc::LiteralFailure>) {
    switch (error.kind) {
      case abc::LiteralError::kResourceLimit: return Class::kMemoryLimit;
      case abc::LiteralError::kUnsupportedProfile:
      case abc::LiteralError::kUnsupportedTag:
      case abc::LiteralError::kPackedArray: return Class::kUnsupported;
      case abc::LiteralError::kFileChanged:
      case abc::LiteralError::kRead:
      case abc::LiteralError::kTruncated:
      case abc::LiteralError::kReference:
      case abc::LiteralError::kOddCount:
      case abc::LiteralError::kUnknownTag: return Class::kInvalidInput;
    }
  } else if constexpr (std::is_same_v<T, analysis::MethodRoleError>) {
    switch (error) {
      case analysis::MethodRoleError::kResourceLimit: return Class::kMemoryLimit;
      case analysis::MethodRoleError::kLegacyLiteral:
      case analysis::MethodRoleError::kNestedLiteral: return Class::kUnsupported;
    }
  } else if constexpr (std::is_same_v<T, analysis::ClassSiteError>) {
    switch (error) {
      case analysis::ClassSiteError::kResourceLimit: return Class::kMemoryLimit;
      case analysis::ClassSiteError::kWorkLimit: return Class::kWorkLimit;
      case analysis::ClassSiteError::kMalformedCreation:
      case analysis::ClassSiteError::kTargetMissing: return Class::kInvalidInput;
    }
  } else if constexpr (std::is_same_v<T, analysis::FunctionSiteError>) {
    switch (error) {
      case analysis::FunctionSiteError::kResourceLimit: return Class::kMemoryLimit;
      case analysis::FunctionSiteError::kWorkLimit: return Class::kWorkLimit;
      case analysis::FunctionSiteError::kMalformedCreation: return Class::kInvalidInput;
    }
  } else if constexpr (std::is_same_v<T, abc::MetadataError>) {
    if (error == abc::MetadataError::kResourceLimit) return Class::kMemoryLimit;
    return error == abc::MetadataError::kUnsupportedProfile ? Class::kUnsupported : Class::kInvalidInput;
  } else if constexpr (std::is_same_v<T, abc::MethodAttributeError>) {
    switch (error) {
      case abc::MethodAttributeError::kUnsupportedProfile: return Class::kUnsupported;
      case abc::MethodAttributeError::kUnknownKind: return Class::kInvalidInput;
    }
  } else if constexpr (std::is_same_v<T, abc::SendableFieldFailure>) {
    if(error.kind==abc::SendableFieldError::kResourceLimit)return Class::kMemoryLimit;
    if(error.kind==abc::SendableFieldError::kWorkLimit)return Class::kWorkLimit;
    return Class::kInvalidInput;
  } else if constexpr (std::is_same_v<T, abc::MethodLookupError> ||
                       std::is_same_v<T, abc::ClassBufferError>) {
    return error == T::kResourceLimit ? Class::kMemoryLimit : Class::kInvalidInput;
  } else {
    static_assert(std::is_same_v<T, abc::MethodTargetError>);
    return Class::kInvalidInput;
  }
  return Class::kInvariantViolation;
}

RouteFailureClass PreparationClass(FunctionPrepareError error) {
  switch (error) {
    case FunctionPrepareError::kResourceLimit: return RouteFailureClass::kMemoryLimit;
    case FunctionPrepareError::kWorkLimit: return RouteFailureClass::kWorkLimit;
    case FunctionPrepareError::kBody:
    case FunctionPrepareError::kFileChanged: return RouteFailureClass::kInvalidInput;
    case FunctionPrepareError::kContext:
    case FunctionPrepareError::kValues:
    case FunctionPrepareError::kControl:
    case FunctionPrepareError::kEvaluation:
    case FunctionPrepareError::kConstants:
    case FunctionPrepareError::kParameters:
    case FunctionPrepareError::kTree:
    case FunctionPrepareError::kAbi: return RouteFailureClass::kUnproved;
  }
  return RouteFailureClass::kInvariantViolation;
}
RouteFailureClass PrintClass(TreePrintFailure error) {
  switch (error.kind) {
    case TreePrintError::kResourceLimit: return RouteFailureClass::kMemoryLimit;
    case TreePrintError::kWorkLimit: return RouteFailureClass::kWorkLimit;
    case TreePrintError::kOutputLimit:
    case TreePrintError::kWrite: return RouteFailureClass::kOutputFailure;
    case TreePrintError::kUnsupportedContext:
    case TreePrintError::kInvalidLiteral: return RouteFailureClass::kInvariantViolation;
  }
  return RouteFailureClass::kInvariantViolation;
}
int Refused(std::ostream& output, MethodRouteReceipt receipt, InspectionError error,
    RouteFailureClass kind = RouteFailureClass::kUnproved,
    ValueRouteError reason = ValueRouteError::kContextStage,
    std::optional<unsigned> detail = {}, std::optional<abc::CodeOffset> pc = {},
    const RouteFailure* family_failure = nullptr) {
  if (!receipt.failure) receipt.failure = RouteFailure{kind, reason, pc};
  receipt.coverage = Coverage::kUnsupported;
  const auto serialized = SerializeRouteReceipt(receipt);
  nlohmann::json report{{"source_complete", false}, {"executable", false},
                        {"inspection_error", static_cast<unsigned>(error)}};
  if (detail) report["detail"] = *detail;
  if (family_failure) {
    report["family_failure"] = {{"class", RouteFailureClassName(family_failure->failure_class)},
        {"reason", ValueRouteErrorName(family_failure->reason)},
        {"pc", family_failure->pc ? nlohmann::json(family_failure->pc->value) : nlohmann::json(nullptr)}};
  }
  if (const auto* text = std::get_if<std::string>(&serialized))
    report["route_receipt"] = nlohmann::json::parse(*text);
  else report["receipt_error"] = static_cast<unsigned>(std::get<RouteReceiptError>(serialized));
  output << report << '\n';
  return EXIT_FAILURE;
}

std::variant<RecordSourceResult, InspectionError> BuildInspectedRecord(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, abc::EntityOffset record_id, const RouteInputIdentity& identity,
    RecordSourceMode mode, RecordPrintDiagnostics* diagnostics,
    const analysis::MethodRoleIndex* roles = nullptr,
    const analysis::ClassMethodSites* classes = nullptr,
    const analysis::FunctionCreationSites* functions = nullptr) {
  const auto owner = std::find_if(index.records.begin(), index.records.end(),
      [&](const abc::RecordInfo& record) { return record.offset == record_id; });
  if (owner == index.records.end()) return InspectionError::kLookup;
  const auto packaging = abc::DetectFilePackaging(file, header, index);
  const auto* packed = std::get_if<abc::FilePackaging>(&packaging);
  if (!packed) return InspectionError::kLookup;
  const auto context = ReadRecordModuleContext(file, header, index, *owner, *packed);
  const auto* ready = std::get_if<RecordModuleContext>(&context);
  if (!ready) return InspectionError::kLookup;

  std::optional<analysis::MethodRoleIndex> record_roles;
  if (!roles) {
    auto built = analysis::MethodRoleIndex::Build(file, header, index, lookup);
    auto* result = std::get_if<analysis::MethodRoleIndex>(&built);
    if (!result) return InspectionError::kLookup;
    roles = &record_roles.emplace(std::move(*result));
  }
  std::optional<analysis::FunctionCreationSites> record_functions;
  if (!functions) {
    auto built = analysis::FunctionCreationSites::Build(file, header, index, lookup);
    auto* result = std::get_if<analysis::FunctionCreationSites>(&built);
    if (!result) return InspectionError::kSites;
    functions = &record_functions.emplace(std::move(*result));
  }
  std::optional<analysis::ClassMethodSites> record_classes;
  if (!classes) {
    auto built = analysis::ClassMethodSites::Build(file, header, index, lookup);
    auto* result = std::get_if<analysis::ClassMethodSites>(&built);
    if (!result) return InspectionError::kSites;
    classes = &record_classes.emplace(std::move(*result));
  }
  return BuildRecordSource(file, header, index, lookup, *owner, *ready, *roles,
      identity, functions, classes, diagnostics, tools::ReportSlowMethod, nullptr, mode);
}

int WriteInspectedRecord(std::ostream& output, const RecordSourceResult& built,
    const PrintedSource& source, abc::EntityOffset record,
    std::optional<abc::EntityOffset> requested = {}) {
  nlohmann::json report{{"route", "value_tree"}, {"source", source.text.View()},
      {"source_contract", SourceContractName(source.contract)},
      {"record", record.value}, {"source_complete", !source.incomplete && !source.approximate}, {"executable", false}};
  if (source.approximate) report["source_approximate"] = true;
  tools::DescribeRecordFailure(built, report);
  if (requested) {
    report["source_form"] = "record";
    report["requested_method"] = requested->value;
    output << "{\"method_positions\":";
    tools::WriteRecordMethodSpans(output, source.method_spans, requested);
    const auto fields = report.dump();
    output << ',' << std::string_view(fields).substr(1) << '\n';
  } else {
    output << report << '\n';
  }
  return EXIT_SUCCESS;
}

bool WriteContextualMethod(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::ClassMethodSites& classes,
    const MethodRouteReceipt& receipt, std::ostream& output,
    const analysis::FunctionCreationSites* functions = nullptr) {
  if (!receipt.record) return false;
  const auto inspected = BuildInspectedRecord(file, header, index, lookup, *receipt.record, receipt.identity,
      RecordSourceMode::kVerified, nullptr, &roles, &classes, functions);
  const auto* built = std::get_if<RecordSourceResult>(&inspected);
  if (!built) return false;
  const auto* source = std::get_if<PrintedSource>(built);
  // A recovered record answers a method request only if the printer placed
  // that method in the record. Preserve its scope and approximation status.
  if (!source || source->incomplete || !std::ranges::any_of(source->method_spans, [&](const auto& span) {
        return span.method == receipt.method && span.span.begin.byte < span.span.end.byte;
      })) return false;
  WriteInspectedRecord(output, *built, *source, *receipt.record, receipt.method);
  return true;
}

int InspectCreated(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::ClassMethodSites& classes,
    const abc::MethodInfo& method,
    MethodRouteReceipt receipt, std::ostream& output) {
  auto indexed = analysis::FunctionCreationSites::Build(file, header, index, lookup);
  const auto* sites = std::get_if<analysis::FunctionCreationSites>(&indexed);
  if (!sites) {
    const auto& failure = std::get<analysis::FunctionSiteFailure>(indexed);
    return Refused(output, receipt, InspectionError::kFunctionSites,
        std::visit([](const auto& error) { return IndexClass(error); }, failure.error));
  }
  const auto range = sites->Find(method.offset);
  if (range.count == 0) return Refused(output, receipt, InspectionError::kMissingSite);
  if (range.count != 1) return Refused(output, receipt, InspectionError::kAmbiguousSite);
  // This is a fragment for a strict destination, not a standalone script.
  // Null globals deliberately does not assert an empty enclosing scope: any
  // global dependency still requires a real record embedding and is refused.
  const FamilyDestination destination{Strictness::kStrict, nullptr};
  auto prepared = PreparedFamily::PrepareCreated(file, header, index, lookup,
      roles, *sites, range.first, receipt.identity, destination);
  auto* family = std::get_if<PreparedFamily>(&prepared);
  if (!family) {
    const auto failure = FamilyRouteFailure(std::get<FamilyPrepareFailure>(prepared));
    if (failure.failure_class == RouteFailureClass::kUnproved &&
        WriteContextualMethod(file, header, index, lookup, roles, classes, receipt, output, sites))
      return EXIT_SUCCESS;
    // A nested failure does not prove the root reached that stage, nor identify
    // its PC as a root PC. Keep the entry receipt at Decoded; report separately.
    return Refused(output, receipt, InspectionError::kPrepare, failure.failure_class,
        ValueRouteError::kContextStage, {}, {}, &failure);
  }
  constexpr std::size_t kInspectionSourceBytes = 4 * 1024 * 1024;
  std::ostringstream source;
  receipt = family->Receipt(family->Family().root);
  auto printing = FamilyEmission::Write(std::move(*family), destination, source,
      GeneratedOffset{0}, {kInspectionSourceBytes});
  const auto* emission = std::get_if<FamilyEmission>(&printing);
  if (!emission) {
    const auto failure = FamilyRouteFailure(std::get<FamilyEmitFailure>(printing));
    return Refused(output, receipt, InspectionError::kPrint, failure.failure_class,
        ValueRouteError::kPrintStage, {}, {}, &failure);
  }
  if (file.CheckUnchanged()) return Refused(output, receipt, InspectionError::kChanged,
      RouteFailureClass::kInvalidInput, ValueRouteError::kPrintStage);
  const auto& tree = emission->Family().Family();
  const auto root = tree.root.value;
  const auto serialized = SerializeRouteReceipt(emission->Receipts()[root]);
  const auto* text = std::get_if<std::string>(&serialized);
  if (!text) return EXIT_FAILURE;
  const auto* site = sites->At(range.first);
  output << "{\"route_receipt\":" << *text
         << ",\"source_complete\":false,\"executable\":false,\"method_slice_complete\":true"
         << ",\"fragment\":\"function_expression\",\"required_strict_destination\":true"
         << ",\"creation\":" << nlohmann::json{{"creator", site->creator.value}, {"pc", site->pc.value}}
         << ",\"source\":" << nlohmann::json(source.str()) << ",\"positions\":";
  abcd::tools::WriteTreePositions(output, tree.members[root].tree,
      emission->Positions().members[root], &*tree.members[root].sources);
  output << ",\"family_members\":";
  if (!abcd::tools::WriteFamilyMembers(output, *emission)) return EXIT_FAILURE;
  output << "}\n";
  return EXIT_FAILURE; // A closure fragment does not certify a complete record.
}
}  // namespace

int InspectValueSource(const abcd::corpus::AbcFile& file,
    const abcd::abc::Header& header, const abcd::abc::MetadataIndex& index,
    const abcd::abc::MethodInfo& method, abcd::source::RouteInputIdentity identity,
    std::ostream& output, ValueSourceScope scope) {
  MethodRouteReceipt receipt;
  receipt.identity = identity; receipt.method = method.offset; receipt.record = method.owner_offset;
  receipt.route = SourceRoute::kValueTree; receipt.stage = SourceStage::kDecoded;
  const auto looked_up = abc::MethodLookup::Build(index.methods);
  const auto* lookup = std::get_if<abc::MethodLookup>(&looked_up);
  if (!lookup) return Refused(output, receipt, InspectionError::kLookup,
      IndexClass(std::get<abc::MethodLookupError>(looked_up)));
  if (scope == ValueSourceScope::kRecordTree || scope == ValueSourceScope::kRecordPrintBudget ||
      scope == ValueSourceScope::kRecordDraft) {
    RecordPrintDiagnostics diagnostics;
    const auto mode = scope == ValueSourceScope::kRecordDraft ? RecordSourceMode::kBindingDraft : RecordSourceMode::kVerified;
    const auto inspected = BuildInspectedRecord(file, header, index, *lookup, method.owner_offset, identity, mode,
        scope == ValueSourceScope::kRecordPrintBudget ? &diagnostics : nullptr);
    if (const auto* error = std::get_if<InspectionError>(&inspected))
      return Refused(output, receipt, *error);
    const auto& built = std::get<RecordSourceResult>(inspected);
    if (scope == ValueSourceScope::kRecordDraft) {
      nlohmann::json report{{"record", method.owner_offset.value}, {"source_complete", false}, {"executable", false}};
      abcd::tools::DescribeRecordFailure(built, report);
      if (const auto* source = std::get_if<PrintedSource>(&built); source && (source->incomplete || source->approximate)) {
        report["draft_source"] = source->text.View();
        if (source->approximate) report["source_approximate"] = true;
        report["draft_publication_pending"] = {"native-lexical-frames"};
        output << "{\"draft_method_positions\":";
        abcd::tools::WriteRecordMethodSpans(output, source->method_spans, method.offset);
        const auto fields = report.dump();
        output << ',' << std::string_view(fields).substr(1) << '\n';
      } else {
        output << report << '\n';
      }
      return EXIT_FAILURE;
    }
    if(scope==ValueSourceScope::kRecordPrintBudget) {
      nlohmann::json report{{"record",method.owner_offset.value},{"reached_print",diagnostics.reached_print},
        {"reservation",diagnostics.reservation},{"printer_scratch",diagnostics.printer_scratch},{"available",diagnostics.available},
        {"count_complete",diagnostics.count_complete},{"counted_bytes",diagnostics.counted_bytes},{"counted_peak",diagnostics.counted_peak},
        {"methods",diagnostics.methods},{"expressions",diagnostics.expressions},{"statements",diagnostics.statements},
        {"operations",diagnostics.operations},{"anchors",diagnostics.anchors}};
      if(diagnostics.count_failure)report["count_failure"]=TreePrintFailureJson(*diagnostics.count_failure);
      abcd::tools::DescribeRecordFailure(built,report);output<<report<<'\n';return EXIT_SUCCESS;
    }
    if (const auto* source = std::get_if<PrintedSource>(&built))
      return WriteInspectedRecord(output, built, *source, method.owner_offset);
    nlohmann::json report{{"route", "value_tree"}, {"record", method.owner_offset.value},
        {"source_complete", false}, {"executable", false}};
    if (const auto* error = std::get_if<RecordProgramFailure>(&built)) {
      report["error"] = static_cast<unsigned>(error->kind); if (error->pc) report["pc"] = error->pc->value;
    } else if (const auto* error = std::get_if<RouteRefusal>(&built)) {
      report["failure_class"] = RouteFailureClassName(error->failure.failure_class);
      report["reason"] = ValueRouteErrorName(error->failure.reason);
      if (error->failure.pc) report["pc"] = error->failure.pc->value;
    } else report["error_variant"] = built.index();
    abcd::tools::DescribeRecordFailure(built, report);
    output << report << '\n';
    return EXIT_FAILURE;
  }
  if (scope == ValueSourceScope::kConditionalValues || scope == ValueSourceScope::kConditionalFamily ||
      scope == ValueSourceScope::kFamilyDraft) {
    const auto position = lookup->Find(method.offset);
    if (!position) return Refused(output, receipt, InspectionError::kLookup);
    nlohmann::json report{{"source_complete", false}, {"executable", false},
        {"conditional", true}, {"method", method.offset.value}};
    // One diagnostic method per invocation. Family callers reuse this record
    // context rather than scanning packaging/record metadata for every child.
    std::optional<RecordModuleContext> modules;
    const auto owner = std::find_if(index.records.begin(), index.records.end(),
        [&](const abc::RecordInfo& record) { return record.offset == method.owner_offset; });
    if (owner != index.records.end()) {
      const auto packaging = abc::DetectFilePackaging(file, header, index);
      if (const auto* packed = std::get_if<abc::FilePackaging>(&packaging)) {
        auto context = ReadRecordModuleContext(file, header, index, *owner, *packed);
        if (auto* ready = std::get_if<RecordModuleContext>(&context)) modules = std::move(*ready);
        else {
          const auto& failure = std::get<RecordModuleFailure>(context).reason;
          report["module_context_failure"] = failure.index();
          std::visit([&](const auto& error) {
            using T = std::decay_t<decltype(error)>;
            if constexpr (std::is_same_v<T, RecordModuleError>)
              report["module_context_error"] = static_cast<unsigned>(error);
            else report["module_context_error"] = static_cast<unsigned>(error.kind);
          }, failure);
        }
      } else report["module_packaging_error"] = static_cast<unsigned>(std::get<abc::AttributeFailure>(packaging).kind);
    }
    report["module_context_ready"] = modules.has_value();
    if (scope == ValueSourceScope::kConditionalFamily || scope == ValueSourceScope::kFamilyDraft) {
      output << '{';
      report.update(InspectFamilyValues(file, header, index, *lookup, *position, identity,
          modules ? &*modules : nullptr, output, scope == ValueSourceScope::kFamilyDraft
              ? FamilyInspectMode::kSourceDraft : FamilyInspectMode::kValues));
      bool first = true;
      for (const auto& [key, value] : report.items()) {
        if (!first) output << ',';
        first = false;
        output << nlohmann::json(key) << ':' << value;
      }
      output << "}\n";
      return EXIT_FAILURE; // File-driven family inputs are not source publication.
    }
    const auto prepared = ReadFunctionValues(file, header, index, *position, identity,
        InputCaptureMode::kConditional, {}, modules ? &*modules : nullptr);
    if (const auto* function = std::get_if<FileFunction>(&prepared)) {
      report["values_prepared"] = true;
      report["capture_occurrences"] = function->input.Captures().size();
      report["child_obligations"] = function->input.Children().size();
      report["operations"] = function->values.graph.ops.size();
      report["class_initializers"] = nlohmann::json::array();
      for (const auto& item : function->values.initializers.calls) {
        const auto& graph = function->values.graph;
        const auto pc = [&](analysis::OpId id) { return graph.origins[graph.ops[id.value].origin.value].pc.value; };
        report["class_initializers"].push_back({{"creation_pc", pc(item.creation)},
            {"method_pc", pc(item.method)}, {"call_pc", pc(item.call)}});
      }
      report["class_heritage"] = nlohmann::json::array();
      for (const auto& heritage : function->values.classes.classes) {
        const auto& op = function->values.graph.ops[heritage.operation.value];
        const char* kind = nullptr;
        switch (heritage.kind) {
          case analysis::HeritageKind::kAbsent: kind = "absent"; break;
          case analysis::HeritageKind::kNull: kind = "null"; break;
          case analysis::HeritageKind::kUnknown: kind = "unknown"; break;
        }
        report["class_heritage"].push_back({{"operation", heritage.operation.value},
            {"input", heritage.input.value}, {"kind", kind},
            {"pc", function->values.graph.origins[op.origin.value].pc.value}});
      }
      report["cells"] = function->values.cells ? function->values.cells->cells.size() : 0;
      report["work_revision"] = function->values.graph.revision.value;
      report["guarded_module_pairs"] = function->values.modules.pairs.size();
      report["module_reads_resolved"] = function->module_reads.has_value();
      if (modules) {
        analysis::SemanticBudget budget;
        if (function->allocated_bytes > budget.bytes) {
          report["module_alias_error"] = static_cast<unsigned>(ModuleAliasError::kResourceLimit);
        } else {
          budget.bytes -= function->allocated_bytes;
          const ModuleOwnerId module_owner{static_cast<std::uint32_t>(owner - index.records.begin())};
          const auto bound = BindModuleAliases(file, header, index, function->input,
              function->values, *modules, module_owner, {}, budget);
          const auto* aliases = std::get_if<ModuleAliases>(&bound);
          report["module_aliases_bound"] = aliases != nullptr;
          if (aliases) {
            report["module_evaluations"] = aliases->evaluations.size();
            report["module_aliases"] = nlohmann::json::array();
            for (const auto& alias : aliases->aliases) {
              const auto& name = aliases->names[alias.name.value - aliases->first_name.value];
              report["module_aliases"].push_back({{"symbol", alias.target.symbol.value},
                  {"owner", alias.target.owner.value}, {"access", static_cast<unsigned>(alias.access)},
                  {"name_utf16", std::vector<std::uint16_t>(name.begin(), name.end())}});
            }
          } else {
            const auto& failure = std::get<ModuleAliasFailure>(bound);
            report["module_alias_failure"] = failure.cause.index();
            std::visit([&](const auto& error) {
              using T = std::decay_t<decltype(error)>;
              if constexpr (std::is_same_v<T, ModuleReadFailure>)
                std::visit([&](const auto& reason) { report["module_alias_error"] = static_cast<unsigned>(reason); }, error.reason);
              else report["module_alias_error"] = static_cast<unsigned>(error);
            }, failure.cause);
            if (failure.pc) report["module_alias_pc"] = failure.pc->value;
          }
        }
      }
      if (function->module_reads) {
        report["module_reads"] = nlohmann::json::array();
        for (const auto& binding : function->module_reads->bindings) {
          nlohmann::json read{{"operation", binding.operation.value},
              {"slot", binding.read.slot.value}, {"space", static_cast<unsigned>(binding.read.space)},
              {"target_variant", binding.target.index()}};
          std::visit([&](const auto& target) {
            using T = std::decay_t<decltype(target)>;
            read["local_name_entity"] = target.local.value;
            if constexpr (!std::is_same_v<T, LocalModuleBinding>) {
              read["request"] = target.request.value;
              read["specifier_entity"] = target.specifier.value;
            }
            if constexpr (std::is_same_v<T, ImportedModuleBinding>)
              read["imported_name_entity"] = target.imported.value;
          }, binding.target);
          report["module_reads"].push_back(std::move(read));
        }
      }
    } else {
      report["values_prepared"] = false;
      const auto& failure = std::get<FunctionFileFailure>(prepared);
      report["failure_variant"] = failure.index();
      if (const auto* module = std::get_if<ModuleReadFailure>(&failure)) {
        report["module_read_failure"] = module->reason.index();
        std::visit([&](const auto& error) { report["module_read_error"] = static_cast<unsigned>(error); }, module->reason);
        if (module->pc) report["pc"] = module->pc->value;
      }
      if (const auto* value = std::get_if<FunctionValueFailure>(&failure)) {
        report["reason"] = ValueRouteErrorName(value->cause.reason);
        if (value->cause.pc) report["pc"] = value->cause.pc->value;
      }
      if (const auto* input = std::get_if<FunctionInputFailure>(&failure)) {
        report["input_failure_variant"] = input->cause.index();
        std::visit([&](const auto& error) {
          using T = std::decay_t<decltype(error)>;
          if constexpr (std::is_same_v<T, FunctionInputError>)
            report["input_error"] = static_cast<unsigned>(error);
          else {
            report["input_error"] = static_cast<unsigned>(error.kind);
            report["pc"] = error.pc.value;
          }
        }, input->cause);
      }
    }
    output << report << '\n';
    return EXIT_FAILURE; // Conditional analysis is not executable source.
  }
  const auto indexed_roles = analysis::MethodRoleIndex::Build(file, header, index, *lookup);
  const auto* roles = std::get_if<analysis::MethodRoleIndex>(&indexed_roles);
  if (!roles) return Refused(output, receipt, InspectionError::kRoles,
      std::visit([](const auto& error) { return IndexClass(error); },
          std::get<analysis::MethodRoleFailure>(indexed_roles).error));
  const auto indexed_sites = analysis::ClassMethodSites::Build(file, header, index, *lookup);
  const auto* sites = std::get_if<analysis::ClassMethodSites>(&indexed_sites);
  if (!sites) return Refused(output, receipt, InspectionError::kSites,
      std::visit([](const auto& error) { return IndexClass(error); },
          std::get<analysis::ClassSiteFailure>(indexed_sites).error));
  const auto range = sites->Find(method.offset);
  if (range.count == 0) {
    return InspectCreated(file, header, index, *lookup, *roles, *sites, method, receipt, output);
  }
  if (range.count != 1) return Refused(output, receipt, InspectionError::kAmbiguousSite);
  auto prepared = VerifiedFunction::PrepareClass(file, header, index, *lookup, *roles, *sites, range.first, identity);
  auto* function = std::get_if<VerifiedFunction>(&prepared);
  if (!function) {
    const auto& failure = std::get<FunctionPrepareFailure>(prepared);
    // A refused isolated input may require the creator and module enclosure.
    // Use the verified record route once, borrowing the same file indexes.
    if (failure.kind == FunctionPrepareError::kValues && failure.values &&
        failure.values->stage == SourceStage::kDecoded && failure.values->failure &&
        failure.values->failure->failure_class == RouteFailureClass::kUnproved &&
        WriteContextualMethod(file, header, index, *lookup, *roles, *sites, receipt, output))
      return EXIT_SUCCESS;
    if (failure.values) receipt = *failure.values;
    return Refused(output, receipt, InspectionError::kPrepare, PreparationClass(failure.kind),
        failure.values ? ValueRouteError::kTreeStage : ValueRouteError::kContextStage,
        static_cast<unsigned>(failure.kind), failure.pc);
  }
  // This inspection buffer is bounded independently from printer scratch.
  constexpr std::size_t kInspectionSourceBytes = 4 * 1024 * 1024;
  std::ostringstream source;
  receipt = function->Receipt();
  const auto attributes = abc::DecodeMethodAttributes(method.access_flags, header.profile);
  const auto* flags = std::get_if<abc::MethodAttributes>(&attributes);
  if (!flags) return Refused(output, receipt, InspectionError::kEmission,
      RouteFailureClass::kInvalidInput, ValueRouteError::kPrintStage);
  const auto* creation_site = function->ClassCreation();
  if (!creation_site) return Refused(output, receipt, InspectionError::kMissingSite);
  const auto site = *creation_site;
  const ClassMethod shape{{site.target, site.kind, site.length}, *flags, function->Frame(),
      site.placement, function->Name(), {}, EffectiveMethodKind::kOrdinary};
  auto printing = WriteClassMethod(shape, std::move(*function), source,
      GeneratedOffset{0}, {kInspectionSourceBytes});
  const auto* emission = std::get_if<FunctionEmission>(&printing);
  if (!emission) {
    if (const auto* shape_error = std::get_if<FunctionEmitError>(&printing))
      return Refused(output, receipt, InspectionError::kEmission,
          RouteFailureClass::kInvariantViolation, ValueRouteError::kPrintStage,
          static_cast<unsigned>(*shape_error));
    const auto error = std::get<TreePrintFailure>(printing);
    receipt.failure=FamilyRouteFailure(FamilyEmitFailure{error});
    return Refused(output, receipt, InspectionError::kPrint, PrintClass(error),
        ValueRouteError::kPrintStage, static_cast<unsigned>(error));
  }
  if (file.CheckUnchanged()) return Refused(output, receipt, InspectionError::kChanged,
      RouteFailureClass::kInvalidInput, ValueRouteError::kPrintStage);
  receipt = emission->Receipt();
  // The method segment is complete; the containing record still has open
  // obligations. These are different scopes, not competing coverage claims.
  const auto serialized = SerializeRouteReceipt(receipt);
  const auto* text = std::get_if<std::string>(&serialized);
  if (!text) return EXIT_FAILURE;
  output << "{\"route_receipt\":" << *text
         << ",\"source_complete\":false,\"executable\":false,\"method_slice_complete\":true"
         << ",\"fragment\":\"class_member\",\"creation\":";
  const auto& creation = *emission->Function().ClassCreation();
  output << nlohmann::json{{"creator", creation.creator.value}, {"pc", creation.pc.value},
      {"literal", creation.literal.value}, {"property", creation.property},
      {"placement", creation.placement == abc::ClassPlacement::kStatic ? "static" : "prototype"}};
  const auto& abi = emission->Function().Abi();
  output << ",\"abi\":{\"layout\":" << nlohmann::json(ParameterLayoutName(abi.layout)) << ",\"length\":" << abi.length
         << ",\"receiver\":" << nlohmann::json{{"operands", abi.receiver.operands},
              {"frame_reads", abi.frame_receiver_reads}, {"references", abi.receiver.references}}
         << ",\"callable\":" << nlohmann::json(AbiObservationName(abi.callable))
         << ",\"frame_function_reads\":" << abi.frame_function_reads
         << ",\"self_references\":" << abi.self_references
         << ",\"new_target\":" << nlohmann::json(AbiObservationName(abi.new_target))
         << ",\"arguments\":" << nlohmann::json(AbiObservationName(abi.arguments)) << ",\"parameters\":";
  output << '[';
  for (std::size_t i = 0; i < abi.parameters.size(); ++i) {
    if (i) output << ',';
    const auto& use = abi.parameters[i];
    output << nlohmann::json{{"symbol", use.symbol.value}, {"operands", use.reads.operands},
        {"references", use.reads.references}, {"writes", use.writes}};
  }
  output << ']';
  output << "},\"destination\":" << nlohmann::json{{"begin", emission->Destination().begin}, {"end", emission->Destination().end}}
         << ",\"source\":" << nlohmann::json(source.view()) << ",\"positions\":";
  abcd::tools::WriteTreePositions(output, emission->Function().Tree(), emission->Positions());
  output << "}\n";
  return EXIT_FAILURE;  // Incomplete record coverage, even after fragment printing.
}
