// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_identifier.h"
#include "../phase_arena.h"
#include "source_variables.h"
#include "class_names.h"
#include "recovery_scratch.h"
#include "class_inner_scope.h"
#include "statement_expressions.h"
#include "expression_children.h"
#include "original_flow.h"
#include "tree_checks.h"
#include "sendable_class.h"
#include "abcd/source/module_enclosure.h"
#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
namespace abcd::source {
namespace {
using Error = TreeStructureError;
enum class Ownership { kCanonical, kPrinted };
struct TreeView {
  const FunctionTree* tree;
  const OriginalFlow* original = nullptr;
  std::size_t symbols = 0, expressions = 0;
  bool declares_class_name = false;
  bool nested_function = false;
  std::optional<std::size_t> function_candidate;
  bool creates_class = false;
};
struct Owner { FunctionOwnerId owner; std::size_t tree; };
struct Candidate;
struct SymbolScope {
  std::optional<CapturedSymbol> capture;
  std::optional<std::size_t> depth;
  bool external = false;
  SymbolScope* origin = nullptr;
  Candidate* declaration = nullptr;
};
struct Candidate {
  const ClassTree* definition;
  const FunctionTree* function = nullptr;
  std::u16string_view Name() const {
    return function ? function->names[function->inferred_name->value] : definition->name;
  }
  std::size_t group = 0, depth = 0;
  bool named = false, active = false;
  std::optional<std::size_t> replacement;
  std::optional<std::size_t> name_previous, previous, next;
};
struct EnterTree { std::size_t tree; };
struct Expression { std::size_t tree; ExprId expression; };
struct EnterClass { std::size_t candidate; std::optional<Expression> creation; };
struct LeaveName { std::size_t candidate; };
using Task = std::variant<EnterTree, Expression, EnterClass, LeaveName>;
class NamePlan {
 public:
  NamePlan(const GlobalScope* scope, Ownership ownership, std::span<const SourceVariables> prepared)
      : scope_(scope), ownership_(ownership), supplied_(prepared) {}
  ClassNames Run(const ConstructedFamily* family, const ClassTree* root_class, const FunctionTree* raw = nullptr) {
    ClassNames result;
    result.scope = scope_;
    if (family) AddFamily(*family);
    else if (raw) Grow(trees_, TreeView{raw});
    else AddClass(*root_class);
    // Each prepared owner belongs to one source creation. Inventory includes
    // descendants for lookup; lexical traversal enters them at FunctionExpr.
    for (std::size_t i = 0; i < trees_.size(); ++i) {
      const auto* tree = trees_[i].tree;
      needs_private_generator_ |= tree->generator_invocation_end && !IsGeneratorCallable(tree->callable);
      needs_concurrent_imports_ |= tree->concurrent && !tree->concurrent->Requests().empty();
      const auto* original = trees_[i].original;
      needs_rest_key_selector_ |= original && original->requires_ark_rest_keys;
      for (const auto& node : tree->expressions) {
        if (const auto* created = std::get_if<ClassExpr>(&node.expression)) {
          RequireTree(created->definition != nullptr, Error::kBinding);
          trees_[i].creates_class = true;
          needs_private_generator_ |= created->key_timing == ClassKeyTiming::kSaved;
          AddClass(*created->definition);
        }
        if (ownership_ == Ownership::kPrinted && !result.ark_construct_spread) {
          if (const auto* construct = std::get_if<ConstructExpr>(&node.expression)) {
            const auto* arguments = std::get_if<ArrayArguments>(&construct->arguments);
            result.ark_construct_spread = arguments && arguments->form == ArrayArgumentForm::kArkConstructSpread;
          }
        }
      }
    }
    // Index both kinds of optional self scope in the same lexical walk. Class
    // candidates form a prefix so class ownership lookup stays independent.
    class_count_ = candidates_.size();
    for (const auto& plan : supplied_) {
      needs_rest_key_selector_ |= plan.original && plan.original->requires_ark_rest_keys;
      needs_guarded_call_activation_ |= !plan.nullish.guarded_call_completions.empty();
      needs_match_ |= plan.readable.match_binding;
    }
    if (ownership_ == Ownership::kPrinted) {
      for (auto& view : trees_) {
        const auto& tree = *view.tree;
        const bool sendable = tree.sendable && !tree.sendable->literal;
        if ((!view.nested_function && !sendable) || !tree.inferred_name || tree.self ||
            tree.invocation != InvocationForm::kDeclared ||
            (!AllowsNamedSelf(tree.callable) && !IsArrowCallable(tree.callable))) continue;
        RequireTree(tree.inferred_name->value < tree.names.size(), Error::kName);
        const auto& name = tree.names[tree.inferred_name->value];
        if (!IsSourceIdentifier(name)) continue;
        view.function_candidate = candidates_.size();
        Grow(candidates_, Candidate{nullptr, &tree});
      }
    }
    if (candidates_.empty()) {
      for (const auto& plan : supplied_) {
        needs_array_discards_ |= plan.array_patterns.needs_discard_bindings;
      }
      if (needs_array_discards_ || needs_private_generator_ || needs_rest_key_selector_ || needs_guarded_call_activation_ || needs_match_)
        AssignPrivateNames(result);
      AssignConcurrentImports(result);

      return result;
    }
    if (ownership_ == Ownership::kPrinted) {
      // Borrow the printing owner's immutable projection. Nested class bodies
      // not in that preparation use the same coordinator and remain owned here;
      // never recompute a supplied plan or replay a subtree per candidate.
      projections_.resize(trees_.size());
      std::size_t missing = 0;
      std::vector<const SourceVariables*> supplied;
      supplied.resize(supplied_.size());
      for (std::size_t i=0;i<supplied_.size();++i) { supplied[i]=&supplied_[i]; }
      const auto less=[&](const FunctionTree* a,const FunctionTree* b){return std::less<const FunctionTree*>{}(a,b);};
      std::sort(supplied.begin(),supplied.end(),[&](auto a,auto b){return less(a->tree,b->tree);});
      for (std::size_t i = 0; i < trees_.size(); ++i) {
        const auto& tree = *trees_[i].tree;
        const auto found=std::lower_bound(supplied.begin(),supplied.end(),&tree,
            [&](auto entry,auto key){return less(entry->tree,key);});
        if(found!=supplied.end()&&(*found)->tree==&tree) {
          RequireTree(!trees_[i].original||(*found)->original==trees_[i].original,Error::kOwnership);
          projections_[i]=&(*found)->bindings;
          needs_array_discards_ |= (*found)->array_patterns.needs_discard_bindings;
        }
        else ++missing;
      }
      prepared_.resize(missing);
      std::size_t next = 0;
      for (std::size_t i = 0; i < trees_.size(); ++i) {
        if (projections_[i]) continue;
        auto& plan = prepared_[next++];
        plan = Consume(PrepareSourceVariables(*trees_[i].tree, trees_[i].original));
        projections_[i] = &plan.bindings;
        needs_array_discards_ |= plan.array_patterns.needs_discard_bindings;
        needs_guarded_call_activation_ |= !plan.nullish.guarded_call_completions.empty();
        needs_match_ |= plan.readable.match_binding;
      }
    }
    std::size_t symbols = 0, expressions = 0;
    for (std::size_t i = 0; i < trees_.size(); ++i) {
      auto& view = trees_[i];
      view.symbols = symbols; view.expressions = expressions;
      Add(symbols, view.tree->symbols.size()); Add(expressions, view.tree->expressions.size());
      Grow(owners_, Owner{view.tree->owner, i});
    }
    std::sort(owners_.begin(), owners_.end(), [&](auto a, auto b) { return a.owner < b.owner; });
    for (std::size_t i = 1; i < owners_.size(); ++i) {
      RequireTree(owners_[i-1].owner != owners_[i].owner, Error::kBinding);
    }
    symbols_.resize(symbols); capture_path_.resize(symbols);
    incoming_.resize(expressions);
    entered_.resize(trees_.size()); candidate_order_.resize(candidates_.size());
    for (std::size_t i = 0; i < candidates_.size(); ++i) candidate_order_[i] = i;
    std::sort(candidate_order_.begin(), candidate_order_.end(), [&](auto a, auto b) {
      return Less(candidates_[a].Name(), candidates_[b].Name());
    });
    for (const auto i : candidate_order_) {
      const auto name = candidates_[i].Name();
      if (names_.empty() || Less(names_.back(), name)) Grow(names_, name);
      candidates_[i].group = names_.size() - 1;
      const auto* cls = candidates_[i].definition;
      candidates_[i].named = cls && cls->class_self ? ClassBindingIdentifier(name) : IsSourceIdentifier(name);
    }
    heads_.resize(names_.size());
    for (const auto& view : trees_) {
      const auto& tree = *view.tree;
      for (const auto& capture : tree.captures) {
        RequireTree(capture.symbol.value < tree.symbols.size(), Error::kRange);
        if (tree.symbols[capture.symbol.value].kind != BindingKind::kClassInner || !view.declares_class_name)
          symbols_[view.symbols + capture.symbol.value].capture = capture.target;
      }
      for (const auto& alias : tree.modules) {
        RequireTree(alias.symbol.value < tree.symbols.size(), Error::kRange);
        symbols_[view.symbols + alias.symbol.value].external = true;
      }
      for (const auto& node : tree.expressions) {
        VisitExpressionChildren(tree, node.expression, [&](ExprId child) {
          if (child.value >= tree.expressions.size() || incoming_[view.expressions + child.value]) {
            PrintObligation(TreeObligation::kExpressionOwnership,
                {.method = tree.method, .expression = child}, tree.owner);
            throw child.value >= tree.expressions.size() ? Error::kRange : Error::kOwnership;
          }
          incoming_[view.expressions + child.value] = 1;
        });
      }
    }
    if (ownership_ == Ownership::kPrinted) {
      // Removed roots no longer own their subtrees. A forwarded RHS is reached
      // once through its retained read, including inside a class heritage. Keep
      // the canonical child index for all other roots (also parameter defaults).
      for (std::size_t i = 0; i < trees_.size(); ++i) {
        const auto& view = trees_[i]; const auto& tree = *view.tree;
        for (std::size_t j = 0; j < tree.statements.size(); ++j) {
          if (!projections_[i]->omitted[j]) continue;
          VisitStatementExpressions(tree.statements[j].statement, [&](ExprId root) {
            incoming_[view.expressions + root.value] = 1;
          });
        }
      }
    }
    // Keep only the pending lexical traversal; completed nodes need no stack slot.
    if (family || raw) {
      const auto root = Find(family ? family->members[family->root.value].tree.owner : raw->owner);
      if (const auto candidate = trees_[root].function_candidate) EnterName(*candidate);
      Push(EnterTree{root});
    } else Push(EnterClass{Find(*root_class), {}});
    while (!tasks_.empty()) {
      const auto task = tasks_.back();
      tasks_.pop_back();
      std::visit([&](auto at) { Walk(at); }, task);
    }
    if (ownership_ == Ownership::kPrinted || needs_array_discards_ || needs_private_generator_ ||
        needs_rest_key_selector_ || needs_guarded_call_activation_ || needs_match_)
      AssignPrivateNames(result);
    AssignConcurrentImports(result);
    for (std::size_t i = class_count_; i < candidates_.size(); ++i) {
      if (candidates_[i].named && candidates_[i].depth != 0 &&
          AllowsNamedSelf(candidates_[i].function->callable))
        Grow(result.named_functions, candidates_[i].function);
    }
    std::ranges::sort(result.named_functions, [&](auto a, auto b) {
      return std::less<>{}(a, b);
    });
    result.entries.resize(class_count_);
    for (std::size_t i = 0; i < class_count_; ++i)
      result.entries[i] = {candidates_[i].definition, candidates_[i].named};
    if (ownership_ == Ownership::kPrinted) for (const auto& entry : result.entries) {
      const auto& cls = *entry.definition;
      if (!cls.constructor) continue;
      const auto& family = cls.constructor->Family();
      const auto& constructor = family.members[family.root.value].tree;
      // A sealed constructor uses the lexical class name to obtain the
      // current superclass on each construction, even without a self symbol.
      if (entry.named && (constructor.self ||
          (constructor.callable == CallableKind::kDerivedConstructor &&
           family.members[family.root.value].dynamic))) {
        // The lexical plan protects existing free reads. Check the converse
        // too: the new self read must not resolve to a local or parameter.
        const bool shadowed = std::ranges::any_of(constructor.symbols, [&](const auto& symbol) {
          return symbol.kind != BindingKind::kFunctionSelf && symbol.kind != BindingKind::kClassInner &&
              result.BindingName(constructor.names[symbol.name.value]) == cls.name;
        });
        if (!shadowed) result.constructor_names.emplace(&constructor, cls.name);
      }
      if (!cls.instance_fields) continue;
      result.instance_definitions.emplace(&constructor, &cls.instance_fields->Tree());
    }
    std::sort(result.entries.begin(), result.entries.end(), [&](auto a, auto b) {
      return std::less<const ClassTree*>{}(a.definition, b.definition);
    });
    // Preserve the already proved descendant projection for emission. This
    // transfers ownership, not a cache across tree mutation or destination
    // changes. No copied plan and no second pass execution for the same owner.
    result.prepared=std::move(prepared_);
    std::sort(result.prepared.begin(),result.prepared.end(),[&](const auto& a,const auto& b){
      return std::less<const FunctionTree*>{}(a.tree,b.tree);
    });
    return result;
  }
 private:
  template<class T> T Consume(std::variant<T, Error> planned) {
    if (const auto* error = std::get_if<Error>(&planned)) throw *error;
    auto result = std::get<T>(std::move(planned));
    if constexpr(std::is_same_v<T,SourceVariables>) {
    }
    return result;
  }
  static void Add(std::size_t& count, std::size_t more) {
    RequireTree(more <= std::numeric_limits<std::size_t>::max() - count, Error::kResourceLimit); count += more;
  }
  template<class T, class A> void Grow(std::vector<T, A>& values, T value) {
    if (values.size() == values.capacity()) {
      auto next = values.capacity(); Add(next, next ? next : 1);
      const auto previous = values.capacity(); values.reserve(next);
      RequireTree(values.capacity() > previous, Error::kResourceLimit);
    }
    values.push_back(std::move(value));
  }
  void AddFamily(const ConstructedFamily& family, const ClassTree* enclosing = nullptr) {
    RequireTree(family.root.value < family.members.size(), Error::kBinding);
    for (const auto& member : family.members) {
      const auto& tree = member.tree;
      const bool declared = enclosing && tree.class_scope &&
          ((enclosing->class_self && enclosing->class_self->certificate &&
            tree.class_scope->SameClass(*enclosing->class_self->certificate)) ||
           (enclosing->sendable_needs_name && tree.class_scope->Sendable()));
      if (declared) {
        RequireTree(tree.class_inner && tree.class_inner->name.value < tree.names.size(), Error::kBinding);
        RequireTree(tree.names[tree.class_inner->name.value] == enclosing->name, Error::kName);
      }
      // An inherited class symbol follows the real alias to its declaring
      // owner, so another class with the same spelling cannot shadow it.
      Grow(trees_, TreeView{&tree, member.flow.original.get(), 0, 0, declared,
          &member != &family.members[family.root.value]});
    }
  }
  void AddClass(const ClassTree& tree) {
    Grow(candidates_, Candidate{&tree});
    if (ownership_ == Ownership::kPrinted && tree.sendable &&
        (!needs_sendable_storage_ || !needs_sendable_reference_)) {
      std::size_t generic = 0;
      for (const auto& field : tree.sendable->fields.fields) {
        generic += GenericSendableType(field.type);
        needs_sendable_reference_ |= ReferenceSendableType(field.type);
      }
      needs_sendable_storage_ |= generic > tree.sendable_types.size();
    }
    if (tree.constructor) AddFamily(tree.constructor->Family(), &tree);
    for (const auto& member : tree.members) { if (member) AddFamily(member->Family(), &tree); }
    for (const auto& definition : tree.definitions)
      for (const auto& member : definition.bodies) { if (member) AddFamily(member->Family(), &tree); }
    if (tree.initializer) {
      if (const auto* family = tree.initializer->Family()) AddFamily(*family, &tree);
      else Grow(trees_, TreeView{&tree.initializer->Tree(),tree.initializer->Flow().original.get()});
    }
    if (tree.instance_fields) {
      if (const auto* family = tree.instance_fields->Family()) AddFamily(*family, &tree);
      else if (tree.instance_fields->Captures())
        Grow(trees_, TreeView{&tree.instance_fields->Tree(), tree.instance_fields->Flow().original.get()});
    }
  }
  template <class Text> void ReserveNumber(const Text& name, std::string_view prefix, char separator,
      std::pmr::vector<std::size_t>& used) {
    if (name.size() <= prefix.size()) return;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
      if (name[i] != prefix[i]) return;
    }
    auto at = prefix.size();
    std::size_t number = 0;
    for (; at < name.size() && name[at] != separator; ++at) {
      if (name[at] < '0' || name[at] > '9') return;
      if (at > prefix.size() && name[prefix.size()] == '0') return;
      const auto digit = static_cast<std::size_t>(name[at] - '0');
      if (number > (std::numeric_limits<std::size_t>::max() - digit) / 10) return;
      number = number * 10 + digit;
    }
    if (at != prefix.size() && (at == name.size()) == (separator == '\0')) Grow(used, number);
  }
  void AssignConcurrentImports(ClassNames& result) {
    if (ownership_ != Ownership::kPrinted || !needs_concurrent_imports_ || !scope_ ||
        !scope_->module_enclosure) return;
    const auto& module = *scope_->module_enclosure;
    const auto imports = module.RegularImports();
    if (imports.empty()) return;
    auto& aliases = result.concurrent_imports;
    // The same inventory already visits nested functions and separately
    // printed class bodies. Reserve an alias only if it is unshadowed at any
    // possible witness site, including names added by the class printer.
    aliases.reserve(imports.size());
    for (std::size_t i = 0; i < imports.size(); ++i) {
      // The concurrent binder records the request of a named/default
      // binding before removing unreachable code, including lazy imports.
      // The witness never evaluates the binding or changes its loading phase.
      aliases.push_back({imports[i].request, {module.Owner(), {static_cast<std::uint32_t>(i)}}, module.Names()[i]});
    }
    const auto less = [&]<class A, class B>(A a, B b) {
      return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end());
    };
    std::sort(aliases.begin(), aliases.end(), [&](const auto& a, const auto& b) { return less(a.name, b.name); });
    const auto shadow = [&](auto name) {
      const auto found = std::lower_bound(aliases.begin(), aliases.end(), name,
          [&](const auto& a, auto b) { return less(a.name, b); });
      if (found != aliases.end() && !less(name, found->name)) found->shadowed = true;
    };
    for (const auto& view : trees_) for (const auto& symbol : view.tree->symbols) {
      if (symbol.kind == BindingKind::kModule) continue;
      RequireTree(symbol.name.value < view.tree->names.size(), Error::kBinding);
      shadow(std::u16string_view(view.tree->names[symbol.name.value]));
    }
    for (const auto& candidate : candidates_) {
      if (candidate.named) shadow(candidate.Name());
    }
    for (const auto name : scope_->enclosing_bindings) shadow(name);
    for (const auto name : scope_->record_bindings) shadow(name);
    for (const auto name : scope_->parameter_bindings) shadow(name);
    shadow(scope_->class_binding);
    shadow(scope_->self_binding);
    if (scope_->realm_binding) shadow(scope_->realm_binding->name);
    if (scope_->symbol_binding) shadow(scope_->symbol_binding->name);
    if (scope_->argument_snapshot_binding) shadow(scope_->argument_snapshot_binding->name);
    if (scope_->receiver_call_binding) shadow(scope_->receiver_call_binding->name);
    if (scope_->construct_apply_binding) shadow(scope_->construct_apply_binding->name);
    if (scope_->iterator_bindings) {
      shadow(scope_->iterator_bindings->acquire);
      shadow(scope_->iterator_bindings->check_object);
    }
    std::erase_if(aliases, [&](const auto& alias) {
      return alias.shadowed;
    });
    std::sort(aliases.begin(), aliases.end(), [&](const auto& a, const auto& b) {
      if (a.request != b.request) return a.request < b.request;
      return a.target.symbol < b.target.symbol;
    });
  }
  static bool HasScopeUses(const FunctionTree& tree, const BindingInitializers& plan) {
    return plan.scope_uses.size() == tree.symbols.size();
  }
  // FunctionDeclarationInstantiation initializes a declaration before the
  // body runs. Only a private, single-initialization cell with no earlier
  // observation may move there. Never hoist out of a conditional or loop.
  bool PlanDeclarations() {
    if (ownership_ != Ownership::kPrinted || candidates_.size() == class_count_) return false;
    bool any = false;
    for (std::size_t i = 0; i < trees_.size(); ++i) {
      const auto& view = trees_[i];
      const auto& tree = *view.tree;
      if (!entered_[i] || tree.script_scope || tree.strictness != Strictness::kStrict ||
          tree.generator_invocation_end || !tree.recovery_issues.empty()) continue;
      const auto& plan = *projections_[i];
      if (!plan.capture_uses_complete || !HasScopeUses(tree, plan)) continue;
      const auto* body = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
      if (!body || body->scope != tree.body_scope) continue;
      for (auto id : std::span(tree.children).subspan(body->first_child, body->child_count)) {
        const auto at = id.value;
        if (plan.omitted[at] || plan.declaration_values[at] || plan.declaration_completions[at] ||
            plan.statement_values[at] || plan.undefined_stores[at]) continue;
        SymbolId symbol;
        ExprId value;
        if (const auto& moved = plan.statements[at]) {
          if (moved->declaration != DeclarationKind::kLet && moved->declaration != DeclarationKind::kConst) continue;
          symbol = moved->symbol;
          value = std::get<AssignmentExpr>(tree.expressions[moved->assignment.value].expression).value;
        } else {
          const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[at].statement);
          if (!declaration || !declaration->initializer) continue;
          symbol = declaration->symbol;
          value = *declaration->initializer;
        }
        const auto* fn = std::get_if<FunctionExpr>(&tree.expressions[value.value].expression);
        if (!fn || plan.replacements[value.value] || plan.transports[value.value]) continue;
        const auto& local = tree.symbols[symbol.value];
        auto& binding = symbols_[view.symbols + symbol.value];
        const auto& use = plan.scope_uses[symbol.value];
        const auto candidate = trees_[Find(fn->child)].function_candidate;
        if (!candidate) continue;
        // Arrow bindings stay at their lexical initialization point. Only the
        // destination spelling changes, so NamedEvaluation supplies .name.
        const bool arrow = IsArrowCallable(candidates_[*candidate].function->callable);
        const auto declaration = plan.statements[at] ? plan.statements[at]->declaration : local.declaration;
        const bool temporary = arrow && local.kind == BindingKind::kCompilerTemporary &&
                               declaration == DeclarationKind::kConst;
        if ((!temporary && (local.kind != BindingKind::kLocal || local.declaration != DeclarationKind::kLet ||
                            declaration != DeclarationKind::kLet)) ||
            local.evidence != NameEvidence::kSynthesized ||
            local.scope != tree.body_scope ||
            binding.external || binding.origin != &binding || plan.Storage(symbol) != symbol ||
            use.unlocated || use.first != id || use.writes != BindingScopeUse::Writes::kOne ||
            use.capture_at_or_before_first_use) continue;
        if (candidates_[*candidate].function->sendable ||
            !candidates_[*candidate].named || !candidates_[*candidate].depth) continue;
        binding.declaration = &candidates_[*candidate];
        any = true;
      }
    }
    return any;
  }
  struct ClassAlias {
    const ClassTree* definition;
    bool temporary;
    bool captured = false;
    std::optional<std::size_t> replacement;
  };
  using ClassAliases = std::map<const SymbolScope*, ClassAlias>;

  // Class values may flow through several private copies before publication.
  // Derive spelling only: the captured cell and the mutable export retain their
  // distinct writes, initialization timing and identities (debug_recovery.mjs).
  ClassAliases PlanClassAliases() {
    ClassAliases aliases;
    if (std::ranges::none_of(trees_, [](const auto& v) { return !v.tree->captures.empty(); }))
      return aliases;
    for (std::size_t i = 0; i < trees_.size(); ++i) {
      const auto& view = trees_[i];
      const auto& tree = *view.tree;
      if (!view.creates_class || !entered_[i] || tree.script_scope) continue;
      const auto& plan = *projections_[i];
      if (!plan.capture_uses_complete || !HasScopeUses(tree, plan)) continue;
      std::vector<std::vector<SymbolId>> copies(tree.symbols.size());
      std::vector<std::pair<SymbolId, const ClassTree*>> pending;
      const auto define = [&](SymbolId target, ExprId rhs) {
        target = plan.Storage(target);
        if (plan.scope_uses[target.value].writes != BindingScopeUse::Writes::kOne) return;
        const auto& value = tree.expressions[rhs.value].expression;
        if (const auto* creation = std::get_if<ClassExpr>(&value)) {
          const auto& candidate = candidates_[Find(*creation->definition)];
          if (candidate.named && candidate.depth && !creation->definition->sendable &&
              candidate.Name().find(u'$') == std::u16string_view::npos)
            pending.emplace_back(target, creation->definition.get());
        } else if (const auto* read = std::get_if<SymbolExpr>(&value)) {
          if (!plan.ReadLiteral(rhs, read->symbol))
            copies[plan.ReadBinding(rhs, read->symbol).value].push_back(target);
        }
      };
      for (const auto& node : tree.statements)
        if (const auto* decl = std::get_if<DeclarationStmt>(&node.statement); decl && decl->initializer)
          define(decl->symbol, *decl->initializer);
      for (const auto& node : tree.expressions)
        if (const auto* write = std::get_if<AssignmentExpr>(&node.expression))
          if (const auto* target = std::get_if<SymbolTarget>(&write->target))
            define(target->symbol, write->value);
      for (std::size_t at = 0; at < pending.size(); ++at) {
        const auto [id, cls] = pending[at];
        const auto& symbol = tree.symbols[id.value];
        const auto& slot = symbols_[view.symbols + id.value];
        const bool temporary = symbol.kind == BindingKind::kCompilerTemporary;
        // A matching binding can already own a native class declaration.
        if (tree.names[symbol.name.value] == cls->name || slot.declaration ||
            slot.origin != &slot || slot.external || symbol.evidence != NameEvidence::kSynthesized ||
            (!temporary && symbol.kind != BindingKind::kLocal)) continue;
        if (!aliases.emplace(&slot, ClassAlias{cls, temporary, false, {}}).second) continue;
        for (auto copy : copies[id.value]) pending.emplace_back(copy, cls);
      }
    }
    return aliases;
  }

  // Resolve aliases used only by statement targets too. Function declarations
  // and class references share the same memoized capture ownership chain.
  void CheckCapturedNames(ClassAliases& aliases) {
    for (std::size_t i = 0; i < trees_.size(); ++i) {
      if (!entered_[i]) continue;
      const auto& view = trees_[i];
      // Partial and syntax-only projections omit scope summaries. A missing
      // write proof must veto promotion at the resolved outer binding.
      const auto& plan = *projections_[i];
      for (const auto& capture : view.tree->captures) {
        BindingDepth(i, capture.symbol);
        auto* origin = symbols_[view.symbols + capture.symbol.value].origin;
        if (!origin) continue;
        if (!HasScopeUses(*view.tree, plan) ||
            plan.scope_uses[capture.symbol.value].writes != BindingScopeUse::Writes::kNone) {
          origin->declaration = nullptr;
          aliases.erase(origin);
        } else if (auto hit = aliases.find(origin); hit != aliases.end()) {
          hit->second.captured = true;
        }
      }
    }
    std::set<const ClassTree*> captured;
    for (const auto& [slot, alias] : aliases)
      if (alias.captured) captured.insert(alias.definition);
    std::erase_if(aliases, [&](const auto& pair) {
      const auto& alias = pair.second;
      return !alias.captured && !(alias.temporary && captured.contains(alias.definition));
    });
  }
  void AssignPrivateNames(ClassNames& result) {
    // Reserve names from every destination layer and class body once. The
    // general name planner already visits the same immutable tree inventory.
    PhaseArena name_rows;
    std::pmr::vector<std::size_t> sendable{&name_rows}, discards{&name_rows}, generators{&name_rows},
        bindings{&name_rows}, rest_keys{&name_rows}, call_activations{&name_rows}, matches{&name_rows};
    std::pmr::vector<const std::u16string*> generated{&name_rows};
    std::pmr::vector<std::u16string_view> source_names{&name_rows};
    const bool check_members = ownership_ == Ownership::kPrinted && class_count_ != 0;
    const bool declarations = PlanDeclarations();
    auto aliases = check_members ? PlanClassAliases() : ClassAliases{};
    if (declarations || !aliases.empty()) CheckCapturedNames(aliases);
    std::pmr::set<std::u16string_view> reserved_names{&name_rows};
    std::pmr::set<std::string_view> reserved_ascii{&name_rows};
    // A unique spelling occurs once as the inferred name itself. A second
    // occurrence (including another proposal, field, import or global) keeps
    // the original binding. Check all destinations in the existing inventory.
    enum class Occurrences : std::uint8_t { kNone, kOne, kMany };
    std::pmr::vector<Occurrences> occurrences{&name_rows};
    if (declarations) occurrences.resize(names_.size());
    bool reference_shadowed = false;
    const auto remember = [&]<class Text>(const Text& name, bool synthetic = false) {
      if (!aliases.empty() && !name.empty()) {
        if constexpr (std::is_same_v<typename Text::value_type, char16_t>) reserved_names.emplace(name);
        else reserved_ascii.emplace(name);
      }
      if (declarations && !name.empty()) {
        const auto less = [&](const auto& a, const auto& b) {
          return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end());
        };
        const auto found = std::lower_bound(names_.begin(), names_.end(), name, less);
        if (found != names_.end() && !less(name, *found)) {
          auto& count = occurrences[found - names_.begin()];
          count = count == Occurrences::kNone ? Occurrences::kOne : Occurrences::kMany;
        }
      }
      if (check_members && !name.empty() && name.back() >= '0' && name.back() <= '9') {
        ReserveNumber(name, "binding", '\0', bindings);
        if constexpr (std::is_same_v<typename Text::value_type, char16_t>) {
          if (!synthetic) Grow(source_names, std::u16string_view(name));
        }
      }
      if (needs_sendable_reference_ && !reference_shadowed && name.size() == kSendableReferenceName.size()) {
        reference_shadowed = std::ranges::equal(name, kSendableReferenceName);
      }
      if (needs_sendable_storage_ || needs_sendable_reference_)
        ReserveNumber(name, kSendableStorageNamespace, '\0', sendable);
      if (needs_array_discards_)
        ReserveNumber(name, kDiscardedPatternElement, '_', discards);
      if (needs_private_generator_)
        ReserveNumber(name, kPrivateGenerator, '_', generators);
      if (needs_rest_key_selector_)
        ReserveNumber(name, kObjectRestKeySelector, '\0', rest_keys);
      if (needs_match_) ReserveNumber(name, kBranchMatch, '\0', matches);
      if (needs_guarded_call_activation_)
        ReserveNumber(name, kGuardedCallActivation, '\0', call_activations);
    };
    // Constructors, field initializers and sibling methods have separate name
    // arenas. Reserve their source spellings together, but only adapt generated
    // bindings. A capture borrows its declaration's spelling across arenas.
    std::pmr::vector<std::uint8_t> synthetic{&name_rows};
    std::pmr::vector<std::uint8_t> binding_counts{&name_rows};
    if (check_members || declarations) {
      std::size_t largest = 0;
      for (const auto& view : trees_) {
        largest = std::max(largest, view.tree->names.size());
      }
      if (check_members) synthetic.resize(largest);
      if (declarations || !aliases.empty()) binding_counts.resize(largest);
    }
    for (const auto& view : trees_) {
      const auto& tree = *view.tree;
      if (declarations || !aliases.empty()) {
        // BindingName addresses a name entry. A shared entry cannot express
        // different renames, even for two disjoint lexical slots.
        std::fill_n(binding_counts.begin(), tree.names.size(), 0);
        for (const auto& symbol : tree.symbols) {
          RequireTree(symbol.name.value < tree.names.size(), Error::kName);
          auto& count = binding_counts[symbol.name.value];
          if (count < 2) ++count;
        }
        for (std::size_t i = 0; i < tree.symbols.size(); ++i) {
          const auto name = tree.symbols[i].name;
          if (tree.inferred_name == name) remember(tree.names[name.value]);
          auto* origin = symbols_[view.symbols + i].origin;
          if (origin && binding_counts[name.value] > 1) {
            origin->declaration = nullptr;
            aliases.erase(origin);
          }
        }
      }
      if (check_members) {
        std::fill_n(synthetic.begin(), tree.names.size(), 0);
        for (const auto& symbol : tree.symbols) {
          if (symbol.evidence != NameEvidence::kSynthesized || symbol.kind == BindingKind::kModule) continue;
          RequireTree(symbol.name.value < tree.names.size(), Error::kName);
          synthetic[symbol.name.value] = 1;
        }
        const auto preserve = [&](SymbolId symbol) {
          RequireTree(symbol.value < tree.symbols.size(), Error::kBinding);
          const auto name = tree.symbols[symbol.value].name;
          RequireTree(name.value < tree.names.size(), Error::kName);
          synthetic[name.value] = 0;
        };
        for (const auto& alias : tree.modules) preserve(alias.symbol);
        for (const auto& capture : tree.captures)
          if (!OwnerTree(capture.target.owner)) preserve(capture.symbol);
      }
      for (std::size_t i = 0; i < tree.names.size(); ++i) {
        const bool generated_name = check_members && synthetic[i];
        remember(tree.names[i], generated_name);
        if (generated_name) Grow(generated, &tree.names[i]);
      }
    }
    for (const auto& candidate : candidates_) {
      if (!candidate.definition) continue;
      const auto& cls = *candidate.definition;
      remember(cls.name);
      for (const auto& member : cls.members)
        if (member) remember(member->Name());
      if (cls.instance_fields && !cls.instance_fields->Family() && !cls.instance_fields->Captures())
        for (const auto& name : cls.instance_fields->Tree().names) remember(name);
    }
    if (scope_) {
      for (const auto name : scope_->enclosing_bindings) remember(name);
      for (const auto name : scope_->record_bindings) remember(name);
      for (const auto& name : scope_->module_local_names) remember(name);
      for (const auto name : scope_->import_names) remember(name);
      for (const auto& name : scope_->import_bindings) remember(name);
      for (const auto name : scope_->parameter_bindings) remember(name);
      remember(scope_->class_binding);
      remember(scope_->self_binding);
      if (scope_->module_enclosure)
        for (const auto& name : scope_->module_enclosure->Names()) remember(name);
      if (check_members || declarations || needs_array_discards_ || needs_private_generator_ ||
          needs_rest_key_selector_ || needs_guarded_call_activation_ || needs_match_) {
        if (scope_->realm_binding) remember(scope_->realm_binding->name);
        if (scope_->symbol_binding) remember(scope_->symbol_binding->name);
        if (scope_->argument_snapshot_binding) remember(scope_->argument_snapshot_binding->name);
        if (scope_->receiver_call_binding) remember(scope_->receiver_call_binding->name);
        if (scope_->construct_apply_binding) remember(scope_->construct_apply_binding->name);
        if (scope_->iterator_bindings) {
          remember(scope_->iterator_bindings->acquire);
          remember(scope_->iterator_bindings->check_object);
        }
      }
    }
    result.sendable_reference_types = needs_sendable_reference_;
    const auto sort = [&](auto& used) {
      std::sort(used.begin(), used.end(), [&](auto a, auto b) { return a < b; });
    };
    const auto next_name = [&](auto& reserved, auto end, std::size_t& name) {
      while (reserved != end && *reserved <= name) {
        if (*reserved++ == name) ++name;
      }
      return name++;
    };
    if (declarations || !aliases.empty()) {
      std::map<std::u16string, std::size_t> suffixes;
      for (const auto& view : trees_) {
        const auto& tree = *view.tree;
        for (std::size_t i = 0; i < tree.symbols.size(); ++i) {
          const auto& binding = symbols_[view.symbols + i];
          if (auto alias = aliases.find(binding.origin); alias != aliases.end()) {
            auto& role = alias->second;
            if (!role.replacement) {
              const auto base = role.definition->name + (role.temporary ? u"Class" : u"Ref");
              auto& next = suffixes[base];
              for (;;) {
                auto name = base;
                if (++next > 1) {
                  const auto suffix = std::to_string(next);
                  name.append(suffix.begin(), suffix.end());
                }
                if (reserved_names.contains(name) ||
                    reserved_ascii.contains(std::string(name.begin(), name.end()))) continue;
                role.replacement = result.replacements.size();
                Grow(result.replacements, name);
                break;
              }
            }
            Grow(result.renames, ClassNames::Rename{&tree.names[tree.symbols[i].name.value], *role.replacement});
            continue;
          }
          auto* candidate = binding.origin ? binding.origin->declaration : nullptr;
          if (!candidate || occurrences[candidate->group] != Occurrences::kOne) continue;
          if (!candidate->replacement) {
            candidate->replacement = result.replacements.size();
            Grow(result.replacements, std::u16string(candidate->Name()));
          }
          const auto* original = &tree.names[tree.symbols[i].name.value];
          Grow(result.renames, ClassNames::Rename{original, *candidate->replacement,
              binding.origin == &binding && AllowsNamedSelf(candidate->function->callable)});
        }
      }
      std::ranges::sort(result.renames, [&](auto a, auto b) {
        return std::less<>{}(a, b);
      }, &ClassNames::Rename::original);
    }
    if (!source_names.empty() && !generated.empty()) {
      const auto less = [&](auto a, auto b) { return Less(a, b); };
      std::ranges::sort(source_names, less);
      std::erase_if(generated, [&](const auto* name) {
        if (std::ranges::binary_search(result.renames, name, [&](auto a, auto b) {
              return std::less<>{}(a, b);
            }, &ClassNames::Rename::original))
          return true;
        return !std::binary_search(source_names.begin(), source_names.end(), std::u16string_view(*name), less);
      });
      // Give the same substitution to a declaration and every capture. Each
      // chosen spelling is absent from the entire original inventory, so the
      // substitution cannot change lexical lookup or merge distinct names.
      std::ranges::sort(generated, [&](auto a, auto b) { return Less(*a, *b); });
      sort(bindings);
      auto taken = bindings.begin();
      std::size_t next = 0;
      const std::u16string* previous = nullptr;
      for (const auto* name : generated) {
        if (!previous || *previous != *name) {
          const auto number = std::to_string(next_name(taken, bindings.end(), next));
          std::u16string replacement = u"binding";
          replacement.append(number.begin(), number.end());
          Grow(result.replacements, replacement);
          previous = name;
        }
        Grow(result.renames, ClassNames::Rename{name, result.replacements.size() - 1});
      }
      std::ranges::sort(result.renames, [&](auto a, auto b) {
        return std::less<>{}(a, b);
      }, &ClassNames::Rename::original);
    }
    if (needs_array_discards_) {
      sort(discards);
      auto reserved = discards.begin();
      std::size_t name = 0;
      result.discarded_pattern_group = next_name(reserved, discards.end(), name);
    }
    if (needs_private_generator_) {
      sort(generators);
      auto reserved = generators.begin();
      std::size_t name = 0;
      result.private_generator_group = next_name(reserved, generators.end(), name);
    }
    if (needs_rest_key_selector_) {
      sort(rest_keys);
      auto reserved = rest_keys.begin();
      std::size_t name = 0;
      result.object_rest_key_selector = next_name(reserved, rest_keys.end(), name);
    }
    if (needs_match_) {
      sort(matches);
      auto reserved = matches.begin();
      std::size_t name = 0;
      result.branch_match = next_name(reserved, matches.end(), name);
    }
    if (needs_guarded_call_activation_) {
      sort(call_activations);
      auto reserved = call_activations.begin();
      std::size_t name = 0;
      result.guarded_call_activation = next_name(reserved, call_activations.end(), name);
    }
    if (!needs_sendable_storage_ && !reference_shadowed) return;
    sort(sendable);
    std::size_t name = 0;
    auto reserved = sendable.begin();
    if (needs_sendable_storage_) result.sendable_storage_namespace = next_name(reserved, sendable.end(), name);
    if (reference_shadowed) result.sendable_reference_alias = next_name(reserved, sendable.end(), name);
  }
  bool Less(std::u16string_view a, std::u16string_view b) {
    return a < b;
  }
  std::optional<std::size_t> OwnerTree(FunctionOwnerId owner) {
    const auto at = std::lower_bound(owners_.begin(), owners_.end(), owner, [&](auto a, auto b) {
      return a.owner < b;
    });
    if (at == owners_.end() || at->owner != owner) return {};
    return at->tree;
  }
  std::size_t Find(FunctionOwnerId owner) {
    const auto found = OwnerTree(owner); RequireTree(found.has_value(), Error::kBinding); return *found;
  }
  std::size_t Find(const ClassTree& tree) {
    // AST class definitions have unique creation ownership. The pointer index
    // is built once below by sorting; it makes no semantic selection by order.
    if (class_order_.empty()) {
      class_order_.resize(class_count_);
      for (std::size_t i = 0; i < class_count_; ++i) class_order_[i] = i;
      std::sort(class_order_.begin(), class_order_.end(), [&](auto a, auto b) {
        return std::less<const ClassTree*>{}(candidates_[a].definition, candidates_[b].definition);
      });
    }
    const auto at = std::lower_bound(class_order_.begin(), class_order_.end(), &tree, [&](auto i, auto p) {
      return std::less<const ClassTree*>{}(candidates_[i].definition, p);
    });
    RequireTree(at != class_order_.end() && candidates_[*at].definition == &tree, Error::kBinding); return *at;
  }
  void Push(Task task) { tasks_.push_back(task); }
  void PopName(std::size_t i) {
    auto& candidate = candidates_[i];
    RequireTree(candidate.active && heads_[candidate.group] == i, Error::kBinding);
    heads_[candidate.group] = candidate.name_previous;
    if (candidate.previous) candidates_[*candidate.previous].next = candidate.next;
    if (candidate.next) candidates_[*candidate.next].previous = candidate.previous;
    else tail_ = candidate.previous;
    candidate.active = false;
  }
  void Unknown() {
    while (tail_) { const auto i = *tail_; candidates_[i].named = false; PopName(i); }
  }
  void Reference(std::u16string_view name, std::size_t binding_depth) {
    const auto at = std::lower_bound(names_.begin(), names_.end(), name, [&](auto a, auto b) { return Less(a,b); });
    if (at == names_.end() || Less(name, *at)) return;
    auto& head = heads_[static_cast<std::size_t>(at - names_.begin())];
    // Only scopes below the real binding can shadow it. Each unsafe candidate
    // is retired once, including dense nested classes and unknown bodies.
    while (head && candidates_[*head].depth > binding_depth) {
      const auto i = *head; candidates_[i].named = false; PopName(i);
    }
  }
  std::size_t BindingDepth(std::size_t owner, SymbolId symbol) {
    auto* binding = &symbols_[trees_[owner].symbols + symbol.value];
    // Captures are aliases, not declarations in their synthetic capture scope.
    // Parent-before-child source ownership makes their target depth available;
    // memoize aliases so every capture edge is resolved at most once.
    std::size_t count = 0;
    while (!binding->depth && !binding->external) {
      RequireTree(binding->capture.has_value(), Error::kBinding);
      const auto target = *binding->capture;
      const auto parent = OwnerTree(target.owner);
      if (!parent) { binding->external = true; break; }
      RequireTree(target.symbol.value < trees_[*parent].tree->symbols.size(), Error::kRange);
      RequireTree(count < capture_path_.size(), Error::kBinding); capture_path_[count++] = binding;
      binding = &symbols_[trees_[*parent].symbols + target.symbol.value];
    }
    const auto depth = binding->external ? 0 : *binding->depth;
    while (count) {
      auto* alias = capture_path_[--count];
      alias->depth = depth;
      alias->origin = binding->origin;
    }
    return depth;
  }
  void Symbol(std::size_t owner, SymbolId symbol) {
    const auto& tree = *trees_[owner].tree;
    RequireTree(symbol.value < tree.symbols.size(), Error::kRange);
    RequireTree(tree.symbols[symbol.value].name.value < tree.names.size(), Error::kRange);
    Reference(tree.names[tree.symbols[symbol.value].name.value], BindingDepth(owner, symbol));
  }
  void Walk(EnterTree at) {
    RequireTree(!entered_[at.tree], Error::kOwnership); entered_[at.tree] = 1;
    const auto& view = trees_[at.tree]; const auto& tree = *view.tree;
    for (std::size_t i = 0; i < tree.symbols.size(); ++i) {
      auto& binding = symbols_[view.symbols + i];
      if (tree.symbols[i].kind == BindingKind::kModule) binding.external = true;
      if (!binding.capture && !binding.external) {
        binding.depth = depth_;
        binding.origin = &binding;
      }
    }
    if (!tree.recovery_issues.empty()) Unknown();
    for (std::size_t i = tree.expressions.size(); i; --i) {
      if (!incoming_[view.expressions + i - 1]) Push(Expression{at.tree, {static_cast<std::uint32_t>(i - 1)}});
    }
  }
  void Walk(Expression at) {
    if (ownership_ == Ownership::kPrinted) {
      if(projections_[at.tree]->transports[at.expression.value])return;
      const auto replacement = projections_[at.tree]->replacements[at.expression.value];
      if (replacement) { Push(Expression{at.tree, *replacement}); return; }
    }
    const auto& tree = *trees_[at.tree].tree; const auto& expression = tree.expressions[at.expression.value].expression;
    if (const auto* created = std::get_if<ClassExpr>(&expression)) {
      Push(EnterClass{Find(*created->definition), at}); return;
    }
    if (const auto* created = std::get_if<FunctionExpr>(&expression)) {
      const auto child = Find(created->child);
      if (const auto candidate = trees_[child].function_candidate) EnterName(*candidate);
      Push(EnterTree{child});
      return;
    }
    if (const auto* read = std::get_if<SymbolExpr>(&expression)) {
      if (ownership_ == Ownership::kCanonical) Symbol(at.tree, read->symbol);
      else {
        const auto& projection = *projections_[at.tree];
        if (!projection.ReadLiteral(at.expression,read->symbol))
          Symbol(at.tree, projection.ReadBinding(at.expression,read->symbol));
      }
    }
    if (const auto* update = std::get_if<UpdateExpr>(&expression)) Symbol(at.tree, ownership_ == Ownership::kPrinted ? projections_[at.tree]->Storage(update->symbol) : update->symbol);
    if (const auto* assignment = std::get_if<AssignmentExpr>(&expression))
      if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) Symbol(at.tree, ownership_ == Ownership::kPrinted ? projections_[at.tree]->Storage(target->symbol) : target->symbol);
    if (const auto* key = std::get_if<UnaryExpr>(&expression);
        key && key->operation == TreeUnary::kSavedPropertyKey) Reference(u"Reflect", 0);
    if (const auto* global = std::get_if<GlobalNameExpr>(&expression)) {
      RequireTree(global->name.value < tree.names.size(), Error::kRange);
      Reference(tree.names[global->name.value], 0);
    }
    if (std::holds_alternative<RealmObjectExpr>(expression)) {
      const auto binding = ResolveRealmBinding(scope_); if (binding) Reference(binding->name, 0); else Unknown();
    }
    if (std::holds_alternative<SymbolConstructorExpr>(expression)) {
      const auto binding = ResolveSymbolBinding(scope_); if (binding) Reference(*binding, 0); else Unknown();
    }
    if (const auto operation = HostOperationOf(expression)) {
      const auto binding = ResolveHostOperation(scope_, *operation);
      if (binding) Reference(*binding, 0); else Unknown();
    }
    if (const auto* snapshot=std::get_if<ArgumentSnapshotExpr>(&expression); snapshot && snapshot->form==ArgumentSnapshotForm::kExactFactory) {
      const auto binding = ResolveArgumentSnapshotBinding(scope_); if (binding) Reference(*binding, 0); else Unknown();
    }
    VisitExpressionChildren(tree, expression, [&](ExprId child) { Push(Expression{at.tree,child}); });
  }
  void EnterName(std::size_t index) {
    auto& candidate = candidates_[index]; candidate.depth = ++depth_;
    if (candidate.named) {
      candidate.active = true; candidate.name_previous = heads_[candidate.group]; heads_[candidate.group] = index;
      candidate.previous = tail_; if (tail_) candidates_[*tail_].next = index; tail_ = index;
    }
    Push(LeaveName{index});
  }
  void Walk(EnterClass at) {
    EnterName(at.candidate);
    const auto& tree = *candidates_[at.candidate].definition;
    if (!tree.BodiesPrepared()) Unknown();
    if (tree.initializer) Push(EnterTree{Find(tree.initializer->Tree().owner)});
    if (tree.instance_fields && (tree.instance_fields->Family() || tree.instance_fields->Captures()))
      Push(EnterTree{Find(tree.instance_fields->Tree().owner)});
    for (const auto& definition : tree.definitions)
      for (const auto& member : definition.bodies) if (member) Push(EnterTree{Find(member->Family().members[member->Family().root.value].tree.owner)});
    for (const auto& member : tree.members) if (member) Push(EnterTree{Find(member->Family().members[member->Family().root.value].tree.owner)});
    if (tree.constructor) Push(EnterTree{Find(tree.constructor->Family().members[tree.constructor->Family().root.value].tree.owner)});
    if (at.creation) {
      // Heritage and keys both see the native inner name, still in TDZ. A
      // reference to a different binding has to survive that scope change.
      const auto& owner = *trees_[at.creation->tree].tree;
      VisitExpressionChildren(owner, owner.expressions[at.creation->expression.value].expression,
          [&](ExprId child) { Push(Expression{at.creation->tree, child}); });
    }
  }
  void Walk(LeaveName at) { if (candidates_[at.candidate].active) PopName(at.candidate); RequireTree(depth_ != 0, Error::kScope); --depth_; }
  const GlobalScope* scope_;
  Ownership ownership_;
  std::span<const SourceVariables> supplied_;
  std::vector<SourceVariables> prepared_;
  std::vector<const BindingInitializers*> projections_;
  std::vector<TreeView> trees_;
  std::vector<Owner> owners_;
  std::vector<Candidate> candidates_;
  std::size_t class_count_ = 0;
  std::vector<std::size_t> candidate_order_, class_order_;
  std::vector<std::u16string_view> names_;
  std::vector<std::optional<std::size_t>> heads_;
  std::vector<SymbolScope> symbols_;
  std::vector<SymbolScope*> capture_path_;
  std::vector<std::uint8_t> incoming_, entered_;

  std::pmr::vector<Task> tasks_;
  std::optional<std::size_t> tail_;
  std::size_t depth_ = 0;
  bool needs_sendable_storage_ = false;
  bool needs_array_discards_ = false;
  bool needs_rest_key_selector_ = false;
  bool needs_guarded_call_activation_ = false;
  bool needs_match_ = false;
  bool needs_sendable_reference_ = false;
  bool needs_private_generator_ = false;
  bool needs_concurrent_imports_ = false;
};
template<class Input> std::variant<ClassNames, Error> Plan(const Input& input, const GlobalScope* scope, Ownership ownership = Ownership::kCanonical, std::span<const SourceVariables> prepared = {}) {
  TreePrintTrace trace(true);
  TreePrintSiteScope site(TreePrintSite::kClassNamePlanning);
  try {
    if constexpr (std::is_same_v<Input, ConstructedFamily>) return NamePlan(scope,ownership,prepared).Run(&input,nullptr);
    else if constexpr (std::is_same_v<Input, FunctionTree>) return NamePlan(scope,ownership,prepared).Run(nullptr,nullptr,&input);
    else return NamePlan(scope,ownership,prepared).Run(nullptr,&input);
  } catch (Error error) {trace.failure.cause=error;trace.Propagate();return error; }
  catch (const std::bad_alloc&) { trace.Propagate();return Error::kResourceLimit; }
  catch (const std::length_error&) { trace.Propagate();return Error::kResourceLimit; }
}
}
std::u16string_view ClassNames::BindingName(const std::u16string& name) const {
  if (renames.empty()) return name;
  const auto at = std::ranges::lower_bound(renames, &name, std::less<>{}, &Rename::original);
  if (at == renames.end() || at->original != &name) return name;
  return replacements[at->replacement];
}
std::optional<std::u16string_view> ClassNames::DeclarationName(const std::u16string& name) const {
  const auto at = std::ranges::lower_bound(renames, &name, std::less<>{}, &Rename::original);
  if (at == renames.end() || at->original != &name || !at->function_declaration) return {};
  return replacements[at->replacement];
}
bool ClassNames::CanNameFunction(const FunctionTree& tree) const {
  return std::ranges::binary_search(named_functions, &tree, std::less<>{});
}
ClassNames::Use ClassNames::Lookup(const ClassTree& tree) const {
  const auto at = std::lower_bound(entries.begin(), entries.end(), &tree, [&](auto a, auto p) {
    return std::less<const ClassTree*>{}(a.definition,p);
  });
  return {at != entries.end() && at->definition == &tree && at->named};
}
ClassNames::Variables ClassNames::Lookup(const FunctionTree& tree) const {
  const auto at=std::lower_bound(prepared.begin(),prepared.end(),&tree,[&](const auto& plan,auto key){
    return std::less<const FunctionTree*>{}(plan.tree,key);
  });
  return {at!=prepared.end()&&at->tree==&tree?&*at:nullptr};
}
std::variant<ClassNames, TreeStructureError> PlanClassNames(const ConstructedFamily& input, const GlobalScope* scope) { return Plan(input,scope); }
std::variant<ClassNames, TreeStructureError> PlanClassNames(const FunctionTree& input, const GlobalScope* scope) { return Plan(input,scope); }
std::variant<ClassNames, TreeStructureError> PlanClassNames(const ClassTree& input, const GlobalScope* scope) { return Plan(input,scope); }
std::variant<ClassNames, TreeStructureError> PlanPrintedClassNames(const ConstructedFamily& input, const GlobalScope* scope, std::span<const SourceVariables> prepared) { return Plan(input,scope,Ownership::kPrinted,prepared); }
std::variant<ClassNames, TreeStructureError> PlanPrintedClassNames(const FunctionTree& input, const GlobalScope* scope, std::span<const SourceVariables> prepared) { return Plan(input,scope,Ownership::kPrinted,prepared); }
std::variant<ClassNames, TreeStructureError> PlanPrintedClassNames(const ClassTree& input, const GlobalScope* scope, std::span<const SourceVariables> prepared) { return Plan(input,scope,Ownership::kPrinted,prepared); }

}
