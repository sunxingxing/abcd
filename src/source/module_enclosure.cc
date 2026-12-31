// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "tree_print_trace.h"
#include "abcd/source/module_enclosure.h"
#include "shared_module.h"
#include "module_binding_name.h"
#include "module_reads.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/source/global_reference.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::source {
namespace {
using Error = ModuleEnclosureError;
void Require(bool condition, Error error) { if (!condition) throw error; }
bool Matches(const RouteInputIdentity& identity, const abc::Header& header) {
  return identity.file_size == header.file_size && identity.profile == header.profile &&
      identity.abc_version == header.version;
}
template <class A, class B> bool Less(A a, B b) {
  return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](auto x, auto y) {
    return static_cast<std::make_unsigned_t<decltype(x)>>(x) <
        static_cast<std::make_unsigned_t<decltype(y)>>(y);
  });
}
template <class A, class B> bool Equal(A a, B b) { return !Less(a, b) && !Less(b, a); }
bool Contains(std::span<const std::string_view> names, std::u16string_view name) {
  const auto found = std::lower_bound(names.begin(), names.end(), name,
      [&](auto a, auto b) { return Less(a, b); });
  return found != names.end() && Equal(*found, name);
}
}  // namespace

std::variant<ModuleEnclosure, ModuleEnclosureError> ModuleEnclosure::Build(
    const corpus::AbcFile& file, const abc::Header& header,
    const RecordModuleContext& context, RouteInputIdentity identity,
    ModuleOwnerId owner, ModuleBindingNames* names) {
  try {
    Require(Matches(identity, header) && file.Size() == identity.file_size, Error::kIdentity);
    const auto module = context.ForOwner(file, context.record());
    Require(module != nullptr, Error::kMissingModule);
    Require(!file.CheckReadConsistency(), Error::kFileChanged);
    ModuleEnclosure result(context, identity, owner, module->imports);
    result.storage_ = context.Storage(file, context.record());
    if(const auto* flags=context.Attributes(file,context.record());flags&&flags->shared.value_or(false)) {
      const auto proof=SharedModuleProof::Build(context,file,context.record(),identity.contract);
      Require(std::holds_alternative<SharedModuleProof>(proof),Error::kModuleKind);
      Require(result.Shared(), Error::kModuleKind);
    }
    const auto count = module->imports.size() + module->namespace_imports.size();
    result.names_.reserve(count); result.sorted_.reserve(count);
    result.loadings_.reserve(count);
    Require(module->request_phases.empty() || module->request_phases.size()==module->requests.size(), Error::kRequestPhases);
    const auto loading = [&](abc::ModuleRequestId request) {
      Require(request.value<module->requests.size(),Error::kBinding);
      const bool lazy=!module->request_phases.empty()&&module->request_phases[request.value]==abc::ModuleRequestPhase::kLazy;
      Require(!lazy||IsSourceContract(identity.contract),Error::kContract);
      Require(!lazy || result.Shared() || context.OrdinarySynchronous(file, context.record()), Error::kModuleKind);
      result.has_lazy_ |= lazy;
      return lazy?analysis::ModuleLoading::kLazy:analysis::ModuleLoading::kOrdinary;
    };
    for(const auto& entry:module->imports)result.loadings_.push_back(loading(entry.request));
    for(const auto& entry:module->namespace_imports) {
      const auto kind=loading(entry.request);Require(kind==analysis::ModuleLoading::kOrdinary,Error::kModuleKind);
      result.loadings_.push_back(kind);
    }
    auto named = RecordModuleNames::Get(context, file, header);
    if (!std::holds_alternative<SharedBindingNames>(named)) {
      std::visit([&](auto error) {
        using T = decltype(error);
        if (error == T::kResourceLimit) throw Error::kResourceLimit;
        if constexpr (std::is_same_v<T, abc::MetadataError>) {
          if (error == T::kFileChanged) throw Error::kFileChanged;
          throw Error::kMetadata;
        } else {
          if (error == T::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kName;
        }
      }, std::get<ModuleBindingNameFailure>(named));
    }
    const auto& bindings = std::get<SharedBindingNames>(named);
    Require(bindings->imports.size() == count && bindings->import_evidence.size() == count, Error::kBinding);
    result.evidence_.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const auto& name = bindings->imports[i];
      result.names_.emplace_back(name.begin(), name.end());
      result.evidence_.push_back(bindings->import_evidence[i]);
    }
    for (const auto& name : result.names_) { result.sorted_.push_back(name); }
    std::sort(result.sorted_.begin(), result.sorted_.end(), [&](auto a, auto b) { return Less(a, b); });
    for (std::size_t i = 1; i < result.sorted_.size(); ++i)
      Require(!Equal(result.sorted_[i - 1], result.sorted_[i]), Error::kDuplicate);
    Require(!file.CheckReadConsistency(), Error::kFileChanged);
    if (names) *names = *bindings;
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}

ModuleImportResult ModuleEnclosure::WriteImports(const corpus::AbcFile& file,
    const abc::Header& header, std::ostream& output) const {
  const auto module = context_.ForOwner(file, context_.record());
  if (!module || !Matches(identity_, header) || file.CheckReadConsistency())
    return ModuleImportFailure{ModuleImportError::kString, context_.record(), {}};
  std::size_t prefix=0;
  if(Shared()) {
    const auto proof=SharedModuleProof::Build(context_,file,context_.record(),identity_.contract);
    if(!std::holds_alternative<SharedModuleProof>(proof))return ModuleImportFailure{ModuleImportError::kModuleKind,context_.record(),{}};
    constexpr std::string_view directive="\"use shared\";\n";
    output.write(directive.data(),directive.size());
    if(!output)return ModuleImportFailure{ModuleImportError::kWrite,context_.record(),{}};
    prefix=directive.size();
  }
  auto result=WriteModuleImports(file, header, *module, output, names_, identity_.contract);
  if(auto* bytes=std::get_if<std::size_t>(&result))*bytes+=prefix;
  return result;
}

std::variant<ModuleDestination, ModuleEnclosureError> VerifyModuleDestination(
    const FunctionTree& tree, abc::EntityOffset record, const GlobalScope* scope, ModuleRole role) {
  try {
    if (tree.modules.empty()) {
      Require(!tree.module_scope, Error::kBinding);
      for(const auto& node:tree.expressions) {
        if(const auto* read=std::get_if<SymbolExpr>(&node.expression))
          Require(read->loading==analysis::ModuleLoading::kOrdinary && read->domain==analysis::ModuleDomain::kOrdinary,Error::kBinding);
      }
      return ModuleDestination{};
    }
    Require(scope && scope->module_enclosure, Error::kMissingModule);
    const auto& enclosure = *scope->module_enclosure;
    Require(tree.identity == enclosure.Identity() && record == enclosure.Context().record(), Error::kIdentity);
    Require(tree.module_scope && tree.module_scope->value < tree.scopes.size() &&
        tree.scopes[tree.module_scope->value].kind == ScopeKind::kModule, Error::kBinding);
    Require(scope->module_local_evidence.empty() ||
        scope->module_local_evidence.size() == scope->module_local_names.size(), Error::kBinding);
    std::vector<analysis::ModuleLoading> loadings;
    std::vector<std::uint8_t> compatible_locals;
    const auto module_storage = enclosure.Storage();
    std::vector<bool> regular_imports;
    const bool stable_import = AssumesStableImport(tree.identity.profile, tree.identity.contract,
        tree.module_domain, analysis::ModuleSpace::kExternal, analysis::ModuleDomain::kSendable,
        analysis::ModuleLoading::kOrdinary, module_storage);
    const bool accepts_ordinary_local = tree.module_domain == analysis::ModuleDomain::kSendable &&
        CanProjectModuleRead(tree.identity.profile, tree.module_domain, analysis::ModuleSpace::kLocal,
            analysis::ModuleDomain::kOrdinary, module_storage);
    if(enclosure.HasLazy()) {loadings.reserve(tree.symbols.size());loadings.resize(tree.symbols.size(),analysis::ModuleLoading::kOrdinary);}
    for (const auto& alias : tree.modules) {
      Require(alias.target.owner == enclosure.Owner() && alias.target.symbol.value < enclosure.Names().size() + scope->module_local_names.size() &&
          alias.symbol.value < tree.symbols.size(), Error::kBinding);
      const auto& symbol = tree.symbols[alias.symbol.value];
      const auto slot = alias.target.symbol.value;
      const bool local = slot >= enclosure.Names().size();
      // Only a record-backed local alias can use this compatibility rule.
      // Index it in the existing alias pass, using the verified enclosure.
      if (local && accepts_ordinary_local) {
        if (compatible_locals.empty()) {
          compatible_locals.reserve(tree.symbols.size());
          compatible_locals.resize(tree.symbols.size());
        }
        compatible_locals[alias.symbol.value] = 1;
      }
      if (stable_import && slot < enclosure.RegularImports().size() && !alias.local &&
          alias.access == ModuleAccess::kReadOnly) {
        if (regular_imports.empty()) regular_imports.resize(tree.symbols.size());
        regular_imports[alias.symbol.value] = true;
      }
      if(!local && enclosure.HasLazy()) {Require(slot<enclosure.Loadings().size(),Error::kBinding);loadings[alias.symbol.value]=enclosure.Loadings()[slot];}
      const auto evidence = local && !scope->module_local_evidence.empty()
          ? scope->module_local_evidence[slot - enclosure.Names().size()] :
          local ? NameEvidence::kMetadata : enclosure.Evidence()[slot];
      Require(symbol.evidence == evidence && symbol.name.value < tree.names.size(), Error::kBinding);
      if (alias.local) {
        Require(role == ModuleRole::kInitializer && alias.access == ModuleAccess::kMutable &&
            alias.target.symbol.value >= enclosure.Names().size() && symbol.scope == tree.body_scope &&
            symbol.kind == BindingKind::kLocal && symbol.declaration == DeclarationKind::kLet, Error::kBinding);
      } else {
        Require((alias.access == ModuleAccess::kReadOnly || (local && alias.access == ModuleAccess::kMutable)) &&
            symbol.scope == *tree.module_scope && symbol.kind == BindingKind::kModule &&
            symbol.declaration == (alias.access == ModuleAccess::kMutable ? DeclarationKind::kLet : DeclarationKind::kConst), Error::kBinding);
      }
      const std::u16string_view name = tree.names[symbol.name.value];
      if (local) Require(Equal(name, std::u16string_view(
          scope->module_local_names[slot - enclosure.Names().size()])), Error::kName);
      else Require(Equal(name, std::string_view(enclosure.Names()[slot])), Error::kName);
      Require(local || !Contains(scope->record_bindings, name), Error::kShadowed);
      Require(!Contains(scope->enclosing_bindings, name) &&
          !Contains(scope->parameter_bindings, name) &&
          !Equal(name, scope->class_binding) && !Equal(name, scope->self_binding) &&
          (!scope->realm_binding || !Equal(name, scope->realm_binding->name)) &&
          (!scope->symbol_binding || !Equal(name, scope->symbol_binding->name)) &&
          (!scope->argument_snapshot_binding || !Equal(name, scope->argument_snapshot_binding->name)) &&
          !IsHostOperationName(scope, name), Error::kShadowed);
    }
    for(const auto& node:tree.expressions) {
      if(const auto* read=std::get_if<SymbolExpr>(&node.expression)) {
        Require(read->symbol.value<tree.symbols.size(),Error::kBinding);
        const bool module=tree.symbols[read->symbol.value].kind==BindingKind::kModule;
        const auto owner = module ? tree.module_domain : analysis::ModuleDomain::kOrdinary;
        if (read->domain != owner) {
          const auto space = module && !compatible_locals.empty() && compatible_locals[read->symbol.value] ?
              analysis::ModuleSpace::kLocal : analysis::ModuleSpace::kExternal;
          const bool regular = module && !regular_imports.empty() && regular_imports[read->symbol.value];
          Require(CanProjectModuleRead(tree.identity.profile, owner, space, read->domain, module_storage) ||
              (regular && !read->approximate_import && AssumesStableImport(tree.identity.profile,
                  tree.identity.contract, owner, space, read->domain, read->loading, module_storage)),
              Error::kBinding);
        }
        Require(enclosure.HasLazy() ? read->symbol.value<loadings.size()&&read->loading==loadings[read->symbol.value] : read->loading==analysis::ModuleLoading::kOrdinary,Error::kBinding);
      }
    }
    return ModuleDestination{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
