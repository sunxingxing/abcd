#include "abcd/source/global_reference.h"

#include <algorithm>
#include "abcd/analysis/global_access.h"
#include "abcd/source/scalar_expression.h"

namespace abcd::source {
std::optional<std::u16string_view> ResolveArgumentSnapshotBinding(const GlobalScope* scope) {
  if (!scope || !scope->argument_snapshot_binding ||
      !IsSourceIdentifier(scope->argument_snapshot_binding->name)) return {};
  switch (scope->argument_snapshot_binding->abi) {
    case ArgumentSnapshotAbi::kV7CurrentSlots: return scope->argument_snapshot_binding->name;
  }
  return {};
}
std::optional<std::u16string_view> ResolveSymbolBinding(const GlobalScope* scope) {
  if (!scope || !scope->symbol_binding || !IsSourceIdentifier(scope->symbol_binding->name)) return {};
  return scope->symbol_binding->name;
}
std::optional<std::u16string_view> ResolveIteratorBinding(const GlobalScope* scope, IteratorHostOperation operation) {
  if (!scope || !scope->iterator_bindings) return {};
  const auto& bindings = *scope->iterator_bindings;
  if (bindings.acquire == bindings.check_object) return {};
  std::u16string_view name;
  switch (operation) {
    case IteratorHostOperation::kAcquire: name = bindings.acquire; break;
    case IteratorHostOperation::kCheckObject: name = bindings.check_object; break;
  }
  if (name.empty() || !IsSourceReferenceIdentifier(name) || name == u"arguments" || name == u"eval" ||
      (scope->receiver_call_binding && name == scope->receiver_call_binding->name)) return {};
  return name;
}
bool IsIteratorBindingName(const GlobalScope* scope, std::u16string_view name) {
  return scope && scope->iterator_bindings && !name.empty() &&
      (name == scope->iterator_bindings->acquire || name == scope->iterator_bindings->check_object);
}
std::optional<std::u16string_view> ResolveHostOperation(const GlobalScope* scope, HostOperation operation) {
  switch (operation) {
    case HostOperation::kAcquireIterator: return ResolveIteratorBinding(scope, IteratorHostOperation::kAcquire);
    case HostOperation::kCheckObject: return ResolveIteratorBinding(scope, IteratorHostOperation::kCheckObject);
    case HostOperation::kCallReceiver:
      if (!scope || !scope->receiver_call_binding) return {};
      const auto name = scope->receiver_call_binding->name;
      if (!IsSourceReferenceIdentifier(name) || name == u"arguments" || name == u"eval" ||
          IsIteratorBindingName(scope, name)) return {};
      return name;
  }
  return {};
}
bool IsHostOperationName(const GlobalScope* scope, std::u16string_view name) {
  return IsIteratorBindingName(scope, name) ||
      (scope && scope->receiver_call_binding && !name.empty() && name == scope->receiver_call_binding->name);
}
std::optional<RealmBindingView> ResolveRealmBinding(const GlobalScope* scope) {
  if (!scope) return {};
  if (scope->realm_binding) {
    const auto name = scope->realm_binding->name;
    if (!IsSourceIdentifier(name) || name == u"arguments") return {};
    return RealmBindingView{RealmBindingOrigin::kExplicitHost, name};
  }
  return RealmBindingView{RealmBindingOrigin::kStableGlobalThis, u"globalThis"};
}
namespace {
bool EqualsAscii(std::u16string_view name, std::string_view ascii) {
  return name.size() == ascii.size() &&
         std::equal(name.begin(), name.end(), ascii.begin());
}
bool ContainsAscii(std::span<const std::string_view> bindings,
                   std::u16string_view name) {
  const auto found = std::lower_bound(
      bindings.begin(), bindings.end(), name,
      [](std::string_view binding, std::u16string_view candidate) {
        return std::lexicographical_compare(binding.begin(), binding.end(),
                                            candidate.begin(), candidate.end(),
                                            [](char left, char16_t right) {
                                              return static_cast<unsigned char>(left) <
                                                     right;
                                            });
      });
  return found != bindings.end() && EqualsAscii(name, *found);
}
}  // namespace

std::string_view ImportBinding(const GlobalScope* scope, std::size_t slot) {
  return scope && slot < scope->import_bindings.size()
      ? std::string_view{scope->import_bindings[slot]} : std::string_view{};
}
bool ShadowsImport(std::string_view name, const GlobalScope& scope) {
  return std::binary_search(scope.import_names.begin(), scope.import_names.end(), name);
}

bool IsGlobalNameIdentifier(std::u16string_view name, analysis::GlobalOp operation) {
  if (!analysis::ReadsGlobal(operation)) return IsSourceIdentifier(name);
  // Ordinary functions and CommonJS wrappers can supply implicit arguments.
  // A free global lookup needs proof that no enclosing invocation owns it.
  return name != u"arguments" && IsSourceReferenceIdentifier(name);
}

bool AllowsGlobalReference(std::u16string_view name, GlobalScope scope) {
  // Parameter name candidates must be valid bindings and avoid generated '$' names.
  if (name.starts_with(u"$") || !IsSourceIdentifier(name) ||
      EqualsAscii(name, scope.class_binding) ||
      EqualsAscii(name, scope.self_binding) || name == u"ClassValue" ||
      name.starts_with(u"MethodSelf") ||
      (scope.realm_binding && name == scope.realm_binding->name) ||
      (scope.symbol_binding && name == scope.symbol_binding->name) ||
      (scope.argument_snapshot_binding && name == scope.argument_snapshot_binding->name) ||
      IsHostOperationName(&scope, name))
    return false;
  if (ContainsAscii(scope.enclosing_bindings, name) ||
      ContainsAscii(scope.record_bindings, name) ||
      ContainsAscii(scope.import_names, name) ||
      ContainsAscii(scope.parameter_bindings, name))
    return false;
  return true;
}
}  // namespace abcd::source
