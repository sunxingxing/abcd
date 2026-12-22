// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "script_scope.h"

#include <algorithm>
#include <new>

#include "abcd/source/scalar_expression.h"
#include "binding_initializer.h"
#include "function_tree.h"
#include "statement_children.h"
#include "tree_structure.h"
namespace abcd::source {
bool ScriptDeclaration::operator==(const ScriptDeclaration& other) const {
  const auto same =
      value.index() == other.value.index() &&
      std::visit(
          [&](const auto& input) {
            using T = std::decay_t<decltype(input)>;
            const auto* rhs = std::get_if<T>(&other.value);
            if (!rhs) return false;
            if constexpr (std::is_same_v<T, analysis::IntegerLiteral>)
              return input.value == rhs->value;
            else if constexpr (std::is_same_v<T, analysis::Float64Bits>)
              return input.value == rhs->value;
            else
              return input == *rhs;
          },
          value);
  return store == other.store && name == other.name && kind == other.kind &&
         same && normal == other.normal && before_throw == other.before_throw &&
         exceptional == other.exceptional && handler == other.handler;
}

namespace {
using E = ScriptScopeError;
// Entry hoisting is a private instantiation prefix. Function values may only
// be consumed by their one global commit. No observable expression is moved.
ScriptScope Derive(const analysis::ValueProgram& graph,
                   const TreeConstants& constants, abc::EntityOffset record,
                   abc::EntityOffset entry, SourceContract contract) {
  if (!GlobalScripts(contract)) throw E::kContract;
  if (constants.method != entry || constants.value_revision != graph.revision ||
      constants.cfg_revision != graph.cfg_revision)
    throw E::kCorrespondence;
  ScriptScope scope{record, entry, graph.revision, graph.cfg_revision};
  std::size_t count = 0;
  for (const auto& op : graph.ops) {
    count += op.life == analysis::ValueLife::kLive &&
             std::holds_alternative<analysis::ValueGlobalWrite>(op.operation);
  }
  scope.declarations.reserve(count);
  std::vector<std::uint32_t> uses(graph.values.size());
  for (const auto& use : graph.uses) {
    if (use.life == analysis::ValueLife::kLive)
      if (const auto* value = std::get_if<analysis::ValueId>(&use.operand)) {
        if (value->value >= uses.size()) throw E::kCorrespondence;
        ++uses[value->value];
      }
  }
  // Index the original first store per global name. A later initializer of
  // an already hoisted var is an assignment, never a second declaration.
  std::vector<analysis::OpId> stores;
  stores.reserve(count);
  std::vector<std::uint8_t> first(graph.ops.size());
  const auto name_at = [&](analysis::OpId id) -> std::u16string_view {
    if (id.value >= constants.operations.size()) throw E::kCorrespondence;
    const auto* name = std::get_if<NameId>(&constants.operations[id.value]);
    if (!name || name->value >= constants.names.size()) throw E::kDeclaration;
    return constants.names[name->value];
  };
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (graph.ops[i].life == analysis::ValueLife::kLive &&
        std::holds_alternative<analysis::ValueGlobalWrite>(
            graph.ops[i].operation))
      stores.push_back({static_cast<std::uint32_t>(i)});
  }
  std::sort(stores.begin(), stores.end(), [&](auto a, auto b) {
    const auto x = name_at(a), y = name_at(b);
    return x == y ? a < b : x < y;
  });
  for (std::size_t i = 0; i < stores.size(); ++i) {
    if (!i || name_at(stores[i - 1]) != name_at(stores[i]))
      first[stores[i].value] = 1;
  }
  std::vector<std::uint8_t> instantiation(graph.ops.size());
  std::uint16_t private_slots = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    if (op.life != analysis::ValueLife::kLive) {
      instantiation[i] = 1;
      continue;
    }
    const auto* store = std::get_if<analysis::ValueGlobalWrite>(&op.operation);
    if (!store) {
      const auto allocation =
          static_cast<std::uint16_t>(analysis::LanguageEffect::kAllocation);
      const auto effects = static_cast<std::uint16_t>(op.normal) |
                           static_cast<std::uint16_t>(op.before_throw);
      const bool inert =
          effects == 0 &&
          op.exceptional == analysis::ExceptionalCompletion::kImpossible;
      const bool private_allocation =
          (effects & ~allocation) == 0 &&
          (op.exceptional == analysis::ExceptionalCompletion::kImpossible ||
           op.exception_cause == analysis::ExceptionCause::kResourceExhaustion);
      // Entry arguments can be copied into a fresh, still private frame
      // before global instantiation. A store to a captured outer frame or
      // after a pop, publication or control transfer has no such proof.
      const auto* lexical = std::get_if<analysis::ValueLexicalStore>(&op.operation);
      const bool private_store = lexical && op.block.value == 0 &&
          op.normal == (analysis::LanguageEffect::kEnvironmentRead | analysis::LanguageEffect::kLexicalWrite) &&
          op.before_throw == analysis::LanguageEffect::kNone &&
          lexical->address.depth.value == 0 && lexical->address.slot.value < private_slots &&
          op.exceptional == analysis::ExceptionalCompletion::kImpossible;
      if (const auto* push = std::get_if<analysis::ValueEnvironmentPush>(&op.operation))
        private_slots = op.block.value == 0 ? push->slots : 0;
      else if (!private_store && (!inert ||
               std::holds_alternative<analysis::ValueEnvironmentPop>(op.operation)))
        private_slots = 0;
      // An environment cannot escape as a language operand: the original
      // semantic input and native cell activation proof already check that.
      instantiation[i] =
          inert || private_allocation || private_store ||
          std::holds_alternative<analysis::ValueFunctionCreation>(
              op.operation) ||
          std::holds_alternative<analysis::ValueEnvironmentPush>(op.operation);
      continue;
    }
    private_slots = 0;
    if (i >= constants.operations.size() || op.use_count != 1 ||
        op.first_use.value >= graph.uses.size())
      throw E::kDeclaration;
    const auto* name = std::get_if<NameId>(&constants.operations[i]);
    if (!name || name->value >= constants.names.size() ||
        !IsSourceIdentifier(constants.names[name->value]))
      throw E::kDeclaration;
    const auto& input = graph.uses[op.first_use.value].operand;
    GlobalDeclaration kind = GlobalDeclaration::kNone;
    switch (store->operation) {
      case analysis::GlobalOp::kInitMutable:
        kind = GlobalDeclaration::kLet;
        break;
      case analysis::GlobalOp::kInitConst:
        kind = GlobalDeclaration::kConst;
        break;
      case analysis::GlobalOp::kWriteVar:
        if (first[i]) {
          if (const auto* special = std::get_if<analysis::SpecialValue>(&input);
              special && *special == analysis::SpecialValue::kUndefined)
            kind = GlobalDeclaration::kVar;
          else if (const auto* value = std::get_if<analysis::ValueId>(&input)) {
            if (value->value >= graph.values.size()) throw E::kDeclaration;
            if (const auto* result = std::get_if<analysis::OpResult>(
                    &graph.values[value->value].origin);
                result && result->op.value < graph.ops.size() &&
                std::holds_alternative<analysis::ValueFunctionCreation>(
                    graph.ops[result->op.value].operation)) {
              if (uses[value->value] != 1) throw E::kEscape;
              kind = GlobalDeclaration::kFunction;
            }
          }
        }
        break;
      case analysis::GlobalOp::kWriteName:
        break;
      case analysis::GlobalOp::kReadName:
      case analysis::GlobalOp::kReadVar:
        throw E::kDeclaration;
    }
    instantiation[i] =
        kind == GlobalDeclaration::kVar || kind == GlobalDeclaration::kFunction;
    std::optional<analysis::ValueHandler> handler;
    const auto exit = std::lower_bound(
        graph.exceptional_exits.begin(), graph.exceptional_exits.end(),
        analysis::OpId{static_cast<std::uint32_t>(i)},
        [&](const auto& item, analysis::OpId id) {
          return item.op < id;
        });
    if (exit != graph.exceptional_exits.end() && exit->op.value == i)
      handler = exit->handler;
    scope.declarations.push_back({{static_cast<std::uint32_t>(i)},
                                  *name,
                                  kind,
                                  input,
                                  op.normal,
                                  op.before_throw,
                                  op.exceptional,
                                  handler});
  }
  // One shared may-observation dataflow. No physical block/PC order is a
  // hoisting proof. Each block has only unreachable / clean / observed states,
  // so it is scanned at most twice; every original normal edge participates.
  std::vector<std::uint8_t> state(graph.blocks.size());
  std::vector<std::uint8_t> observed(graph.ops.size());
  std::vector<analysis::WorkBlockId> queue;
  queue.reserve(graph.blocks.size() * 2);
  if (graph.blocks.empty()) throw E::kEntry;
  state[0] = 1;
  queue.push_back({0});
  for (std::size_t cursor = 0; cursor < queue.size(); ++cursor) {
    const auto id = queue[cursor];
    const auto& block = graph.blocks[id.value];
    bool seen = state[id.value] == 2;
    if (block.first_op.value > graph.ops.size() ||
        block.op_count > graph.ops.size() - block.first_op.value ||
        block.first_edge.value > graph.edges.size() ||
        block.edge_count > graph.edges.size() - block.first_edge.value)
      throw E::kCorrespondence;
    for (std::size_t i = block.first_op.value;
         i < block.first_op.value + block.op_count; ++i) {
      observed[i] |= seen;
      seen |= !instantiation[i];
    }
    for (std::size_t i = block.first_edge.value;
         i < block.first_edge.value + block.edge_count; ++i) {
      const auto target = graph.edges[i].target;
      if (target.value >= state.size()) throw E::kCorrespondence;
      const std::uint8_t next = seen ? 2 : 1;
      if (state[target.value] < next) {
        state[target.value] = next;
        queue.push_back(target);
      }
    }
  }
  for (const auto& declaration : scope.declarations) {
    if ((declaration.kind == GlobalDeclaration::kVar ||
         declaration.kind == GlobalDeclaration::kFunction) &&
        observed[declaration.store.value])
      throw E::kOrder;
  }
  // Global lexical declarations are owned by script scope and execute once.
  // A repeated declaration or a declaration under control is a different
  // scope/activation obligation, never silently hoisted to this record.
  std::vector<std::size_t> order;
  order.reserve(scope.declarations.size());
  for (std::size_t i = 0; i < scope.declarations.size(); ++i) {
    const auto& declaration = scope.declarations[i];
    order.push_back(i);
  }
  std::sort(order.begin(), order.end(), [&](auto a, auto b) {
    const auto left =
                   std::u16string_view{
                       constants.names[scope.declarations[a].name.value]},
               right = std::u16string_view{
                   constants.names[scope.declarations[b].name.value]};
    return left == right
               ? scope.declarations[a].store < scope.declarations[b].store
               : left < right;
  });
  std::optional<std::u16string_view> previous_name;
  bool declared = false, variable = false;
  for (const auto index : order) {
    const auto& declaration = scope.declarations[index];
    const auto name =
        std::u16string_view{constants.names[declaration.name.value]};
    if (!previous_name || *previous_name != name) {
      previous_name = name;
      declared = false;
      variable = false;
    }
    if (declaration.kind != GlobalDeclaration::kNone) {
      if (declared) throw E::kDeclaration;
      declared = true;
      variable = declaration.kind == GlobalDeclaration::kVar ||
                 declaration.kind == GlobalDeclaration::kFunction;
    }
    if (std::get<analysis::ValueGlobalWrite>(
            graph.ops[declaration.store.value].operation)
                .operation == analysis::GlobalOp::kWriteVar &&
        !variable)
      throw E::kDeclaration;
  }
  return scope;
}
}  // namespace
std::variant<ScriptScope, ScriptScopeError> BuildScriptScope(
    const analysis::ValueProgram& graph, const TreeConstants& constants,
    abc::EntityOffset record, abc::EntityOffset entry, SourceContract contract) {
  try {
    return Derive(graph, constants, record, entry, contract);
  } catch (E e) {
    return e;
  } catch (const std::bad_alloc&) {
    return E::kResourceLimit;
  }
}
std::variant<std::uint64_t, ScriptScopeError> VerifyScriptScope(
    const analysis::ValueProgram& graph, const TreeConstants& constants,
    const ScriptScope& scope, abc::EntityOffset expected_record,
    SourceContract contract) {
  try {
    if (scope.record != expected_record) return E::kOwner;
    auto fresh = Derive(graph, constants, expected_record, constants.method,
                        contract);
    if (fresh.record != scope.record || fresh.entry != scope.entry ||
        fresh.revision != scope.revision ||
        fresh.cfg_revision != scope.cfg_revision ||
        fresh.declarations != scope.declarations)
      return E::kCorrespondence;
    return std::uint64_t{};
  } catch (E e) {
    return e;
  } catch (const std::bad_alloc&) {
    return E::kResourceLimit;
  }
}
std::variant<std::shared_ptr<const ScriptScopeProof>, ScriptScopeError>
ScriptScopeProof::Verify(const analysis::ValueProgram& graph,
                         const TreeConstants& constants,
                         const ScriptScope& scope, ConstructedFunction& constructed,
                         std::span<const abc::MethodInfo> methods) {
  auto& tree = constructed.tree;
  const auto* flow = constructed.flow ? &*constructed.flow : nullptr;
  const auto* original = flow ? flow->original.get() : nullptr;
  // The unchanged tree and flow have just gone through operand and placement
  // checks together. Rebuilding that proof can lose the destination premises.
  if (!original || original->identity != tree.identity || original->method != tree.method ||
      original->value_revision != graph.revision || original->cfg_revision != graph.cfg_revision ||
      flow->expressions.size() != graph.ops.size())
    return E::kCorrespondence;
  const auto checked = VerifyScriptScope(
      graph, constants, scope, tree.script_record.value_or(abc::EntityOffset{}),
      tree.identity.contract);
  if (const auto* error = std::get_if<E>(&checked)) return *error;
  try {
    std::shared_ptr<ScriptScopeProof> proof(new ScriptScopeProof);
    proof->identity_ = tree.identity;
    proof->revision_ = graph.revision;
    proof->cfg_revision_ = graph.cfg_revision;
    proof->record_ = scope.record;
    proof->entry_ = scope.entry;
    proof->declarations_ = scope.declarations;
    proof->owners_.reserve(methods.size());
    for (const auto& method : methods) {
      if (method.owner_offset != scope.record) return E::kOwner;
      proof->owners_.push_back(method.offset);
    }
    std::sort(proof->owners_.begin(), proof->owners_.end(),
              [&](auto a, auto b) {
                return a < b;
              });
    if (!std::binary_search(proof->owners_.begin(), proof->owners_.end(),
                            scope.entry))
      return E::kEntry;
    proof->variables_.reserve(scope.declarations.size());
    for (const auto& declaration : scope.declarations) {
      if (declaration.kind != GlobalDeclaration::kVar &&
          declaration.kind != GlobalDeclaration::kFunction)
        continue;
      const auto& name = constants.names[declaration.name.value];
      proof->variables_.push_back(name);
    }
    std::sort(proof->variables_.begin(), proof->variables_.end(),
              [&](const auto& a, const auto& b) {
                return a < b;
              });
    if (tree.method != scope.entry || tree.value_revision != scope.revision ||
        tree.cfg_revision != scope.cfg_revision || !tree.script_record ||
        *tree.script_record != scope.record)
      return E::kOwner;
    // A script is not a function wrapper. Its original global declarations
    // are explicit global references. Only locals and compiler temporaries
    // are candidates for the printer's checks on private block placement.
    for (const auto& symbol : tree.symbols) {
      if (symbol.scope == tree.parameter_scope ||
          (symbol.scope == tree.body_scope && symbol.kind != BindingKind::kCompilerTemporary &&
           symbol.kind != BindingKind::kLocal))
        return E::kPrivateScope;
    }
    std::vector<std::uint32_t> statements(tree.expressions.size());
    const auto* body =
        std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
    if (!body) return E::kEntry;
    for (std::uint32_t i = 0; i < body->child_count; ++i) {
      if (const auto* statement = std::get_if<ExpressionStmt>(
              &tree.statements[tree.children[body->first_child + i].value]
                   .statement))
        ++statements[statement->expression.value];
    }
    for (const auto& declaration : scope.declarations) {
      const auto expression = flow->expressions[declaration.store.value];
      if (!expression || *expression >= ExprId{static_cast<std::uint32_t>(
                                            tree.expressions.size())})
        return E::kCorrespondence;
      auto* global = std::get_if<GlobalNameExpr>(
          &tree.expressions[expression->value].expression);
      if (!global || global->name != declaration.name || !global->value)
        return E::kCorrespondence;
      if (declaration.kind != GlobalDeclaration::kNone &&
          statements[expression->value] != 1)
        return E::kOrder;
      global->declaration = declaration.kind;
    }
    // V9 GlobalScripts explicitly accepts entry [[Set]] through a host
    // accessor (user extension 2026-10-22). All ownership/order checks above
    // remain necessary; the premise changes no declaration certificate fact.
    return std::shared_ptr<const ScriptScopeProof>(std::move(proof));
  } catch (E e) {
    return e;
  } catch (const std::bad_alloc&) {
    return E::kResourceLimit;
  }
}
ScriptPrivateBlocks PlanScriptPrivateBlocks(const FunctionTree& tree,
    const BindingInitializers& bindings) {
  using Error = TreeStructureError;
  const auto local = [&](SymbolId symbol) {
    return tree.symbols[symbol.value].scope == tree.body_scope;
  };
  std::size_t local_count = 0;
  for (const auto& symbol : tree.symbols) {
    if (symbol.scope != tree.body_scope) continue;
    RequireTree(symbol.kind == BindingKind::kCompilerTemporary || symbol.kind == BindingKind::kLocal,
                Error::kScope);
    ++local_count;
  }
  ScriptPrivateBlocks result;
  if (!local_count) return result;
  const auto& root = std::get<BlockStmt>(tree.statements[tree.body.value].statement);
  const auto children = std::span(tree.children).subspan(root.first_child, root.child_count);
  RequireTree(!root.label && bindings.scope_uses.size() == tree.symbols.size(), Error::kScope);
  {
    enum class PositionKind : std::uint8_t { kStatement, kInitializer, kDeclaration };
    struct Position { std::uint32_t begin; PositionKind kind; };
    struct End { std::uint32_t index; bool initializer; };
    std::vector<std::optional<std::uint32_t>> owner;
    std::vector<Position> segments;
    std::vector<std::optional<StmtId>> declarations;
    std::vector<StmtId> pending;
    std::vector<End> ends;
    owner.resize(tree.statements.size());
    segments.resize(children.size());
    declarations.resize(tree.symbols.size());
    pending.resize(tree.statements.size());
    ends.resize(children.size());
    std::uint32_t segment = 0;
    for (std::uint32_t i = 0; i < children.size(); ++i) {
      const auto id = children[i];
      const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[id.value].statement);
      const auto* global = statement ? std::get_if<GlobalNameExpr>(&tree.expressions[statement->expression.value].expression) : nullptr;
      auto kind = PositionKind::kStatement;
      if (global && global->declaration != GlobalDeclaration::kNone) {
        const bool lexical = global->declaration == GlobalDeclaration::kLet ||
            global->declaration == GlobalDeclaration::kConst;
        const bool unchanged = !bindings.omitted[id.value] && !bindings.statement_values[id.value] &&
            !bindings.declaration_values[id.value] && !bindings.declaration_completions[id.value];
        kind = lexical && global->value && unchanged ? PositionKind::kInitializer : PositionKind::kDeclaration;
      }
      segments[i] = {segment, kind};
      if (kind != PositionKind::kStatement) segment = i + 1;
      std::size_t count = 1;
      pending[0] = id;
      while (count) {
        const auto node = pending[--count];
        RequireTree(!owner[node.value], Error::kOwnership);
        owner[node.value] = i;
        StatementChildren(tree, node, [&](StmtId child) {
          RequireTree(count < pending.size(), Error::kOwnership);
          pending[count++] = child;
        });
        if (bindings.omitted[node.value] || bindings.statement_values[node.value] ||
            bindings.declaration_values[node.value]) continue;
        std::optional<SymbolId> binding;
        if (const auto& completion = bindings.declaration_completions[node.value]) {
          if (completion->kind == DeclarationCompletionKind::kInitialize) binding = completion->binding;
        } else if (const auto& initialization = bindings.statements[node.value]) binding = initialization->symbol;
        else if (const auto* declaration = std::get_if<DeclarationStmt>(&tree.statements[node.value].statement))
          binding = bindings.Storage(declaration->symbol);
        if (binding && local(*binding)) {
          RequireTree(!declarations[binding->value], Error::kScope);
          declarations[binding->value] = node;
        }
      }
    }
    const auto place = [&](StmtId statement, ScriptPrivateBlocks::Placement where) {
      if (result.placements.empty()) result.placements.resize(tree.statements.size());
      RequireTree(result.At(statement) == ScriptPrivateBlocks::Placement::kOriginal, Error::kScope);
      result.placements[statement.value] = where;
    };
    std::size_t moves = 0, groups = 0;
    bool has_initializer = false;
    for (std::uint32_t i = 0; i < tree.symbols.size(); ++i) {
      if (!local({i})) continue;
      const auto& use = bindings.scope_uses[i];
      const auto declaration = declarations[i];
      RequireTree(!use.unlocated && use.first.has_value() == use.last.has_value(), Error::kScope);
      if (!declaration) {
        RequireTree(!use.first, Error::kScope);
        continue;
      }
      const bool temporary = tree.symbols[i].kind == BindingKind::kCompilerTemporary;
      RequireTree(!temporary || use.private_temporary, Error::kScope);
      const auto at = *owner[declaration->value];
      const auto first = use.first ? owner[use.first->value] : std::optional{at};
      const auto last = use.last ? owner[use.last->value] : std::optional{at};
      RequireTree(first && last, Error::kScope);
      const auto begin = segments[*first], end = segments[*last];
      RequireTree(begin.kind != PositionKind::kDeclaration && end.kind != PositionKind::kDeclaration &&
          begin.begin == end.begin, Error::kScope);
      const auto group = begin.begin;
      const bool stays = segments[at].begin == group && segments[at].kind == PositionKind::kStatement;
      if (!stays) {
        // Only an empty, unobserved declaration can move. This mirrors the
        // class-element printer's relocation of a proven private declaration.
        RequireTree(temporary && use.declaration == declaration && at < group && children[at] == *declaration,
                    Error::kScope);
        if (result.declarations.empty()) {
          result.declarations.resize(local_count);
        }
        result.declarations[moves++] = {group, *declaration};
        place(*declaration, ScriptPrivateBlocks::Placement::kRelocated);
      }
      groups += ends[group].index == 0;
      ends[group].index = std::max(ends[group].index, std::max(*last, stays ? at : *first) + 1);
      ends[group].initializer |= end.kind == PositionKind::kInitializer;
      has_initializer |= ends[group].initializer;
    }
    if (has_initializer) {
      // A break/continue within an initializer must still target its same
      // original statement. Borrow the ownership census already built above.
      for (std::size_t i = 0; i < tree.statements.size(); ++i) {
        if (!owner[i]) continue;
        const auto position = segments[*owner[i]];
        if (!ends[position.begin].initializer) continue;
        const auto& statement = tree.statements[i].statement;
        const auto* broken = std::get_if<BreakStmt>(&statement);
        const auto* continued = std::get_if<ContinueStmt>(&statement);
        if (!broken && !continued) continue;
        const auto target = broken ? broken->target : continued->target;
        RequireTree(owner[target.value] && segments[*owner[target.value]].begin == position.begin,
                    Error::kScope);
      }
    }
    result.declarations.resize(moves);
    std::sort(result.declarations.begin(), result.declarations.end(), [&](const auto& a, const auto& b) {
      return a.block != b.block ? a.block < b.block : owner[a.statement.value] < owner[b.statement.value];
    });
    result.blocks.resize(groups);
    std::size_t next = 0;
    for (std::uint32_t i = 0; i < ends.size(); ++i) {
      const auto end = ends[i];
      if (!end.index) continue;
      std::optional<ExprId> initializer;
      if (end.initializer) {
        const auto statement = children[end.index - 1];
        initializer = std::get<ExpressionStmt>(tree.statements[statement.value].statement).expression;
        place(statement, ScriptPrivateBlocks::Placement::kInitializer);
      }
      result.blocks[next++] = {i, end.index, initializer};
    }
  }
  return result;
}

bool ScriptScopeProof::Owns(const FunctionTree& tree) const {
  return tree.identity == identity_ && tree.script_record == record_ &&
         std::binary_search(owners_.begin(), owners_.end(), tree.method);
}
bool ScriptScopeProof::HasVar(std::u16string_view name) const {
  const auto found =
      std::lower_bound(variables_.begin(), variables_.end(), name);
  return found != variables_.end() && *found == name;
}
std::size_t ScriptScopeProof::AllocatedBytes() const {
  // libc++'s shared owner holds a vptr, pointer and two reference counters.
  auto bytes = sizeof(*this) + sizeof(std::shared_ptr<const ScriptScopeProof>) +
               2 * sizeof(std::size_t) +
               owners_.capacity() * sizeof(abc::EntityOffset) +
               declarations_.capacity() * sizeof(ScriptDeclaration) +
               variables_.capacity() * sizeof(std::u16string);
  for (const auto& name : variables_)
    bytes += (name.capacity() + 1) * sizeof(char16_t);
  return bytes;
}
}  // namespace abcd::source
