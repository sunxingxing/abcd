#include "abcd/source/record_source.h"

#include <algorithm>
#include <new>
#include <stdexcept>

#include "record_tree.h"
#include "commonjs_tree.h"
#include "method_timing.h"
#include "script_tree.h"
#include "sendable_metadata.h"
#include "shared_module.h"

namespace abcd::source {
RecordSourceResult BuildRecordSource(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::RecordInfo& record, const RecordModuleContext& context,
    const analysis::MethodRoleIndex& roles, RecordProgramBudget budget,
    const RouteInputIdentity& identity,
    const analysis::FunctionCreationSites* functions, const analysis::ClassMethodSites* classes,
    RecordPrintDiagnostics* diagnostics, SlowMethodObserver slow_method,
    const HostOperationBindings* host, RecordSourceMode mode, RecordPositionOutput positions) {
  using Error = RecordProgramError;
  const auto fail = [](Error kind) { return RecordProgramFailure{kind, {}}; };
  const auto fail_with = [&](Error kind, auto cause) {
    auto result = fail(kind); AppendFailureCause(result.causes, cause); return result;
  };
  const auto metadata = [&](abc::MetadataError kind) {
    switch (kind) {
      case abc::MetadataError::kResourceLimit: return fail_with(Error::kResourceLimit, kind);
      case abc::MetadataError::kRead: return fail_with(Error::kRead, kind);
      case abc::MetadataError::kFileChanged: return fail_with(Error::kFileChanged, kind);
      default: return fail_with(Error::kModule, kind);
    }
  };
  try {
    if (header.kind != abc::AbcKind::kDynamic ||
        !SupportsRecordProgramProfile(header.profile)) return fail(Error::kProfile);
    const auto module = context.ForOwner(file, record.offset);
    const auto attributes = abc::ReadMergedRecordAttributes(file, header, index,
        record, {std::min(budget.strings.bytes, budget.bytes)});
    const auto* flags = std::get_if<abc::RecordAttributes>(&attributes);
    if (!flags) {
      const auto& error = std::get<abc::AttributeFailure>(attributes);
      if (error.metadata_error) return metadata(*error.metadata_error);
      return fail_with(error.kind == abc::AttributeError::kFileChanged
          ? Error::kFileChanged : Error::kModule, error.kind);
    }
    const bool common_js = flags->common_js.value_or(false);
    if (mode == RecordSourceMode::kBindingDraft && (common_js || !module))
      return fail(Error::kModule);
    if (common_js && (!context.Attributes(file, record.offset) || flags->module ||
                      flags->shared.value_or(false)))
      return fail_with(Error::kModule, RecordModuleKindError::kCommonJs);
    if (!module && !common_js && !GlobalScripts(identity.contract))
      return fail_with(Error::kModule, RecordModuleProofError::kOwner);
    if (flags->shared.value_or(false)) {
      const auto shared=SharedModuleProof::Build(context,file,record.offset,identity.contract);
      if(const auto* failure=std::get_if<SharedModuleFailure>(&shared)) {
        auto result = fail_with(Error::kModule, RecordModuleKindError::kShared);
        result.shared_module = *failure;return result;
      }
    }
    if (flags->top_level_await.value_or(false)) return fail_with(Error::kModule, RecordModuleKindError::kTopLevelAwait);
    if (flags->json_content) return fail_with(Error::kModule, RecordModuleKindError::kJson);
    if (record.first_method > index.methods.size() ||
        record.method_count > index.methods.size() - record.first_method)
      return fail(Error::kEntry);
    const abc::MethodInfo* entry = nullptr;
    // Pinned PandaFileTranslator record-entry wire name, not semantic dispatch.
    constexpr std::string_view kEntryName = "func_main_0";
    for (const auto& method : std::span(index.methods).subspan(
             record.first_method, record.method_count)) {
      if (method.owner_offset != record.offset) return fail(Error::kEntry);
      if (method.name != kEntryName) continue;
      if (entry) return fail(Error::kEntry);
      entry = &method;
    }
    if (!entry || !entry->code) return fail(Error::kEntry);
    const auto position = lookup.Find(entry->offset);
    if (!position) return fail(Error::kEntry);
    MethodTimingSession timing(slow_method);
    if (common_js)
      return BuildCommonJsTree(file, header, index, record, context, *position,
                               identity, budget, lookup, roles, functions, classes, host);
    if (!module) return BuildScriptTree(file,header,index,record,context,*position,identity,budget,lookup,roles,functions,classes,host);
    auto result = BuildRecordTree(file, header, index, record, context, *position, identity,
                           budget, lookup, roles, functions, classes, diagnostics, host, mode, positions);
    // Enrich a real failed occurrence only. Complete records take no extra
    // planning path, and metadata diagnostics cannot replace the first cause.
    std::visit([&](auto& failed) {
      using T = std::decay_t<decltype(failed)>;
      if constexpr (!std::is_same_v<T, PrintedSource>) {
        auto& detail = [&]() -> auto& {
          if constexpr (std::is_same_v<T, RouteRefusal>) return failed.failure;
          else return failed;
        }();
        if(detail.sendable) { detail.sendable->record=record.offset;return; }
        const auto* creation = detail.family_creation &&
            detail.family_creation->kind == FamilyCreationKind::kClass
            ? &detail.family_creation->location : nullptr;
        const auto method = creation ? creation->method : detail.method;
        const auto pc = creation ? creation->pc : detail.pc;
        if (!method || !pc) return;
        const auto read = ReadSendableMetadata(file, header, index, lookup, record.offset,
            *method, *pc, {budget.bytes > sizeof(result) ? budget.bytes - sizeof(result) : 0, analysis::kDefaultSemanticWork});
        if (const auto* ready = std::get_if<SendableMetadata>(&read)) {
          detail.sendable = ready->location;
          detail.sendable->kind = SendableOutput(identity.contract) == SendableOutputPolicy::kArkDirectiveV1 ?
              SendableError::kPreparationGate : SendableError::kOutputPolicy;
        } else {
          const auto& error = std::get<SendableFailure>(read);
          // pc is attached only after a Sendable creation was independently
          // decoded. Other failures do not gain a fabricated class diagnosis.
          if (error.pc) detail.sendable = error;
        }
        if (detail.sendable) detail.sendable->working_pc = creation ? creation->working_pc : detail.working_pc;
      }
    }, result);
    return result;
  } catch (const MethodTimeout& timeout) {
    RouteFailure failure{RouteFailureClass::kTimeout, ValueRouteError::kTreeStage};
    failure.method = timeout.method;
    failure.method_timeout = timeout;
    AppendFailureCause(failure.causes, timeout.kind);
    return RouteRefusal{std::move(failure)};
  } catch (const RecordProgramFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return fail(Error::kAllocationFailure);
  } catch (const std::length_error&) {
    return fail(Error::kAllocationFailure);
  }
}
}  // namespace abcd::source
