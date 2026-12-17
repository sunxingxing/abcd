// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_names_checks.h"
#include "../../../src/source/binding_storage.h"
#include "../../../src/source/class_names.h"
#include "../../../src/source/source_variables.h"
#include "../../../src/source/loop_syntax.h"
#include "../../../src/source/nullish_syntax.h"
#include <iostream>
#include <nlohmann/json.hpp>
#include <source_location>
#include <sstream>
namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool ok, std::source_location at = std::source_location::current()) {
  if (!ok) { std::cerr << "class name check " << at.line() << '\n'; std::abort(); }
}
// These are lexical-analysis fixtures, never source-publication evidence. Class
// constructor/accessor families come from the real decoded ABC fixture. Extra
// scope trees isolate captures/heritage and dense nesting without fake receipts.
constexpr std::uint32_t kScopeOwnerBase = 1u << 24;
FunctionTree Scope(std::uint32_t owner = kScopeOwnerBase) {
  FunctionTree tree{}; tree.owner = {owner}; tree.names = {u"C"};
  tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
  tree.parameter_scope = {0}; tree.body_scope = {1};
  return tree;
}
ClassNames Names(const FunctionTree& tree) {
  auto result = PlanClassNames(tree, nullptr);
  Check(std::holds_alternative<ClassNames>(result)); return std::get<ClassNames>(std::move(result));
}
void Local(FunctionTree& tree, BindingKind kind = BindingKind::kLocal) {
  auto scope = tree.body_scope;
  if (kind == BindingKind::kCapture) {
    scope = ScopeId{static_cast<std::uint32_t>(tree.scopes.size())};
    tree.capture_scope = scope;
    tree.scopes.push_back({ScopeKind::kCaptures, {}});
    tree.scopes[tree.parameter_scope.value].parent = scope;
  }
  tree.symbols.push_back({scope, {0}, kind, DeclarationKind::kLet, NameEvidence::kSynthesized, {}});
}
void Static(ClassTree& tree, FunctionTree body, const std::function<FunctionContext()>& context) {
  tree.initializer_site.emplace();
  tree.initializer.emplace(*tree.initializer_site, context(), std::move(body), abc::EntityOffset{});
}
}
void CheckClassNames(const std::function<std::shared_ptr<abcd::source::ClassTree>()>& create,
    const std::function<abcd::source::FunctionContext()>& context) {
  using namespace abcd; using namespace abcd::source;
  {
    ClassTree layout;
    Check(!layout.initializer && !layout.instance_fields);
    Static(layout, Scope(), context);
    layout.instance_fields.emplace(ClassInstanceInitializer{}, context(), Scope(),
        abc::EntityOffset{}, TreeFlow{}, std::nullopt);
    const auto* first = &*layout.initializer;
    const auto* second = &*layout.instance_fields;
    const ClassTree moved = std::move(layout);
    Check(!layout.initializer && !layout.instance_fields);
    Check(moved.initializer && &*moved.initializer == first);
    Check(moved.instance_fields && &*moved.instance_fields == second);
  }
  auto definition = create(); definition->name = u"C";
  // An incomplete closure cannot certify a read-only class alias.
  for (bool partial : {false, true}) for (bool write : {false, true}) {
    auto outer = Scope(), inner = Scope(kScopeOwnerBase + 1);
    for (auto* scope : {&outer, &inner}) {
      scope->names = {u"saved"};
      scope->origins = {OriginalSite{{0}, {0}}};
      scope->callable = CallableKind::kFunction;
      scope->strictness = Strictness::kStrict;
      scope->body = {0};
    }
    Local(outer);
    Local(inner, BindingKind::kCapture);
    outer.closure_captures = {{0}};
    outer.expressions = {{ClassExpr{definition, {}}, {0}}, {FunctionExpr{inner.owner, {0, 1}}, {0}}};
    outer.statements = {{BlockStmt{{1}, 0, 2}, {0}}, {DeclarationStmt{{0}, ExprId{0}}, {0}},
                        {ReturnStmt{ExprId{1}}, {0}}};
    outer.children = {{1}, {2}};
    inner.captures = {{{0}, {outer.owner, {0}}}};
    inner.expressions = {{SymbolExpr{{0}}, {0}}};
    if (write) inner.expressions = {{AssignmentExpr{SymbolTarget{{0}}, {1}}, {0}},
                                    {TreeLiteral{IntegerLiteral{1}}, {0}}};
    inner.statements = {{BlockStmt{{1}, 0, 1}, {0}}, {ReturnStmt{ExprId{0}}, {0}}};
    inner.children = {{1}};
    if (partial) inner.recovery_issues.push_back({RecoveryReason::kUnsupportedControl,
                                                 abc::CodeOffset{0}, abc::CodeOffset{1}});
    ConstructedFamily closures;
    closures.root = {1};
    closures.members = {{inner, {}, {}}, {outer, {}, {}}};
    auto planned = PlanPrintedClassNames(closures, nullptr);
    Check(std::holds_alternative<ClassNames>(planned));
    const auto& name = closures.members.back().tree.names.front();
    Check((std::get<ClassNames>(planned).BindingName(name) != name) == (!partial && !write));
  }
  auto root = Scope(); root.expressions = {{ClassExpr{definition, {}}, {}}};
  Check(Names(root).Lookup(*definition).named);
  // Heritage's reference is a child even when its arena entry precedes class.
  for (const bool reverse : {false, true}) {
    root.expressions = reverse ? std::vector<ExprNode>{{GlobalNameExpr{{0}}, {}}, {ClassExpr{definition, ExprId{0}}, {}}} :
        std::vector<ExprNode>{{ClassExpr{definition, ExprId{1}}, {}}, {GlobalNameExpr{{0}}, {}}};
    Check(!Names(root).Lookup(*definition).named);
    Local(root);
    root.expressions[reverse ? 0 : 1].expression = SymbolExpr{{0}};
    Check(!Names(root).Lookup(*definition).named); root.symbols.clear();
  }
  root.expressions = {{ClassExpr{definition, {}}, {}}, {GlobalNameExpr{{0}}, {}}};
  Check(Names(root).Lookup(*definition).named); // Outside class scope.
  auto body = Scope(kScopeOwnerBase + 1); Local(body);
  body.expressions = {{SymbolExpr{{0}}, {}}}; Static(*definition, body, context);
  Check(Names(root).Lookup(*definition).named); // Inner local shields name.
  body.modules = {{{0}, {{0}, {0}}, ModuleAccess::kMutable, true}};
  Static(*definition, body, context);
  Check(!Names(root).Lookup(*definition).named); // Module alias is external.
  body.modules.clear(); body.symbols.clear(); Local(body, BindingKind::kCapture);
  Local(root); body.captures = {{{0}, {root.owner, {0}}}};
  for (const bool write : {false, true}) {
    body.expressions = write ? std::vector<ExprNode>{{AssignmentExpr{SymbolTarget{{0}}, {1}}, {}},
        {TreeLiteral{IntegerLiteral{1}}, {}}} : std::vector<ExprNode>{{SymbolExpr{{0}}, {}}};
    Static(*definition, body, context); Check(!Names(root).Lookup(*definition).named);
  }
  body.captures.front().symbol.value = static_cast<std::uint32_t>(body.symbols.size());
  Static(*definition, body, context);
  Check(std::get<TreeStructureError>(PlanClassNames(root, nullptr)) == TreeStructureError::kRange);
  // Capture aliases through a closure in heritage must resolve to root storage.
  definition->initializer.reset(); definition->initializer_site.reset();
  auto child = Scope(kScopeOwnerBase + 2); Local(child, BindingKind::kCapture);
  child.captures = {{{0}, {root.owner, {0}}}}; child.expressions = {{SymbolExpr{{0}}, {}}};
  root.expressions = {{ClassExpr{definition, ExprId{1}}, {}}, {FunctionExpr{child.owner, {0, 1}}, {}}};
  root.closure_captures = {{0}};
  ConstructedFamily family; family.root = {1};
  family.members = {{child, {}, {}}, {root, {}, {}}};
  auto result = PlanClassNames(family, nullptr);
  Check(std::holds_alternative<ClassNames>(result) && !std::get<ClassNames>(result).Lookup(*definition).named);
  auto& parameter_tree = family.members[0].tree;
  parameter_tree.captures.clear();
  parameter_tree.symbols[0] = {parameter_tree.parameter_scope, {0}, BindingKind::kParameter,
                               DeclarationKind::kParameter, NameEvidence::kSynthesized, {}};
  result = PlanClassNames(family, nullptr);
  Check(std::holds_alternative<ClassNames>(result) && std::get<ClassNames>(result).Lookup(*definition).named);
  // A saved outer constructor can move into heritage. Class-self naming must
  // follow that actual occurrence, otherwise `class C extends C` adds a TDZ.
  for (const unsigned copies : {0U, 1U, 200U, 201U, 400U, 800U})
    for (const bool reverse : {false, true}) for (const bool parameter : {false, true})
      for (const bool conflict : {false, true}) {
    auto projected = Scope(kScopeOwnerBase + 3);
    projected.callable = CallableKind::kFunction;
    projected.strictness = Strictness::kStrict;
    projected.names = {u"saved", conflict ? u"C" : u"Other"};
    projected.symbols = {{{1}, {0}, BindingKind::kCompilerTemporary,
        DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kMultipleUses}};
    if (parameter) {
      projected.symbols.push_back({{0}, {1}, BindingKind::kParameter,
          DeclarationKind::kParameter, NameEvidence::kMetadata, {}});
      projected.parameters = {{{1}, {}, false}};
    }
    projected.origins = {OriginalSite{{0}, {0}}}; projected.body = {0};
    const auto expression = [&](TreeExpression value) {
      ExprId id{static_cast<std::uint32_t>(projected.expressions.size())};
      projected.expressions.push_back({std::move(value), {0}}); return id;
    };
    const auto statement = [&](TreeStatement value) {
      StmtId id{static_cast<std::uint32_t>(projected.statements.size())};
      projected.statements.push_back({std::move(value), {0}}); return id;
    };
    statement(BlockStmt{{1}, 0, 0});
    std::vector<StmtId> body{statement(DeclarationStmt{{0}, {}})};
    const auto source = parameter ? expression(SymbolExpr{{1}}) : expression(GlobalNameExpr{{1}});
    body.push_back(statement(ExpressionStmt{expression(AssignmentExpr{SymbolTarget{{0}}, source})}));
    SymbolId saved{0};
    for (unsigned i = 0; i < copies; ++i) {
      SymbolId next{static_cast<std::uint32_t>(projected.symbols.size())};
      NameId name{static_cast<std::uint32_t>(projected.names.size())};
      const auto text = "copy" + std::to_string(i); projected.names.emplace_back(text.begin(), text.end());
      projected.symbols.push_back({{1}, name, BindingKind::kCompilerTemporary,
          DeclarationKind::kLet, NameEvidence::kSynthesized, TemporaryReason::kMultipleUses});
      body.push_back(statement(DeclarationStmt{next, {}}));
      body.push_back(statement(ExpressionStmt{expression(AssignmentExpr{SymbolTarget{next}, expression(SymbolExpr{saved})})}));
      saved = next;
    }
    const auto read = expression(SymbolExpr{saved});
    body.push_back(statement(ReturnStmt{expression(ClassExpr{definition, read})}));
    projected.children = body;
    std::get<BlockStmt>(projected.statements[0].statement).child_count = body.size();
    if (reverse) {
      const auto remap = [&](StmtId id) {return StmtId{static_cast<std::uint32_t>(projected.statements.size() - 1 - id.value)};};
      for (auto& child : projected.children) child = remap(child);
      projected.body = remap(projected.body); std::reverse(projected.statements.begin(), projected.statements.end());
    }
    const auto prepared = std::get<SourceVariables>(PrepareSourceVariables(projected));
    // The fixture uses loops/readable planning but no array or object-rest
    // surface. Only owned projection arrays may remain charged after return.
    const auto bytes = []<class T>(const std::vector<T>& values) {
      return values.capacity() * sizeof(T);
    };
    const auto& loops = prepared.loops;
    const auto& readable = prepared.readable;
    const auto syntax_storage = prepared.nullish.Storage() + prepared.braces.retained_bytes +
        bytes(prepared.readable_equalities) + bytes(loops.meanings) + bytes(loops.conditions) +
        bytes(loops.transitions) + bytes(loops.tail_starts) + bytes(loops.initializer_roots) +
        bytes(loops.initializers) + bytes(loops.initializer_owners) + bytes(readable.guards) +
        bytes(readable.branches) + bytes(readable.plain_breaks) + bytes(readable.omit_labels) +
        bytes(readable.omit_snapshots) + bytes(readable.omit_continues) + bytes(readable.switch_values);
    const auto& bindings = prepared.bindings;
    Check(parameter ? bindings.aliases[saved.value] == SymbolId{1} : bindings.replacements[read.value] == source);
    Check(Names(projected).Lookup(*definition).named);
    auto actual = PlanPrintedClassNames(projected, nullptr);
    Check(std::holds_alternative<ClassNames>(actual));
    const auto& names = std::get<ClassNames>(actual);
    Check(names.Lookup(*definition).named == !conflict);
    auto shared=std::get<ClassNames>(PlanPrintedClassNames(projected,nullptr,
        std::span<const SourceVariables>(&prepared,1)));
    Check(shared.Lookup(*definition).named==!conflict);
    // Shared preparation must actually avoid recomputation, not just reproduce
    // the same source through another planner invocation.
    // Descendant preparation survives publication and a move. Identity-scoped
    // reuse must reject another tree object even when all its fields are equal.
    if(copies==0&&!reverse&&!parameter) {
      Check(!shared.Lookup(projected).plan); // Caller still owns this plan.
      Check(shared.prepared.capacity() < names.prepared.capacity());
      const auto& child=definition->constructor->Family().members.front().tree;
      const auto found=shared.Lookup(child);Check(found.plan&&found.plan->tree==&child);
      auto retained=std::move(shared);
      Check(retained.Lookup(child).plan==found.plan);
      const auto copy=child;Check(!retained.Lookup(copy).plan);
      Check(Names(projected).prepared.empty()); // Canonical analysis has no source plan.
    }
    if(copies==0&&!reverse&&!parameter) {
      const auto exact=PrepareSourceVariables(projected);
      Check(std::holds_alternative<SourceVariables>(exact));
    }
  }
  // Missing body cannot justify any added self scope.
  auto constructor = std::move(definition->constructor); definition->constructor.reset();
  root.expressions = {{ClassExpr{definition, {}}, {}}};
  Check(!Names(root).Lookup(*definition).named); definition->constructor = std::move(constructor);
  for (const auto name : {u"invalid name", u"eval", u"arguments", u"await", u"yield", u"\u540d\u79f0"}) {
    definition->name = name; Check(!Names(root).Lookup(*definition).named);
  }
  definition->name = u"C";
  // A native class declaration has writable outer storage. The same checked
  // class body in a const destination must retain the const initializer form.
  for (const auto kind : {DeclarationKind::kLet, DeclarationKind::kConst}) for (bool sequence : {false,true}) {
    auto syntax = Scope(); syntax.identity = definition->identity; syntax.method = definition->creation.creator;
    syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict; syntax.body = {0};
    Local(syntax); syntax.symbols[0].declaration = kind;
    syntax.origins.emplace_back(OriginalSite{{0},{0}});
    syntax.expressions = {{ClassExpr{definition,{}},{0}}, {SymbolExpr{{0}},{0}}};
    syntax.statements = {{BlockStmt{{1},0,2},{0}}, {DeclarationStmt{{0},ExprId{0}},{0}}, {ReturnStmt{ExprId{1}},{0}}};
    if(sequence) {
      syntax.expressions.push_back({TreeLiteral{IntegerLiteral{0}},{0}});
      syntax.expressions.push_back({SequenceExpr{ExprId{2},ExprId{0}},{0}});
      std::get<DeclarationStmt>(syntax.statements[1].statement).initializer=ExprId{3};
    }
    syntax.children = {{1},{2}};
    std::ostringstream output;
    const auto printed = PrintFunctionTree(syntax,output);
    Check(std::holds_alternative<PrintedFunction>(printed));
    Check(output.str().find(sequence ? kind == DeclarationKind::kLet ? "let C = (0, " : "const C = (0, " :
      kind == DeclarationKind::kLet ? "class C {" : "const C = class {") != std::string::npos);
    const auto& ranges = std::get<PrintedFunction>(printed);
    const auto statement = ranges.statements[1], expression = ranges.expressions[0];
    Check(statement.begin <= expression.begin && expression.begin < expression.end && expression.end <= statement.end);
  }
  for (const auto name : {u"C", u"other name"}) {
    definition->name = name;
    auto syntax = Scope(); syntax.identity = definition->identity; syntax.method = definition->creation.creator;
    syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict; syntax.body = {0};
    syntax.names = {u"saved"};
    syntax.symbols = {{{1},{0},BindingKind::kCompilerTemporary,DeclarationKind::kLet,
        NameEvidence::kSynthesized,TemporaryReason::kMultipleUses}};
    syntax.origins = {OriginalSite{{0},{0}}};
    syntax.expressions = {{ClassExpr{definition,{}},{0}},
        {AssignmentExpr{SymbolTarget{{0}},{0}},{0}}, {SymbolExpr{{0}},{0}}};
    syntax.statements = {{BlockStmt{{1},0,3},{0}}, {DeclarationStmt{{0},{}},{0}},
        {ExpressionStmt{{1}},{0}}, {ReturnStmt{ExprId{2}},{0}}};
    syntax.children = {{1},{2},{3}};
    std::ostringstream output;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(syntax,output)));
    Check(output.str().find("saved") == std::string::npos);
    const std::u16string_view wanted{name};
    std::cout << nlohmann::json{{"snapshot_class",true},{"name",std::string(wanted.begin(),wanted.end())},
        {"source",output.str()}} << '\n';
  }
  definition->name = u"C";
  const auto measured = Names(root);
  // Public class print reports planner scratch/work as well as body emission.
  std::ostringstream output;
  const auto planned = std::get<ClassNames>(PlanClassNames(*definition, nullptr));
  const auto printed = PrintClassTree(*definition, output);
  Check(std::holds_alternative<PrintedClassTree>(printed));
  Check(!output.str().empty());
  for (const std::size_t count : {200, 201, 400, 800}) {
    std::vector<std::shared_ptr<ClassTree>> classes;
    for (std::size_t i = 0; i < count; ++i) { auto next = create(); next->name = u"C"; classes.push_back(std::move(next)); }
    for (std::size_t i = 0; i < count; ++i) {
      auto scope = Scope(kScopeOwnerBase + static_cast<std::uint32_t>(i + 1));
      scope.expressions = {{i + 1 == count ? TreeExpression{GlobalNameExpr{{0}}} :
          TreeExpression{ClassExpr{classes[i + 1], {}}}, {}}};
      Static(*classes[i], std::move(scope), context);
    }
    root.expressions = {{ClassExpr{classes.front(), {}}, {}}}; root.symbols.clear();
    const auto dense = Names(root);
    for (const auto& value : classes) Check(!dense.Lookup(*value).named);
    // No conflicting use: all nested classes retain their own native names.
    std::get<ClassStaticFields::Body>(classes.back()->initializer->source).tree.expressions[0].expression = TreeLiteral{IntegerLiteral{1}};
    const auto safe = Names(root);
    for (const auto& value : classes) Check(safe.Lookup(*value).named);
  }
}
