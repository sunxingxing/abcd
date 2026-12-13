// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_module_reads.h"
#include "module_binding_name.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/corpus/abc_file.h"
#include "abcd/abc/string_entity.h"

namespace abcd::source {
std::vector<abc::EntityOffset> DecodeLocalSlots(
    const corpus::AbcFile& file, const abc::Header& header, const abc::ModuleInfo& module) {
  std::vector<abc::EntityOffset> slots;
  // v7 ModuleDataAccessor::EnumerateLocalExportEntry compares decoded string
  // contents, not entity IDs. Decode each distinct entity once, then walk
  // original table order; sorting names would incorrectly merge distant slots.
  std::vector<abc::EntityOffset> entities;
  entities.reserve(module.local_exports.size());
  for (const auto& entry : module.local_exports) { entities.push_back(entry.local); }
  std::sort(entities.begin(), entities.end());
  const auto end = std::unique(entities.begin(), entities.end());
  entities.erase(end, entities.end());
  std::vector<std::u16string> names;
  names.reserve(entities.size());
  for (const auto entity : entities) {
    auto parsed = abc::ReadStringEntity(file, header, entity);
    if (const auto* error = std::get_if<abc::MetadataError>(&parsed)) throw *error;
    auto name = std::get<std::u16string>(std::move(parsed));
    names.push_back(std::move(name));
  }
  slots.reserve(module.local_exports.size());
  std::optional<std::size_t> previous;
  for (const auto& entry : module.local_exports) {
    const auto found = std::lower_bound(entities.begin(), entities.end(), entry.local);
    const auto name = static_cast<std::size_t>(found - entities.begin());
    bool equal = previous && *previous == name;
    if (previous && !equal) {
      equal = names[*previous] == names[name];
    }
    if (!equal) slots.push_back(entry.local);
    previous = name;
  }
  return slots;
}
namespace {
using Error = ModuleReadError;
class ReadResolver {
 public:
  ReadResolver(const corpus::AbcFile& file, const abc::Header& header,
      const abc::ModuleInfo* module, const analysis::ValueProgram& graph,
      SourceContract contract)
      : file_(file), header_(header), module_(module), graph_(graph),
        contract_(contract) {}
  ModuleReads Resolve(const RecordModuleContext* context) {
    if (file_.Size() != header_.file_size || file_.CheckReadConsistency())
      throw abc::MetadataError::kFileChanged;
    if (graph_.ops.size() > std::numeric_limits<std::uint32_t>::max())
      throw Error::kResourceLimit;
    std::size_t count = 0;
    bool local = false;
    for (const auto& op : graph_.ops) {
      if (op.life != analysis::ValueLife::kLive) continue;
      if (const auto* read = std::get_if<analysis::ValueModuleRead>(&op.operation)) {
        ++count;
        local |= read->space == analysis::ModuleSpace::kLocal;
      }
    }
    if (count && !module_) throw Error::kMissingModule;
    result_.bindings.reserve(count);
    SharedLocalSlots shared;
    std::vector<abc::EntityOffset> decoded;
    if (local) {
      if (context) {
        shared = RecordModuleNames::LocalSlots(*context, file_, header_, *module_);
        locals_ = *shared;
      } else {
        decoded = DecodeLocalSlots(file_, header_, *module_);
        locals_ = decoded;
      }
    }
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto* read = std::get_if<analysis::ValueModuleRead>(&op.operation);
      if (!read) continue;
      try {
        auto canonical = *read;
        auto target = Target(canonical);
        result_.bindings.push_back({{static_cast<std::uint32_t>(i)}, *read, std::move(target), canonical.slot});
      } catch (Error error) {
        const auto pc = op.origin.value < graph_.origins.size()
            ? std::optional{graph_.origins[op.origin.value].pc} : std::nullopt;
        throw ModuleReadFailure{error, pc};
      }
    }
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    result_.revision = graph_.revision;
    result_.cfg_revision = graph_.cfg_revision;
    return std::move(result_);
  }
 private:
  abc::EntityOffset Request(abc::ModuleRequestId request) const {
    if (request.value >= module_->requests.size()) throw Error::kRequest;
    return module_->requests[request.value];
  }
  void Loading(analysis::ValueModuleRead read, abc::ModuleRequestId request) const {
    if (request.value >= module_->requests.size()) throw Error::kRequest;
    if (!module_->request_phases.empty() && module_->request_phases.size() != module_->requests.size())
      throw Error::kRequestPhases;
    const bool lazy = !module_->request_phases.empty() &&
        module_->request_phases[request.value] == abc::ModuleRequestPhase::kLazy;
    if (lazy != (read.loading == analysis::ModuleLoading::kLazy)) throw Error::kBinding;
    if (!IsSourceContract(contract_)) throw Error::kContract;
  }
  // GETMODULENAMESPACE names a request, not an import-binding slot. Every
  // namespace alias of that request has the same module Namespace identity
  // (OH7 SourceTextModule::GetModuleNamespace, js_module_source_text.cpp).
  // Choose its first source alias once; retain every import declaration and
  // ordinary slot read. Missing namespace entries still have no binding.
  void NamespaceRequests() {
    if (namespace_ready_) return;
    namespace_ready_ = true;
    constexpr std::uint32_t kAbsent = std::numeric_limits<std::uint32_t>::max();
    if (module_->namespace_imports.size() >= kAbsent) throw Error::kResourceLimit;
    namespace_by_request_.assign(module_->requests.size(), kAbsent);
    for (std::size_t i = 0; i < module_->namespace_imports.size(); ++i) {
      const auto request = module_->namespace_imports[i].request.value;
      if (request >= namespace_by_request_.size()) throw Error::kRequest;
      auto& entry = namespace_by_request_[request];
      if (entry == kAbsent) entry = static_cast<std::uint32_t>(i);
    }
  }
  ModuleReadTarget Target(analysis::ValueModuleRead& read) {
    if (read.request_namespace) {
      if (!ModuleNamespaces(contract_)) throw Error::kContract;
      if (read.space != analysis::ModuleSpace::kExternal ||
          read.loading != analysis::ModuleLoading::kOrdinary ||
          read.domain != analysis::ModuleDomain::kOrdinary) throw Error::kBinding;
      NamespaceRequests();
      if (read.slot.value >= namespace_by_request_.size()) throw Error::kRequest;
      const auto index = namespace_by_request_[read.slot.value];
      if (index >= module_->namespace_imports.size()) throw Error::kBinding;
      const auto canonical = module_->imports.size() + index;
      if (canonical > std::numeric_limits<std::uint16_t>::max()) throw Error::kSlot;
      read.slot = {static_cast<std::uint16_t>(canonical)};
      read.request_namespace = false;
    }
    const std::size_t slot = read.slot.value;
    switch (read.domain) {
      case analysis::ModuleDomain::kOrdinary: break;
      case analysis::ModuleDomain::kSendable:
        if (SendableOutput(contract_) != SendableOutputPolicy::kArkDirectiveV1) throw Error::kContract;
        // Sendable reads resolve the same module record: an external import
        // (ordinary or lazy) or a local binding of this module.
        if (read.space == analysis::ModuleSpace::kLocal && read.loading != analysis::ModuleLoading::kOrdinary)
          throw Error::kBinding;
        break;
    }
    switch (read.space) {
      case analysis::ModuleSpace::kLocal:
        if (read.loading != analysis::ModuleLoading::kOrdinary) throw Error::kBinding;
        if (slot >= locals_.size()) throw Error::kSlot;
        return LocalModuleBinding{locals_[slot]};
      case analysis::ModuleSpace::kExternal:
        // ModuleDataAccessor::EnumerateImportEntry appends namespace entries.
        if (slot < module_->imports.size()) {
          const auto& entry = module_->imports[slot];
          Loading(read, entry.request);
          return ImportedModuleBinding{entry.request, Request(entry.request), entry.local, entry.imported};
        }
        if (slot - module_->imports.size() >= module_->namespace_imports.size()) throw Error::kSlot;
        const auto& entry = module_->namespace_imports[slot - module_->imports.size()];
        Loading(read, entry.request);
        if (read.loading == analysis::ModuleLoading::kLazy) throw Error::kModuleKind;
        return NamespaceModuleBinding{entry.request, Request(entry.request), entry.local};
    }
    throw Error::kSlot;
  }
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::ModuleInfo* module_;
  const analysis::ValueProgram& graph_;
  SourceContract contract_;
  ModuleReads result_;
  std::span<const abc::EntityOffset> locals_;
  std::vector<std::uint32_t> namespace_by_request_;
  bool namespace_ready_ = false;
};
std::variant<ModuleReads, ModuleReadFailure> ResolveReads(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::ModuleInfo* module, const analysis::ValueProgram& graph, SourceContract contract,
    const RecordModuleContext* context) {
  try { return ReadResolver(file, header, module, graph, contract).Resolve(context);
  } catch (const ModuleReadFailure& error) { return error;
  } catch (Error error) { return ModuleReadFailure{error};
  } catch (abc::MetadataError error) { return ModuleReadFailure{error};
  } catch (const std::bad_alloc&) { return ModuleReadFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return ModuleReadFailure{Error::kResourceLimit}; }
}
}  // namespace

std::variant<ModuleReads, ModuleReadFailure> ResolveModuleReads(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::ModuleInfo* module, const analysis::ValueProgram& graph, SourceContract contract) {
  return ResolveReads(file, header, module, graph, contract, nullptr);
}
std::variant<ModuleReads, ModuleReadFailure> ResolveRecordModuleReads(
    const corpus::AbcFile& file, const abc::Header& header, const abc::ModuleInfo* module,
    const analysis::ValueProgram& graph, SourceContract contract, const RecordModuleContext& context) {
  return ResolveReads(file, header, module, graph, contract, &context);
}
}  // namespace abcd::source
