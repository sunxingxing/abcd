// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "lexical_super.h"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>

#include "class_tree.h"
#include "tree_checks.h"
#include "flow_liveness.h"
#include "flow_dominance.h"

namespace abcd::source {
namespace {
using Error = FamilyError;
void Require(bool condition, Error error) { if (!condition) throw error; }
struct NodeId { std::size_t value; };
enum class IdentityKind : std::uint8_t { kBottom, kReceiver, kUnknown };
struct Identity {
  IdentityKind kind = IdentityKind::kBottom;
  FunctionOwnerId owner{};
  bool operator==(const Identity&) const = default;
};
struct Node { Identity identity; std::optional<std::size_t> first; bool input = false; };
struct Edge { NodeId target; std::optional<std::size_t> next; };
struct TreeNodes {
  const FunctionTree* tree;
  const OriginalFlow* original;
  std::size_t symbols = 0, expressions = 0;
  bool local_receivers = false;
};
struct Obligation { FunctionOwnerId function, home; ExprId receiver; SuperReceiver form; };
class Check {
 public:
  explicit Check(analysis::SemanticBudget budget) : budget_(budget) {}
  analysis::SemanticBudget Run(const ConstructedFamily& family,
      std::span<const CapturedReceiverIdentity> receivers) {
    for (std::size_t i = 1; i < receivers.size(); ++i) {
      budget_.Step();
      Require(receivers[i - 1].Key() < receivers[i].Key(), Error::kSuperReceiver);
    }
    std::vector<std::optional<FunctionOwnerId>> homes;
    budget_.Array(homes, family.members.size());
    Require(family.order.size() == family.members.size() &&
        family.parents.size() == family.members.size(), Error::kHomeObject);
    for (const auto id : family.order) {
      budget_.Step(); Require(id.value < family.members.size(), Error::kHomeObject);
      const auto& tree = family.members[id.value].tree;
      if (id == family.root) {
        Require(tree.home_object != HomeObjectBinding::kLexicalClass, Error::kHomeObject);
      } else {
        const auto parent = family.parents[id.value];
        Require(parent && parent->function.value < homes.size(), Error::kHomeObject);
        if (IsArrowCallable(tree.callable)) homes[id.value] = homes[parent->function.value];
        if (tree.home_object == HomeObjectBinding::kLexicalClass)
          Require(homes[id.value].has_value(), Error::kHomeObject);
      }
      if (tree.home_object == HomeObjectBinding::kClass) homes[id.value] = tree.owner;
      if (homes[id.value]) Collect(tree, family.members[id.value].flow.original.get(), *homes[id.value], receivers);
    }
    if (obligations_.empty()) return {budget_.Bytes(), budget_.Work()};
    for (const auto& member : family.members) AddTree(member.tree, member.flow.original.get());
    return Solve();
  }
  analysis::SemanticBudget Run(const FunctionTree& tree, const OriginalFlow* original) {
    Require(tree.home_object != HomeObjectBinding::kLexicalClass, Error::kHomeObject);
    if (tree.home_object == HomeObjectBinding::kClass) Collect(tree, original, tree.owner, {});
    if (obligations_.empty()) return {budget_.Bytes(), budget_.Work()};
    for (const auto& node : tree.expressions) {
      budget_.Step();
      Require(!std::holds_alternative<FunctionExpr>(node.expression), Error::kSuperReceiver);
    }
    AddTree(tree, original);
    return Solve();
  }
 private:
  void Collect(const FunctionTree& tree, const OriginalFlow* original, FunctionOwnerId home,
      std::span<const CapturedReceiverIdentity> receivers) {
    if (tree.home_object == HomeObjectBinding::kNone) return;
    const auto proven = original ? std::span<const OriginalSuperReceiver>(original->super_receivers) :
        std::span<const OriginalSuperReceiver>{};
    if (!proven.empty()) {
      Require(tree.callable == CallableKind::kDerivedConstructor && home == tree.owner &&
          tree.identity == original->identity && tree.method == original->method &&
          tree.value_revision == original->value_revision && tree.cfg_revision == original->cfg_revision,
          Error::kSuperReceiver);
    }
    auto proof = proven.begin();
    for (std::uint32_t i = 0; i < tree.expressions.size(); ++i) {
      budget_.Step();
      const ExprId property{i};
      const auto receiver = SuperPropertyBase(tree.expressions[i].expression);
      if (proof != proven.end() && proof->property == property) {
        Require(receiver && proof->base == receiver && SuperReceiverForm(tree, *receiver) &&
            proof->occurrence.value < original->uses.size(), Error::kSuperReceiver);
        const auto& use = original->uses[proof->occurrence.value];
        const auto* operation = std::get_if<analysis::OpId>(&use.owner);
        Require(operation && operation->value < original->operations.size() &&
            use.life == analysis::ValueLife::kLive && use.role == analysis::OperandRole::kBase &&
            use.purpose == analysis::ReadPurpose::kOperand, Error::kSuperReceiver);
        const auto& op = original->operations[operation->value];
        Require(op.life == analysis::ValueLife::kLive && op.use_count != 0 &&
            op.first_use == proof->occurrence && op.intrinsic_expression == property, Error::kSuperReceiver);
        ++proof;
        continue;
      }
      if (!receiver) continue;
      const auto form = SuperReceiverForm(tree, *receiver);
      Require(form.has_value(), Error::kSuperReceiver);
      if (*form == SuperReceiver::kThis) continue;
      if (*form == SuperReceiver::kCapture && !receivers.empty()) {
        const auto symbol = std::get<SymbolExpr>(tree.expressions[receiver->value].expression).symbol;
        const auto key = std::pair(tree.owner, symbol);
        const auto found = std::lower_bound(receivers.begin(), receivers.end(), key,
            [&](const auto& proof, auto target) { budget_.Step(); return proof.Key() < target; });
        if (found != receivers.end() && found->Key() == key) {
          Require(found->receiver == home, Error::kSuperReceiver);
          continue;
        }
      }
      Push(obligations_, Obligation{tree.owner, home, *receiver, *form});
    }
    Require(proof == proven.end(), Error::kSuperReceiver);
  }
  analysis::SemanticBudget Solve() {
    // Classes own separately prepared families. Include their writes, not just
    // ordinary FunctionExpr children: a captured cache may be mutated there.
    for (std::size_t t = 0; t < trees_.size(); ++t) {
      const auto* tree = trees_[t].tree;
      Require(tree->recovery_issues.empty(), Error::kSuperReceiver);
      for (const auto& expression : tree->expressions) {
        budget_.Step(); const auto* value = std::get_if<ClassExpr>(&expression.expression);
        if (!value) continue;
        Require(value->definition != nullptr, Error::kSuperReceiver);
        const auto& cls = *value->definition;
        Require(cls.omissions.empty(), Error::kSuperReceiver);
        const auto add = [&](const PreparedFamily& p) {
          for (const auto& member : p.Family().members) { budget_.Step(); AddTree(member.tree, member.flow.original.get()); }
        };
        if (cls.constructor) add(*cls.constructor);
        for (const auto& member : cls.members) { budget_.Step(); if (member) add(*member); }
        for (const auto& definition : cls.definitions) {
          budget_.Step();
          for (const auto& omission : definition.omissions) Require(!omission, Error::kSuperReceiver);
          for (const auto& member : definition.bodies) if (member) add(*member);
        }
        if (cls.initializer) {
          if (const auto* family = cls.initializer->Family()) {
            for (const auto& member : family->members) {
              budget_.Step(); AddTree(member.tree, member.flow.original.get());
            }
          } else AddTree(cls.initializer->Tree(), cls.initializer->Flow().original.get());
        }
        if (cls.instance_fields) {
          if (const auto* family = cls.instance_fields->Family()) {
            for (const auto& member : family->members) {
              budget_.Step(); AddTree(member.tree, member.flow.original.get());
            }
          } else AddTree(cls.instance_fields->Tree(), cls.instance_fields->Flow().original.get());
        }
      }
    }
    std::sort(trees_.begin(), trees_.end(), [&](const auto& a, const auto& b) {
      budget_.Step(); return a.tree->owner < b.tree->owner;
    });
    std::size_t count = 0;
    for (std::size_t t = 0; t < trees_.size(); ++t) {
      budget_.Step(); auto& tree = trees_[t];
      Require(!t || trees_[t - 1].tree->owner != tree.tree->owner, Error::kOwner);
      tree.symbols = count; AddCount(count, tree.tree->symbols.size());
      tree.expressions = count; AddCount(count, tree.tree->expressions.size());
    }
    for (const auto& obligation : obligations_) {
      budget_.Step();
      if (obligation.form != SuperReceiver::kLocal) continue;
      auto* tree = Find(obligation.function);
      Require(tree, Error::kSuperReceiver);
      tree->local_receivers = true;
    }
    budget_.Array(nodes_, count);
    // Each lattice node changes at most twice. Reserve the complete worklist
    // once; adjacency visits are O(V+E), independently of capture/copy depth.
    Require(count <= std::numeric_limits<std::size_t>::max() / 2, Error::kResourceLimit);
    Reserve(queue_, count * 2);
    for (const auto& tree : trees_) Constraints(tree);
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      budget_.Step(); if (!nodes_[i].input) Seed({i}, {IdentityKind::kUnknown, {}});
    }
    for (std::size_t q = 0; q < queue_.size(); ++q) {
      budget_.Step(); const auto source = queue_[q];
      for (auto edge = nodes_[source.value].first; edge; edge = edges_[*edge].next) {
        budget_.Step(); Seed(edges_[*edge].target, nodes_[source.value].identity);
      }
    }
    for (const auto& obligation : obligations_) {
      budget_.Step(); const auto* tree = Find(obligation.function);
      Require(tree, Error::kSuperReceiver);
      const auto identity = nodes_[Expression(*tree, obligation.receiver).value].identity;
      Require(identity.kind == IdentityKind::kReceiver && identity.owner == obligation.home,
          Error::kSuperReceiver);
    }
    return {budget_.Bytes(), budget_.Work()};
  }
  template<class T> void Reserve(std::vector<T>& values, std::size_t count) {
    budget_.Admit(count, sizeof(T)); values.reserve(count);
    budget_.Admit(values.capacity() - count, sizeof(T));
  }
  template<class T> void Push(std::vector<T>& values, T value) {
    budget_.Step();
    if (values.size() == values.capacity()) {
      Require(values.capacity() <= (std::numeric_limits<std::size_t>::max() - 1) / 2, Error::kResourceLimit);
      Reserve(values, values.capacity() * 2 + 1);
    }
    values.push_back(std::move(value));
  }
  void AddTree(const FunctionTree& tree, const OriginalFlow* original) { Push(trees_, TreeNodes{&tree, original}); }
  void AddCount(std::size_t& count, std::size_t add) {
    Require(add <= std::numeric_limits<std::size_t>::max() - count, Error::kResourceLimit); count += add;
  }
  TreeNodes* Find(FunctionOwnerId owner) {
    const auto at = std::lower_bound(trees_.begin(), trees_.end(), owner,
        [&](const auto& tree, auto wanted) { budget_.Step(); return tree.tree->owner < wanted; });
    return at != trees_.end() && at->tree->owner == owner ? &*at : nullptr;
  }
  NodeId Symbol(const TreeNodes& tree, SymbolId id) {
    Require(id.value < tree.tree->symbols.size(), Error::kSuperReceiver); return {tree.symbols + id.value};
  }
  NodeId Expression(const TreeNodes& tree, ExprId id) {
    Require(id.value < tree.tree->expressions.size(), Error::kSuperReceiver); return {tree.expressions + id.value};
  }
  void Seed(NodeId id, Identity incoming) {
    auto& node = nodes_[id.value]; node.input = true;
    auto joined = incoming;
    if (node.identity.kind == IdentityKind::kUnknown || incoming.kind == IdentityKind::kBottom) return;
    if (node.identity.kind == IdentityKind::kReceiver && node.identity != incoming)
      joined = {IdentityKind::kUnknown, {}};
    if (node.identity == joined) return;
    node.identity = joined;
    Require(queue_.size() < queue_.capacity(), Error::kResourceLimit); queue_.push_back(id);
  }
  void Unknown(NodeId id) { Seed(id, {IdentityKind::kUnknown, {}}); }
  void Link(NodeId from, NodeId to) {
    const auto first = nodes_[from.value].first;
    Push(edges_, Edge{to, first}); nodes_[from.value].first = edges_.size() - 1;
    nodes_[to.value].input = true;
  }
  void CheckLocalReads(const FunctionTree& tree, const RecoveryFlow& flow,
      const FlowInitializations& initialized) {
    std::vector<std::uint8_t> pending;
    budget_.Array(pending, tree.expressions.size());
    std::size_t count = 0;
    for (const auto& node : tree.expressions) {
      budget_.Step();
      const auto base = SuperPropertyBase(node.expression);
      if (!base || SuperReceiverForm(tree, *base) != SuperReceiver::kLocal) continue;
      Require(!pending[base->value], Error::kSuperReceiver);
      pending[base->value] = 1;
      ++count;
    }
    for (const auto& reference : flow.references) {
      budget_.Step();
      const auto* expression = std::get_if<ExprId>(&reference.site);
      if (reference.kind != FlowReferenceKind::kRead || !expression || !pending[expression->value]) continue;
      budget_.Step(1 + std::bit_width(initialized.completed.size()));
      Require(initialized.Completed(reference.binding, reference.point), Error::kSuperReceiver);
      pending[expression->value] = 0;
      --count;
    }
    Require(count == 0, Error::kSuperReceiver);
    budget_.Release(pending.capacity());
  }
  std::vector<std::uint8_t> UnobservedDeclarations(const TreeNodes& t) {
    const auto& tree = *t.tree;
    bool empty = false, creates = false, local = false;
    for (const auto& symbol : tree.symbols) {
      budget_.Step(); local |= symbol.kind == BindingKind::kLocal || symbol.kind == BindingKind::kCompilerTemporary;
    }
    for (const auto& expression : tree.expressions) {
      budget_.Step(); creates |= std::holds_alternative<FunctionExpr>(expression.expression) ||
          std::holds_alternative<ClassExpr>(expression.expression);
    }
    for (const auto& statement : tree.statements) {
      budget_.Step();
      const auto* declaration = std::get_if<DeclarationStmt>(&statement.statement);
      empty |= declaration && !declaration->initializer;
    }
    if (!empty && !(creates && local) && !t.local_receivers) return {};
    const auto start_bytes = budget_.ActiveBytes();
    std::vector<std::uint8_t> result;
    if (empty) budget_.Array(result, tree.statements.size());
    const auto retained = budget_.ActiveBytes() - start_bytes;
    {
      std::vector<std::optional<SymbolId>> aliases;
      std::vector<std::optional<PrimitiveId>> literals;
      std::vector<std::optional<ExprId>> replacements;
      std::vector<std::uint8_t> omitted, normal;
      std::vector<ExpressionEvaluation> effects;
      budget_.Array(aliases, tree.symbols.size()); budget_.Array(literals, tree.symbols.size());
      for (std::uint32_t i = 0; i < aliases.size(); ++i) { budget_.Step(); aliases[i] = SymbolId{i}; }
      budget_.Array(replacements, tree.expressions.size()); budget_.Array(normal, tree.expressions.size());
      budget_.Array(effects, tree.expressions.size()); budget_.Array(omitted, tree.statements.size());
      for (auto& effect : effects) { budget_.Step(); effect = ExpressionEvaluation::kRequired; }
      LegacyFlowProjection projection{aliases, literals, replacements, omitted, effects, normal};
      projection.original = t.original;
      auto built = BuildRecoveryFlow(tree, projection, budget_.Remaining());
      if (const auto* error = std::get_if<TreeStructureError>(&built)) throw *error;
      const auto& flow = std::get<RecoveryFlow>(built);
      budget_.Admit(flow.allocated_bytes, 1); budget_.Step(flow.work);
      if (flow.unit_captures_complete) {
        std::vector<LiveBinding> captures;
        budget_.Array(captures, flow.unit_captures.size());
        for (std::size_t i = 0; i < captures.size(); ++i) {
          budget_.Step(); captures[i] = {flow.unit_captures[i].point, flow.unit_captures[i].binding};
        }
        auto initialized = AnalyzeFlowInitializations(flow, captures, budget_.Remaining());
        if (const auto* error = std::get_if<TreeStructureError>(&initialized)) throw *error;
        const auto& completed = std::get<FlowInitializations>(initialized);
        budget_.Admit(completed.allocated_bytes, 1); budget_.Step(completed.work);
        if (t.local_receivers) CheckLocalReads(tree, flow, completed);
        for (const auto capture : captures) {
          budget_.Step(); const auto kind = tree.symbols[capture.binding.value].kind;
          // Dropping a captured read must not drop its TDZ failure. Incoming
          // aliases inherit this obligation; local storage must be initialized
          // in its current activation before it becomes visible to a closure.
          if ((kind == BindingKind::kLocal || kind == BindingKind::kCompilerTemporary) &&
              !completed.Completed(capture.binding, capture.point)) Unknown(Symbol(t, capture.binding));
        }
        if (empty) {
          auto analyzed = AnalyzeFlowLiveness(flow, budget_.Remaining(), captures);
          if (const auto* error = std::get_if<TreeStructureError>(&analyzed)) throw *error;
          const auto& live = std::get<FlowLiveness>(analyzed);
          budget_.Admit(live.allocated_bytes, 1); budget_.Step(live.work);
          budget_.Release(live.allocated_bytes - live.RetainedBytes());
          for (std::size_t i = 0; i < flow.definitions.size(); ++i) {
            budget_.Step(); const auto& definition = flow.definitions[i];
            if (definition.kind == FlowDefinitionKind::kUndefined && definition.declaration &&
                !live.live_definitions[i]) {
              Require(definition.declaration->value < result.size(), Error::kSuperReceiver);
              result[definition.declaration->value] = true;
            }
          }
        }
      } else {
        Require(!t.local_receivers, Error::kSuperReceiver);
        for (std::uint32_t i = 0; i < tree.symbols.size(); ++i) {
          budget_.Step(); if (tree.symbols[i].kind == BindingKind::kLocal ||
              tree.symbols[i].kind == BindingKind::kCompilerTemporary) Unknown(Symbol(t, {i}));
        }
      }
    }
    // The common reset-aware all-read liveness includes capture creation as an
    // explicit query. Only an unobserved synthetic undefined initialization is
    // omitted from the value join; no statement or initialization is erased.
    budget_.Release(budget_.ActiveBytes() - start_bytes - retained);
    return result;
  }
  void Constraints(const TreeNodes& t) {
    const auto& tree = *t.tree;
    for (std::size_t s = 0; s < tree.symbols.size(); ++s) {
      budget_.Step(); const auto kind = tree.symbols[s].kind;
      if (kind != BindingKind::kLocal && kind != BindingKind::kCompilerTemporary && kind != BindingKind::kCapture)
        Unknown({t.symbols + s});
    }
    for (const auto& capture : tree.captures) {
      budget_.Step(); const auto child = Symbol(t, capture.symbol);
      const auto* parent = Find(capture.target.owner);
      if (!parent) { Unknown(child); continue; }
      const auto source = Symbol(*parent, capture.target.symbol);
      // A capture aliases mutable storage. Both directions are essential:
      // descendant writes invalidate the enclosing cache as well.
      Link(source, child); Link(child, source);
    }
    for (std::size_t e = 0; e < tree.expressions.size(); ++e) {
      budget_.Step(); const NodeId result{t.expressions + e};
      std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, ThisExpr>) {
          Require(node.owner == tree.owner && !IsArrowCallable(tree.callable), Error::kSuperReceiver);
          Seed(result, {IdentityKind::kReceiver, node.owner});
        } else if constexpr (std::is_same_v<T, SuperCallExpr>) {
          Seed(result, {IdentityKind::kReceiver, tree.owner});
        } else if constexpr (std::is_same_v<T, SymbolExpr>) Link(Symbol(t, node.symbol), result);
        else if constexpr (std::is_same_v<T, AssignmentExpr>) {
          Link(Expression(t, node.value), result);
          if (const auto* symbol = std::get_if<SymbolTarget>(&node.target))
            Link(Expression(t, node.value), Symbol(t, symbol->symbol));
        } else if constexpr (std::is_same_v<T, SequenceExpr>) Link(Expression(t, node.right), result);
        else if constexpr (std::is_same_v<T, ConditionalExpr>) {
          Link(Expression(t, node.consequent), result); Link(Expression(t, node.alternate), result);
        } else if constexpr (std::is_same_v<T, LogicalExpr>) {
          Link(Expression(t, node.left), result); Link(Expression(t, node.right), result);
        } else if constexpr (std::is_same_v<T, UpdateExpr>) {
          Unknown(Symbol(t, node.symbol)); Unknown(result);
        } else {
          // These operations do not establish a receiver identity. This is a
          // value lattice transfer, not an admission/producer-shape whitelist.
          static_assert(std::is_same_v<T, TreeLiteral> || std::is_same_v<T, BigIntExpr> ||
              std::is_same_v<T, RegExpExpr> || std::is_same_v<T, TemplateObjectExpr> ||
              std::is_same_v<T, GlobalNameExpr> || std::is_same_v<T, RealmObjectExpr> ||
              std::is_same_v<T, SymbolConstructorExpr> || std::is_same_v<T, NewTargetExpr> ||
              std::is_same_v<T, MemberExpr> || std::is_same_v<T, DeleteExpr> ||
              std::is_same_v<T, UnaryExpr> || std::is_same_v<T, BinaryExpr> ||
              std::is_same_v<T, AwaitExpr> || std::is_same_v<T, YieldExpr> ||
              std::is_same_v<T, MemberMutationExpr> || std::is_same_v<T, FieldDefinitionExpr> || std::is_same_v<T, PrivateFieldExpr> ||
              std::is_same_v<T, CallExpr> || std::is_same_v<T, ConstructExpr> ||
              std::is_same_v<T, DynamicImportExpr> || std::is_same_v<T, ArrayPatternExpr> || std::is_same_v<T, HostIteratorExpr> || std::is_same_v<T, ExplicitReceiverCallExpr> ||
              std::is_same_v<T, ObjectRestExpr> || std::is_same_v<T, ArgumentSnapshotExpr> ||
              std::is_same_v<T, ArrayExpr> || std::is_same_v<T, ArrayElement> ||
              std::is_same_v<T, ObjectExpr> || std::is_same_v<T, ClassExpr> ||
              std::is_same_v<T, FunctionExpr> || std::is_same_v<T, EmptyArrayExpr> ||
              std::is_same_v<T, EmptyObjectExpr> || std::is_same_v<T, PatternFailureExpr> || std::is_same_v<T, NamedTdzExpr>);
          Unknown(result);
        }
      }, tree.expressions[e].expression);
    }
    const auto unobserved = UnobservedDeclarations(t);
    for (std::size_t i = 0; i < tree.statements.size(); ++i) {
      budget_.Step(); const auto& statement = tree.statements[i];
      std::visit([&](const auto& node) {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, DeclarationStmt>) {
          if (node.initializer) Link(Expression(t, *node.initializer), Symbol(t, node.symbol));
          else if (unobserved.empty() || !unobserved[i]) Unknown(Symbol(t, node.symbol));
        } else if constexpr (std::is_same_v<T, ForInStmt>) Unknown(Symbol(t, node.key));
        else if constexpr (std::is_same_v<T, ForOfStmt>) Unknown(Symbol(t, node.target));
        else if constexpr (std::is_same_v<T, TryStmt>) {
          if (node.handler) Unknown(Symbol(t, node.handler->parameter));
        } else if constexpr (std::is_same_v<T, UnrecoveredStmt>) {
          throw Error::kSuperReceiver;
        } else {
          static_assert(std::is_same_v<T, BlockStmt> || std::is_same_v<T, ExpressionStmt> ||
              std::is_same_v<T, IfStmt> || std::is_same_v<T, ReturnStmt> || std::is_same_v<T, ThrowStmt> ||
              std::is_same_v<T, LoopStmt> || std::is_same_v<T, BreakStmt> || std::is_same_v<T, ContinueStmt> ||
              std::is_same_v<T, SwitchStmt> || std::is_same_v<T, SwitchCaseStmt> || std::is_same_v<T, DebuggerStmt>);
        }
      }, statement.statement);
    }
  }
  TreeCheckBudget budget_;
  std::vector<TreeNodes> trees_;
  std::vector<Node> nodes_;
  std::vector<Edge> edges_;
  std::vector<NodeId> queue_;
  std::vector<Obligation> obligations_;
};
}  // namespace
template <class... Inputs>
std::variant<analysis::SemanticBudget, FamilyError> VerifySuper(
    analysis::SemanticBudget budget, const Inputs&... inputs) {
  try { return Check(budget).Run(inputs...); }
  catch (FamilyError error) { return error; }
  catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit :
        error == TreeStructureError::kResourceLimit ? Error::kResourceLimit : Error::kSuperReceiver;
  }
  catch (const std::bad_alloc&) { return Error::kResourceLimit; }
  catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<analysis::SemanticBudget, FamilyError> VerifyFamilySuper(
    const ConstructedFamily& family, analysis::SemanticBudget budget,
    std::span<const CapturedReceiverIdentity> receivers) {
  return VerifySuper(budget, family, receivers);
}
std::variant<analysis::SemanticBudget, FamilyError> VerifyStandaloneSuper(
    const FunctionTree& tree, const OriginalFlow* original, analysis::SemanticBudget budget) {
  return VerifySuper(budget, tree, original);
}
}  // namespace abcd::source
