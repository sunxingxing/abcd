// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_identifier.h"
#include "../phase_arena.h"
#include "tree_checks.h"

#include <algorithm>

#include "abcd/source/scalar_expression.h"

namespace abcd::source {
namespace {
using Error = TreeStructureError;
bool ValidEvidence(NameEvidence evidence) {
  switch (evidence) {
    case NameEvidence::kMetadata: case NameEvidence::kDebugRange:
    case NameEvidence::kSynthesized: case NameEvidence::kRenamedModuleSlot: return true;
  }
  return false;
}
bool ValidTemporary(TemporaryReason reason) {
  switch (reason) {
    case TemporaryReason::kMultipleUses: case TemporaryReason::kEffectSnapshot:
    case TemporaryReason::kPhiJoin: case TemporaryReason::kParallelCopyCycle:
    case TemporaryReason::kCrossRegionValue: case TemporaryReason::kReferenceSnapshot:
    case TemporaryReason::kUnprovedInline: case TemporaryReason::kPredicateSnapshot:
    case TemporaryReason::kExceptionSnapshot: case TemporaryReason::kPendingCompletion:
    case TemporaryReason::kInternalSentinel: case TemporaryReason::kNumericUpdate:
    case TemporaryReason::kEnumerationKey: case TemporaryReason::kEnvironmentCarry:
    case TemporaryReason::kDecisionPredicate: case TemporaryReason::kFieldSnapshot:
    case TemporaryReason::kPostfixValue:
      return true;
  }
  return false;
}
}  // namespace

TreeScopeCheck::TreeScopeCheck(const FunctionTree& tree, std::span<const SourceBindingPresence> presence)
    : tree_(tree), presence_(presence) {
  RequireTree(presence.empty()||presence.size()==tree.symbols.size(),Error::kOwnership);
  for(const auto binding:presence) {
    switch(binding) {
      case SourceBindingPresence::kRetained:case SourceBindingPresence::kElided:break;
      default:throw Error::kOwnership;
    }
  }
  const auto count = tree.symbols.size();
  ordered_.resize(count);
  groups_.resize(count);
  group_counts_.resize(count);
  heads_.resize(tree.scopes.size());
  next_.resize(count);
  active_.resize(count);
  previous_.resize(count);
  declared_.resize(count);
  entered_.resize(tree.scopes.size());
  if (!tree.modules.empty()) modules_.resize(count);
  if (tree.self) {
    RequireTree(tree.self->value < count &&
        (AllowsNamedSelf(tree.callable) || IsArrowCallable(tree.callable) ||
         tree.callable == CallableKind::kDerivedConstructor) &&
        tree.symbols[tree.self->value].kind == BindingKind::kFunctionSelf, Error::kBinding);
    declared_[tree.self->value] = 1;
  }
  for (std::size_t i = 0; i < count; ++i) {
    const SymbolId id{static_cast<std::uint32_t>(i)};
    ordered_[i] = id;
    const auto& symbol = tree.symbols[i];
    RequireTree(symbol.scope.value < tree.scopes.size() && symbol.name.value < tree.names.size(), Error::kRange);
    RequireTree(ValidEvidence(symbol.evidence), Error::kName);
    const auto spelling = std::u16string_view{tree.names[symbol.name.value]};
    RequireTree(symbol.kind == BindingKind::kClassInner ? ClassBindingIdentifier(spelling)
                                                        : IsSourceIdentifier(spelling), Error::kName);
    next_[i] = heads_[symbol.scope.value];
    heads_[symbol.scope.value] = id;
    switch (symbol.kind) {
      case BindingKind::kParameter:
        RequireTree(symbol.scope == tree.parameter_scope &&
                    symbol.declaration == DeclarationKind::kParameter && !symbol.temporary, Error::kBinding);
        break;
      case BindingKind::kCatchParameter:
        RequireTree(tree.scopes[symbol.scope.value].kind == ScopeKind::kCatch &&
            symbol.declaration == DeclarationKind::kCatchParameter && !symbol.temporary, Error::kBinding);
        break;
      case BindingKind::kLocal:
      case BindingKind::kCompilerTemporary:
        RequireTree(symbol.scope != tree.parameter_scope &&
                    (symbol.declaration == DeclarationKind::kLet || symbol.declaration == DeclarationKind::kConst),
                    Error::kBinding);
        RequireTree(symbol.kind == BindingKind::kCompilerTemporary
            ? symbol.temporary && ValidTemporary(*symbol.temporary) : !symbol.temporary, Error::kBinding);
        break;
      case BindingKind::kFunctionSelf:
        // Self binding is initialized at creation, outside
        // parameters/body. Never turn it into a writable body declaration.
        RequireTree(tree.self == id && tree.scopes[symbol.scope.value].kind == ScopeKind::kFunctionSelf &&
            symbol.declaration == DeclarationKind::kConst && !symbol.temporary, Error::kBinding);
        break;
      case BindingKind::kCapture:
        RequireTree(tree.capture_scope == symbol.scope && symbol.declaration == DeclarationKind::kLet &&
                    !symbol.temporary, Error::kBinding);
        break;
      case BindingKind::kClassInner:
        RequireTree(tree.class_inner &&
                        tree.class_inner->scope == symbol.scope &&
                        tree.class_inner->name == symbol.name &&
                        symbol.declaration == DeclarationKind::kConst &&
                        !symbol.temporary,
                    Error::kBinding);
        declared_[i] = 1;
        break;
      case BindingKind::kCaptureRequirement:
        RequireTree(tree.class_inner && tree.capture_scope == symbol.scope &&
                        symbol.declaration == DeclarationKind::kLet &&
                        !symbol.temporary,
                    Error::kBinding);
        break;
      case BindingKind::kModule:
        RequireTree(tree.module_scope == symbol.scope &&
            (symbol.declaration == DeclarationKind::kLet || symbol.declaration == DeclarationKind::kConst) &&
            !symbol.temporary, Error::kBinding);
        break;
      default: throw Error::kBinding;
    }
  }
  const auto compare_names = [&](SymbolId left, SymbolId right) {
    const auto& a = tree.names[tree.symbols[left.value].name.value];
    const auto& b = tree.names[tree.symbols[right.value].name.value];
    return a.compare(b);
  };
  std::sort(ordered_.begin(), ordered_.end(), [&](SymbolId left, SymbolId right) {
    const auto names = compare_names(left, right);
    return names != 0 ? names < 0 : tree.symbols[left.value].scope < tree.symbols[right.value].scope;
  });
  std::size_t group = 0;
  for (std::size_t i = 0; i < ordered_.size(); ++i) {
    if (i != 0) {
      if (compare_names(ordered_[i - 1], ordered_[i]) != 0) ++group;
      else RequireTree(tree.symbols[ordered_[i - 1].value].scope != tree.symbols[ordered_[i].value].scope,
                       Error::kName);
    }
    groups_[ordered_[i].value] = group;
    ++group_counts_[group];
  }
  for (std::size_t i = 0; i < tree.parameters.size(); ++i) {
    const auto& parameter = tree.parameters[i];
    RequireTree(!parameter.rest || (i + 1 == tree.parameters.size() && !parameter.initializer), Error::kUnsupportedSyntax);
    RequireTree(parameter.symbol.value < count &&
                tree.symbols[parameter.symbol.value].kind == BindingKind::kParameter &&
                !declared_[parameter.symbol.value], Error::kBinding);
    declared_[parameter.symbol.value] = 1;
  }
  for (const auto& capture : tree.captures) {
    if (capture.symbol.value < count &&
        tree.symbols[capture.symbol.value].kind == BindingKind::kClassInner) {
      RequireTree(bool(tree.class_scope) && declared_[capture.symbol.value], Error::kBinding);
      continue;  // Original capture transport, native class-inner reference.
    }
    RequireTree(capture.symbol.value < count && capture.target.owner != tree.owner &&
        tree.symbols[capture.symbol.value].kind == BindingKind::kCapture &&
        !declared_[capture.symbol.value], Error::kBinding);
    declared_[capture.symbol.value] = 1;
  }
  for (const auto& requirement : tree.capture_requirements) {
    RequireTree(tree.class_inner && requirement.symbol.value < count &&
                    tree.symbols[requirement.symbol.value].kind ==
                        BindingKind::kCaptureRequirement &&
                    !declared_[requirement.symbol.value],
                Error::kBinding);
    declared_[requirement.symbol.value] = 1;
  }
  bool ordered_targets = true;
  for (std::size_t i = 0; i < tree.modules.size(); ++i) {
    const auto& alias = tree.modules[i];
    RequireTree(alias.symbol.value < count && !declared_[alias.symbol.value] &&
        tree.symbols[alias.symbol.value].kind == (alias.local ? BindingKind::kLocal : BindingKind::kModule) &&
        (!alias.local || (tree.symbols[alias.symbol.value].scope == tree.body_scope && alias.access == ModuleAccess::kMutable)) &&
        alias.target.owner == tree.modules.front().target.owner, Error::kBinding);
    const auto declaration = tree.symbols[alias.symbol.value].declaration;
    switch (alias.access) {
      case ModuleAccess::kReadOnly: RequireTree(declaration == DeclarationKind::kConst, Error::kBinding); break;
      case ModuleAccess::kMutable: RequireTree(declaration == DeclarationKind::kLet, Error::kBinding); break;
      default: throw Error::kBinding;
    }
    if (!alias.local) declared_[alias.symbol.value] = 1;
    modules_[alias.symbol.value] = alias.target;
    if (i && !(tree.modules[i - 1].target < alias.target)) ordered_targets = false;
  }
  // The normal publication order proves uniqueness. Independent structure
  // checks also accept permutations, but must reject nonadjacent duplicates.
  if (!ordered_targets) {
    std::pmr::vector<ModuleSymbol> targets{&scratch_};
    targets.reserve(tree.modules.size());
    for (const auto& alias : tree.modules) targets.push_back(alias.target);
    std::sort(targets.begin(), targets.end());
    RequireTree(std::adjacent_find(targets.begin(), targets.end()) == targets.end(), Error::kBinding);
  }
}

bool TreeScopeCheck::UniqueSpelling(SymbolId symbol) {
  return group_counts_[groups_[symbol.value]]==1;
}
SourceSpellingId TreeScopeCheck::BindingSpelling(SymbolId symbol) {
  RequireTree(symbol.value<groups_.size(),Error::kRange);
  return {static_cast<std::uint32_t>(groups_[symbol.value])};
}
std::optional<SourceSpellingId> TreeScopeCheck::NameSpelling(NameId name) {
  RequireTree(name.value<tree_.names.size(),Error::kRange);const auto& wanted=tree_.names[name.value];
  const auto found=std::lower_bound(ordered_.begin(),ordered_.end(),wanted,[&](SymbolId id,const auto& value){
    const auto& actual=tree_.names[tree_.symbols[id.value].name.value];
    return actual<value;});
  if(found==ordered_.end())return {};
  const auto& actual=tree_.names[tree_.symbols[found->value].name.value];
  if(actual!=wanted)return {};return BindingSpelling(*found);
}

std::optional<SymbolId> TreeScopeCheck::ShadowedBinding(SymbolId symbol) {
  RequireTree(Resolves(symbol),Error::kScope);return previous_[symbol.value];
}

void TreeScopeCheck::Enter(ScopeId scope) {
  RequireTree(scope.value < entered_.size() && !entered_[scope.value], Error::kScope);
  entered_[scope.value] = 1;
  auto symbol = heads_[scope.value];
  while (symbol) {
    if(!presence_.empty()&&presence_[symbol->value]==SourceBindingPresence::kElided) {
      symbol=next_[symbol->value];continue;
    }
    auto& active = active_[groups_[symbol->value]];
    previous_[symbol->value] = active;
    // A body lexical declaration cannot redeclare a simple formal even though
    // the syntax model gives parameter/body environments distinct ScopeIds.
    RequireTree(scope != tree_.body_scope || !active ||
                tree_.symbols[active->value].kind != BindingKind::kParameter, Error::kName);
    active = *symbol;
    symbol = next_[symbol->value];
  }
}
void TreeScopeCheck::Leave(ScopeId scope) {
  auto symbol = heads_[scope.value];
  while (symbol) {
    if(!presence_.empty()&&presence_[symbol->value]==SourceBindingPresence::kElided) {
      symbol=next_[symbol->value];continue;
    }
    auto& active = active_[groups_[symbol->value]];
    RequireTree(active == symbol, Error::kScope);
    active = previous_[symbol->value];
    symbol = next_[symbol->value];
  }
}
void TreeScopeCheck::Reference(SymbolId symbol, bool assignment) {
  RequireTree(Resolves(symbol), Error::kScope);
  if (assignment)
    RequireTree(tree_.symbols[symbol.value].declaration != DeclarationKind::kConst, Error::kTarget);
}
bool TreeScopeCheck::Resolves(SymbolId symbol) {
  RequireTree(symbol.value < tree_.symbols.size(), Error::kRange);
  return active_[groups_[symbol.value]] == symbol;
}
void TreeScopeCheck::Declare(SymbolId symbol, ScopeId scope, bool initializer) {
  Reference(symbol);
  RequireTree(tree_.symbols[symbol.value].scope == scope &&
              tree_.symbols[symbol.value].kind != BindingKind::kParameter &&
              tree_.symbols[symbol.value].kind != BindingKind::kCatchParameter &&
              tree_.symbols[symbol.value].kind != BindingKind::kCapture &&
              tree_.symbols[symbol.value].kind != BindingKind::kModule &&
              tree_.symbols[symbol.value].kind != BindingKind::kFunctionSelf &&
              !declared_[symbol.value], Error::kBinding);
  RequireTree(tree_.symbols[symbol.value].declaration != DeclarationKind::kConst || initializer, Error::kBinding);
  declared_[symbol.value] = 1;
}
std::optional<SymbolId> TreeScopeCheck::ActiveBinding(std::u16string_view name) {
  // The traversal activated the exact expression or child-creation scope.
  // Search the shared spelling index, never walk ancestors per free read.
  const auto found = std::lower_bound(ordered_.begin(), ordered_.end(), name, [&](SymbolId id, auto wanted) {
    const auto& actual = tree_.names[tree_.symbols[id.value].name.value];
    return actual < wanted;
  });
  if (found == ordered_.end()) return {};
  const auto& actual = tree_.names[tree_.symbols[found->value].name.value];
  if (actual != name) return {};
  return active_[groups_[found->value]];
}
void TreeScopeCheck::EnclosingReference(std::u16string_view name, const ModuleSymbol* module) {
  const auto active = ActiveBinding(name);
  RequireTree(!active || (module && !modules_.empty() && modules_[active->value] && *modules_[active->value] == *module),
      TreeStructureError::kBinding);
}
void TreeScopeCheck::FreeReference(std::u16string_view name) {
  RequireTree(!ActiveBinding(name), TreeStructureError::kGlobalShadowed);
}
bool TreeScopeCheck::ResolvesFree(NameId name) {
  RequireTree(name.value<tree_.names.size(),Error::kRange);
  return !ActiveBinding(tree_.names[name.value]);
}
void TreeScopeCheck::CatchParameter(SymbolId symbol, ScopeId scope) {
  RequireTree(symbol.value < tree_.symbols.size(), Error::kRange);
  RequireTree(tree_.symbols[symbol.value].scope == scope &&
      tree_.symbols[symbol.value].kind == BindingKind::kCatchParameter &&
      !declared_[symbol.value], Error::kBinding);
  Reference(symbol);
  declared_[symbol.value] = 1;
}
void TreeScopeCheck::Finish() {
  for (const auto declaration : declared_) { RequireTree(declaration, Error::kBinding); }
  for (const auto scope : entered_) { RequireTree(scope, Error::kScope); }
  for (const auto active : active_) { RequireTree(!active, Error::kScope); }
}
namespace {
template<class Reference,class VisitQuery>
void VisitScopeQueries(const FunctionTree& tree,
    std::span<const Reference> references, VisitQuery visit_query,
    std::span<const SourceBindingPresence> presence = {}) {
  TreeScopeCheck scopes(tree,presence);
  PhaseArena scratch;
  std::pmr::vector<std::optional<ScopeId>> heads(&scratch), next(&scratch);
  std::pmr::vector<std::optional<std::size_t>> queries(&scratch), following(&scratch);
  struct Visit { ScopeId scope; std::optional<ScopeId> child; bool entered = false; };
  std::pmr::vector<Visit> stack(&scratch);
  heads.resize(tree.scopes.size());
  next.resize(tree.scopes.size());queries.resize(tree.scopes.size());
  following.resize(references.size());stack.resize(tree.scopes.size());
  for (std::size_t i=0;i<tree.scopes.size();++i) {
    if(const auto parent=tree.scopes[i].parent) {
      RequireTree(parent->value<tree.scopes.size(),Error::kScope);
      next[i]=heads[parent->value];heads[parent->value]=ScopeId{static_cast<std::uint32_t>(i)};
    }
  }
  for (std::size_t i=0;i<references.size();++i) {
    const auto scope=references[i].scope;
    RequireTree(scope.value<tree.scopes.size(),Error::kScope);
    following[i]=queries[scope.value];queries[scope.value]=i;
  }
  for (std::size_t i=0;i<tree.scopes.size();++i) {
    if(tree.scopes[i].parent)continue;
    std::size_t pending=1;stack[0]={ScopeId{static_cast<std::uint32_t>(i)},{}};
    while(pending) {
      auto& visit=stack[pending-1];
      if(!visit.entered) {
        scopes.Enter(visit.scope);visit.entered=true;visit.child=heads[visit.scope.value];
        for(auto query=queries[visit.scope.value];query;query=following[*query]) {
          visit_query(scopes, *query);
        }
      }
      if(const auto child=visit.child) {
        visit.child=next[child->value];RequireTree(pending<stack.size(),Error::kScope);
        stack[pending++]={*child,{}};
      } else {scopes.Leave(visit.scope);--pending;}
    }
  }
}

template<class Reference, class Resolve>
std::vector<std::uint8_t> ResolveScopes(const FunctionTree& tree,
    std::span<const Reference> references, Resolve resolve, std::span<const SourceBindingPresence> presence) {
  std::vector<std::uint8_t> resolved(references.size());
  VisitScopeQueries(tree, references, [&](auto& scopes, std::size_t index) {
    resolved[index] = resolve(scopes, references[index]);
  }, presence);
  return resolved;
}
}
TreeSpellingFacts AnalyzeTreeSpellings(const FunctionTree& tree) {
  TreeSpellingFacts result;
  result.shadowed.resize(tree.symbols.size());
  result.unique.resize(tree.symbols.size());
  result.bindings.resize(tree.symbols.size());
  result.names.resize(tree.names.size());
  VisitScopeQueries(tree, std::span<const TreeSymbol>{tree.symbols}, [&](auto& scopes, std::size_t index) {
    const SymbolId symbol{static_cast<std::uint32_t>(index)};
    result.shadowed[index] = scopes.ShadowedBinding(symbol);
    result.unique[index] = scopes.UniqueSpelling(symbol);
    if (index == 0) {
      // The scope census already grouped the exact NameId of each symbol.
      // Unreferenced IDs may still spell the same text as a bound name.
      for (std::size_t i = 0; i < tree.symbols.size(); ++i) {
        result.bindings[i] = scopes.BindingSpelling(SymbolId{static_cast<std::uint32_t>(i)});
        result.names[tree.symbols[i].name.value] = result.bindings[i];
      }
      for (std::size_t i = 0; i < tree.names.size(); ++i)
        if (!result.names[i]) result.names[i] = scopes.NameSpelling(NameId{static_cast<std::uint32_t>(i)});
    }
  });
  return result;
}
std::vector<std::uint8_t> ResolveTreeReferences(const FunctionTree& tree,
    std::span<const TreeScopedReference> references,std::span<const SourceBindingPresence> presence) {
  return ResolveScopes(tree,references,[](auto& scopes,const auto& reference){return scopes.Resolves(reference.symbol);},presence);
}
std::vector<std::uint8_t> ResolveTreeNames(const FunctionTree& tree,
    std::span<const TreeScopedName> references,std::span<const SourceBindingPresence> presence) {
  return ResolveScopes(tree,references,[](auto& scopes,const auto& reference){return scopes.ResolvesFree(reference.name);},presence);
}
}  // namespace abcd::source
