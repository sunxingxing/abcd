// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/record_source.h"

#include <algorithm>
#include <array>
#include <new>
#include <stdexcept>

#include "record_tree.h"
#include "patch_module.h"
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
    const analysis::MethodRoleIndex& roles,
    const RouteInputIdentity& identity,
    const analysis::FunctionCreationSites* functions, const analysis::ClassMethodSites* classes, SlowMethodObserver slow_method,
    const HostOperationBindings* host, RecordSourceMode mode, RecordPositionOutput positions) {
  const RecordContext bound(file, header, index, lookup, record, context);
  return RecoverRecord(bound, roles, identity, functions, classes, slow_method, host, mode, positions);
}

RecordSourceResult RecoverRecord(
    const RecordContext& bound, const analysis::MethodRoleIndex& roles, const RouteInputIdentity& identity,
    const analysis::FunctionCreationSites* functions, const analysis::ClassMethodSites* classes,
    SlowMethodObserver slow_method, const HostOperationBindings* host, RecordSourceMode mode,
    RecordPositionOutput positions) {
  const auto& file = bound.file;
  const auto& header = bound.header;
  const auto& index = bound.index;
  const auto& lookup = bound.lookup;
  const auto& record = bound.record;
  const auto& context = bound.context;
  using Error = RecordProgramError;
  const auto fail = [](Error kind) { return RecordProgramFailure{kind, {}}; };
  const auto fail_with = [&](Error kind, auto cause) {
    auto result = fail(kind); AppendFailureCause(result.causes, cause); return result;
  };
  try {
    if (header.kind != abc::AbcKind::kDynamic ||
        !SupportsRecordProgramProfile(header.profile)) return fail(Error::kProfile);
    if (file.Size() != header.file_size || file.CheckUnchanged())
      return fail_with(Error::kFileChanged, abc::MetadataError::kFileChanged);
    const auto* flags = bound.attributes;
    if (!flags) return fail_with(Error::kModule, RecordModuleProofError::kOwner);
    const auto& module = bound.module;
    const bool common_js = flags->common_js.value_or(false);
    if (mode == RecordSourceMode::kBindingDraft && (common_js || !module))
      return fail(Error::kModule);
    if (common_js && (flags->module || flags->shared.value_or(false)))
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
    if (flags->top_level_await.value_or(false) && (!module || common_js))
      return fail_with(Error::kModule, RecordModuleKindError::kTopLevelAwait);
    if (flags->json_content) return fail_with(Error::kModule, RecordModuleKindError::kJson);
    const auto position = bound.Entry();
    if (!position) {
      if (mode == RecordSourceMode::kVerified && !bound.HasEntry()) {
        if (auto patch = RecoverPatchModule(bound, identity)) return std::move(*patch);
      }
      return fail(Error::kEntry);
    }
    MethodTimingSession timing(slow_method);
    if (common_js)
      return BuildCommonJsTree(file, header, index, record, context, *position,
                               identity, lookup, roles, functions, classes, host, mode);
    if (!module) return BuildScriptTree(file,header,index,record.offset,bound.methods,context,*position,identity,lookup,roles,functions,classes,host);
    auto result = BuildRecordTree(bound, *position, identity, roles, functions, classes, host, mode, positions);
    if (const auto* refused = std::get_if<RouteRefusal>(&result);
        mode == RecordSourceMode::kVerified && refused && refused->failure.pc &&
        refused->failure.method == index.methods[position->value].offset) {
      const auto& code = *index.methods[position->value].code;
      const auto pc = refused->failure.pc->value;
      std::array<std::uint8_t, abc::kMaxInstructionBytes> bytes{};
      const auto start = static_cast<std::uint64_t>(code.instruction_offset.value) + pc;
      if (pc < code.instruction_bytes) {
        auto input = std::span(bytes).first(std::min<std::size_t>(bytes.size(), code.instruction_bytes - pc));
        if (file.ReadAt(start, input)) return fail(Error::kRead);
        const auto decoded = abc::DecodeInstruction(input, header.profile);
        if (const auto* ins = std::get_if<abc::DecodedInstruction>(&decoded);
            ins && (ins->opcode == abc::Opcode::kWIDE_STPATCHVAR_PREF_IMM16 ||
                    ins->opcode == abc::Opcode::kWIDE_LDPATCHVAR_PREF_IMM16)) {
          if (auto patch = RecoverPatchModule(bound, identity)) return std::move(*patch);
        }
      }
    }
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
            *method, *pc);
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
  } catch (const RecordProgramFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return fail(Error::kAllocationFailure);
  } catch (const std::length_error&) {
    return fail(Error::kAllocationFailure);
  }
}
}  // namespace abcd::source
