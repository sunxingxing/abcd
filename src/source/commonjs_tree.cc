// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include "commonjs_tree.h"

#include <algorithm>
#include <array>

#include "abcd/abc/call_type.h"
#include "family_print.h"
#include "family_route_failure.h"
#include "family_tree.h"
#include "method_timing.h"
#include <sstream>
#include "record_host.h"

namespace abcd::source {
namespace {
// OpenHarmony-v7.0-Release EcmaVM::CJSExecution and ParseCommonjs agree on
// the ordered loader parameters. The recovered outer body still owns the
// actual Reflect.apply lookup, arguments, and call into its nested wrapper.
constexpr std::array<std::string_view, 5> kHostArguments{
    "exports", "require", "module", "__filename", "__dirname"};
constexpr auto kHostBindings = [] {
  std::array<std::string_view, kHostArguments.size() + 1> names{};
  std::copy(kHostArguments.begin(), kHostArguments.end(), names.begin());
  names.back() = "arguments";
  std::sort(names.begin(), names.end());
  return names;
}();
constexpr std::string_view kPrefix = "\"use strict\";\n(";
constexpr std::size_t kEnvelopeBytes = [] {
  std::size_t bytes = kPrefix.size() + std::string_view{")();\n"}.size();
  for (std::size_t i = 0; i < kHostArguments.size(); ++i)
    bytes += kHostArguments[i].size() + (i ? std::string_view{", "}.size() : 0);
  return bytes;
}();

bool ObservesLoaderFrame(const analysis::ValueProgram& graph) {
  // The direct emitted call has the same actual arguments and new.target as
  // the VM entry. Its receiver and function object may differ. Check live
  // explicit uses and implicit frame reads, independent of register layout.
  for (const auto& use : graph.uses) {
    if (use.life != analysis::ValueLife::kLive) continue;
    const auto* value = std::get_if<analysis::ValueId>(&use.operand);
    if (!value) continue;
    const auto* entry = std::get_if<analysis::EntryDefinition>(
        &graph.values[value->value].origin);
    if (entry && (std::holds_alternative<analysis::ReceiverEntry>(*entry) ||
                  std::holds_alternative<analysis::CallableEntry>(*entry)))
      return true;
  }
  return std::any_of(graph.ops.begin(), graph.ops.end(), [](const auto& op) {
    return op.life == analysis::ValueLife::kLive &&
           (std::holds_alternative<analysis::ValueFrameThis>(op.operation) ||
            std::holds_alternative<analysis::ValueThisProperty>(op.operation) ||
            std::holds_alternative<analysis::ValueFrameFunction>(op.operation));
  });
}
}  // namespace

RecordSourceResult BuildCommonJsTree(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, const HostOperationBindings* host, RecordSourceMode mode) {
  using Error = RecordProgramError;
  const auto& method = index.methods[entry.value];
  const auto fail = [&](Error error) {
    RecordProgramFailure failure{error, {}};
    failure.method = method.offset;
    return failure;
  };
  try {
    if (!functions) return fail(Error::kFunction);
    const auto call = abc::ReadCallType(file, header, index, method.annotations);
    if (const auto* error = std::get_if<abc::MetadataError>(&call)) {
      auto failure = fail(*error == abc::MetadataError::kResourceLimit
                              ? Error::kResourceLimit : Error::kRead);
      AppendFailureCause(failure.causes, *error);
      return failure;
    }
    const auto framed = abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(std::get<abc::CallType>(call).value));
    const auto* frame = std::get_if<abc::FrameLayout>(&framed);
    if (!frame || frame->parameters != kHostArguments.size()) return fail(Error::kFrame);
    const FunctionContext root(EntryTreeContext{
        identity, entry, method.offset, *frame, RecordEntryKind::kCommonJs});
    const ModuleOwnerId owner{record.offset.value};
    auto globals = RecordHostScope(host);
    globals.enclosing_bindings = kHostBindings;
    globals.record_context = &context;
    const auto build = [&] {
      auto read = ReadFunctionFamily(file, header, index, lookup, roles, *functions,
          entry, identity, &context, &root, owner,
          FamilyClassMode::kRetainDescendants, nullptr, {}, nullptr, classes, nullptr,
          ClassRootBinding::kBind, FamilySourceDestination::kUnspecified, SelectIteratorSurface(&globals));
      if (const auto* error = std::get_if<FamilyFileFailure>(&read))
        throw RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      auto family = std::get<FileFamily>(std::move(read));
      auto& function = family.members.front().function;
      {
        MethodTiming timing(method.offset, function.Elapsed());
        if (ObservesLoaderFrame(function.Graph())) throw fail(Error::kFrame);
        timing.Finish();
      }
      return BuildFileFamilyTrees(file, header, index, std::move(family),
          root, &context, owner, &lookup,
          RecoveryMode::kCompleteOnly, nullptr, &globals);
    };
    auto built = build();
    bool reflect = false;
    if (const auto* error = std::get_if<FamilyTreeFailure>(&built)) {
      auto refusal = RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      const auto& reason = refusal.failure;
      if (host || mode != RecordSourceMode::kVerified || identity.contract != SourceContract::kLanguageSourceV10 ||
          !reason.call_reference || !NeedsSavedReceiver(*reason.call_reference))
        return refusal;
      // Building consumes the family. The explicit receiver changes the
      // evaluation plan, so rebuild once against the same loader context.
      globals.receiver_call_binding = &kProjectedReceiver;
      built = build();
      if (std::holds_alternative<FamilyTreeFailure>(built)) return refusal;
      reflect = true;
    }
    auto& tree = std::get<ConstructedFamily>(built);
    auto destination = VerifyFamilyDestination(tree, &globals);
    if (const auto* error = std::get_if<FamilyEnclosureFailure>(&destination))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    // This publication consumes source text. Variable recovery still needs
    // the original correspondence, while family and instruction verification
    // have finished with the remaining per-method rows.
    tree.ReleaseWorkingFlows();
    for (auto& member : tree.members) member.sources.reset();
    std::ostringstream output;
    output << kPrefix;
    if (!host && mode == RecordSourceMode::kVerified && identity.contract == SourceContract::kLanguageSourceV10)
      globals.family_destination = FamilySourceDestination::kCommonJs;
    auto result = PrintFamilyDraft(tree, output, &globals, FamilyPositionRetention::kWhilePrinting);
    if (const auto* error = std::get_if<TreePrintFailure>(&result)) throw *error;
    const auto& printed = std::get<PrintedFamilyDraft>(result);
    PrintedSource source;
    for (const auto& member : printed.members) {
      if (member.arkts) throw TreePrintFailure{TreePrintError::kUnsupportedContext};
      source.incomplete |= member.incomplete;
      source.approximate |= member.approximate;
    }
    output << ")(";
    for (std::size_t i = 0; i < kHostArguments.size(); ++i) {
      if (i) output << ", ";
      output << kHostArguments[i];
    }
    output << ");\n";
    if (!output || output.view().size() != printed.bytes + kEnvelopeBytes) return fail(Error::kWrite);
    auto operations = printed.host_operations;
    if (reflect && operations.Contains(HostOperation::kCallReceiver)) {
      output << kReceiverDeclaration;
      if (!output) return fail(Error::kWrite);
      operations.Remove(HostOperation::kCallReceiver);
      source.approximate = true;
    }
    if (file.CheckUnchanged()) return fail(Error::kFileChanged);
    source.contract = identity.contract;
    source.host_operations = RecordHostRequirements(operations, globals);
    source.text = SourceText(std::move(output).str());
    return source;
  } catch (const RouteRefusal& refusal) {
    return refusal;
  } catch (const RecordProgramFailure& failure) {
    return failure;
  } catch (const TreePrintFailure& error) {
    auto failure = fail(error.kind == TreePrintError::kOutputLimit ? Error::kOutputLimit :
        error.kind == TreePrintError::kResourceLimit ? Error::kResourceLimit :
        error.kind == TreePrintError::kWrite ? Error::kWrite : Error::kValue);
    AppendFailureCause(failure.causes, error.kind);
    failure.printing = error;
    return failure;
  }
}
}  // namespace abcd::source
