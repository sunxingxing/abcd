// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/static_elements.h"
#include <source_location>
#include <cstdio>
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/tree_labels.h"
#include "../../../src/source/family_print.h"
#include "../../../src/source/named_tdz.h"
#include "../../../src/source/recovery_flow.h"
#include "../../../src/source/recovery_scratch.h"
#include "../../../src/source/tree_constants.h"
#include "abcd/abc/metadata_index.h"
#include "abcd/analysis/hole_guard.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/tree_printer.h"

#include <cstdlib>
#include <bit>
#include <iostream>
#include <sstream>
#include <string_view>

namespace {
using namespace abcd;
using namespace abcd::source;
void Check(bool condition, std::source_location where = std::source_location::current()) {
  if (!condition) { std::fprintf(stderr, "check failed at %u\n", static_cast<unsigned>(where.line())); std::abort(); }
}
void SyntaxGrowthBudget() {
  constexpr auto width = sizeof(ExprId);
  std::size_t available = 5 * width;
  std::vector<ExprId> values;
  Check(GrowSyntax(values, 2, available));
  values.push_back({0});
  values.push_back({1});
  Check(available == 3 * width);
  Check(GrowSyntax(values, 1, available));
  values.push_back({2});
  Check(available == 2 * width);
  Check(!GrowSyntax(values, 1, available));
  Check(values == std::vector<ExprId>{{0}, {1}, {2}} && available == 2 * width);

  for (const std::uint32_t count : {200U, 201U, 400U, 800U}) {
    std::vector<ExprId> arena;
    constexpr auto allocation = 3 * 1024 * width;
    auto left = allocation;
    for (std::uint32_t n = 0; n < count; ++n) {
      Check(GrowSyntax(arena, 1, left));
      arena.push_back({n});
      Check(left == allocation - arena.capacity() * width);
    }
    for (std::uint32_t n = 0; n < count; ++n) Check(arena[n].value == n);
  }
}
FunctionTree Minimal() {
  FunctionTree tree{};
  tree.callable = CallableKind::kFunction;
  tree.strictness = Strictness::kStrict;
  tree.parameter_scope = {0};
  tree.body_scope = {1};
  tree.body = {0};
  tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
  tree.origins.emplace_back(OriginalSite{{0}, {0}});
  tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
  tree.statements.push_back({BlockStmt{{1}, 0, 1}, {0}});
  tree.statements.push_back({ReturnStmt{ExprId{0}}, {0}});
  tree.children.push_back({1});
  return tree;
}
void Expect(const FunctionTree& tree, TreeStructureError expected,
            std::source_location where = std::source_location::current()) {
  const auto checked = VerifyTreeStructure(tree);
  Check(std::holds_alternative<TreeStructureError>(checked) &&
        std::get<TreeStructureError>(checked) == expected, where);
}
FunctionTree NamedTdzCarrier() {
  auto tree = Minimal();
  tree.names = {u"hole", u"value", u"host", u"first", u"method"};
  tree.texts = {u"result"};
  for (std::uint32_t n = 0; n < 4; ++n) {
    tree.symbols.push_back({tree.parameter_scope, {n}, BindingKind::kParameter,
        DeclarationKind::kParameter, NameEvidence::kSynthesized});
    tree.parameters.push_back({{n}, {}});
  }
  tree.expressions = {
      {SymbolExpr{{2}}, {0}}, {MemberExpr{{0}, NameId{4}}, {0}},
      {SymbolExpr{{3}}, {0}}, {CallExpr{{2}, {0, 0}, CallReference::kValue}, {0}},
      {SymbolExpr{{0}}, {0}}, {NamedTdzExpr{{0}}, {0}}, {SymbolExpr{{1}}, {0}},
      {ConditionalExpr{{4}, {5}, {6}}, {0}}, {CallExpr{{1}, {0, 2}, CallReference::kMember}, {0}}};
  tree.arguments = {{3}, {7}};
  tree.statements[1].statement = ReturnStmt{ExprId{8}};
  return tree;
}
void NamedTdz() {
  auto tree = NamedTdzCarrier();
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  analysis::ValueProgram graph;
  analysis::ValueOp guard{};
  constexpr abc::PoolIndex kRawName{17};
  guard.operation = analysis::ValueGuard{kRawName};
  guard.use_count = 1;
  guard.normal = guard.before_throw = analysis::LanguageEffect::kGuard;
  guard.exceptional = analysis::ExceptionalCompletion::kMayThrow;
  graph.ops.push_back(guard);
  graph.origins.push_back({{0}, {0}, {}});
  const std::vector<ExpressionConstant> stored{
      std::make_shared<const NamedTdzConstant>(NamedTdzConstant{kRawName, {0},
          std::make_shared<const std::u16string>(u"result")})};
  const ExpressionConstants constants{stored, tree.names.size(), tree.texts.size()};
  constexpr NamedTdzOperands kOperands{{4}, {6}};
  const auto checked = [&] { return VerifyNamedTdzGuard(graph, {0}, constants, tree, {7}, kOperands); };
  Check(!checked());
  auto& condition = std::get<ConditionalExpr>(tree.expressions[7].expression);
  std::swap(condition.consequent, condition.alternate);
  Check(checked() == NamedTdzError::kExpression);
  std::swap(condition.consequent, condition.alternate);
  Check(VerifyNamedTdzGuard(graph, {0}, constants, tree, {7}, {{2}, {6}}) == NamedTdzError::kExpression);
  ++graph.origins[0].pc.value;
  Check(checked() == NamedTdzError::kExpression);
  --graph.origins[0].pc.value;
  tree.texts[0] = u"another";
  Check(checked() == NamedTdzError::kConstant);
  tree.texts[0] = u"result";
  graph.ops[0].operation = analysis::ValueGuard{abc::PoolIndex{kRawName.value + 1}};
  Check(checked() == NamedTdzError::kConstant);
  graph.ops[0].operation = analysis::ValueGuard{};
  Check(checked() == NamedTdzError::kGuard);
  graph.ops[0] = guard;
  graph.ops[0].before_throw = analysis::LanguageEffect::kNone;
  Check(checked() == NamedTdzError::kGuard);
  graph.ops[0] = guard;
  ++tree.value_revision.value;
  Check(checked() == NamedTdzError::kGuard);
  --tree.value_revision.value;
  for (const auto* bad : {u"", u"arguments", u"eval", u"await", u"class", u"9value", u"x y", u"x){}"}) {
    tree.texts[0] = bad;
    Expect(tree, TreeStructureError::kName);
    std::ostringstream output;
    Check(std::holds_alternative<TreePrintFailure>(PrintFunctionTree(tree, output)) && output.str().empty());
  }
  tree.texts[0] = u"result";
  auto& failure = std::get<NamedTdzExpr>(tree.expressions[5].expression);
  ++failure.name.value;
  Expect(tree, TreeStructureError::kRange);
  --failure.name.value;
  tree.identity.contract = SourceContract::kLanguageSourceV9;
  Expect(tree, TreeStructureError::kUnsupportedSyntax);
  tree.identity.contract = SourceContract::kLanguageSourceV10;
  const auto effects = NormalValueEffects(tree.expressions[5].expression, {}, kSourceResourceFailures);
  Check(effects.normal == analysis::LanguageEffect::kNone &&
      effects.before_throw == analysis::LanguageEffect::kGuard &&
      effects.exceptional == analysis::ExceptionalCompletion::kAlwaysThrow);
}
void NamedTdzConstants(const char* path) {
  auto opened = corpus::AbcFile::Open(path);
  Check(std::holds_alternative<std::unique_ptr<corpus::AbcFile>>(opened));
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  const auto hash = std::get<corpus::FileFingerprint>(file.Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(file, header));
  for (const auto& method : index.methods) {
    if (!method.code) continue;
    const auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(file, header.profile, *method.code));
    for (const auto& instruction : body.instructions) {
      const auto lifted = analysis::LiftHoleInstruction(instruction.decoded,
          std::uint64_t(method.code->registers) + method.code->arguments);
      const auto* guard = std::get_if<analysis::HoleGuard>(&lifted);
      const auto* name = guard ? std::get_if<analysis::HoleNameSlot>(&guard->name) : nullptr;
      if (!name) continue;
      const auto pool = abc::ResolvePoolReference(file, header, index, method.offset,
          name->slot, abc::PoolEntityKind::kString);
      const auto& entry = std::get<abc::PoolReference>(pool);
      const auto spelling = std::get<std::u16string>(abc::ReadStringEntity(file, header, entry.offset));
      if (spelling != u"result") continue;

      analysis::ValueProgram graph;
      analysis::ValueOp operation{};
      operation.operation = analysis::ValueGuard{name->slot};
      graph.ops.push_back(operation);
      const auto ordinary = std::get<TreeConstants>(ResolveTreeConstants(file, header, index, method.offset, graph));
      Check(ordinary.texts.empty() && std::holds_alternative<std::monostate>(ordinary.operations[0]));
      std::uint64_t work_400 = 0;
      for (const std::uint32_t count : {1U, 200U, 201U, 400U, 800U}) {
        graph.ops.assign(count, operation);
        std::vector<analysis::OpId> requested(count);
        for (std::uint32_t i = 0; i < count; ++i) requested[i] = {i};
        const auto resolved = std::get<TreeConstants>(
            ResolveTreeConstants(file, header, index, method.offset, graph, {}, {}, requested));
        Check(resolved.texts.size() == 1 && resolved.texts[0] == u"result");
        std::shared_ptr<const std::u16string> shared;
        for (const auto& constant : resolved.operations) {
          const auto& named = *std::get<std::shared_ptr<const NamedTdzConstant>>(constant);
          if (!shared) shared = named.spelling;
          Check(named.original == name->slot && named.name == TextId{0} &&
              named.spelling == shared && *named.spelling == spelling);
        }
        if (count == 400) work_400 = resolved.work;
        if (count == 800) Check(resolved.work <= 3 * work_400);
      }
      return;
    }
  }
  Check(false);
}
void SuperContext() {
  for (const unsigned count : {0U, 1U, 200U, 201U, 402U}) {
    auto tree = Minimal(); tree.expressions.clear();
    for (unsigned i = 0; i < count; ++i) {
      tree.expressions.push_back({TreeLiteral{IntegerLiteral{static_cast<std::int32_t>(i)}}, {0}});
      tree.arguments.push_back({i});
    }
    tree.expressions.push_back({SuperCallExpr{ArgumentRange{0, count}}, {0}});
    tree.statements[1].statement = ReturnStmt{ExprId{count}};
    for (const auto callable : {CallableKind::kFunction, CallableKind::kBaseConstructor, CallableKind::kMethod}) {
      tree.callable = callable; Expect(tree, TreeStructureError::kUnsupportedSyntax);
    }
    tree.callable = CallableKind::kDerivedConstructor;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    std::get<ArgumentRange>(std::get<SuperCallExpr>(tree.expressions.back().expression).arguments).count++;
    Expect(tree, TreeStructureError::kRange);
  }
}
void YieldContext() {
  auto tree = Minimal();
  tree.expressions.push_back({YieldExpr{{0}}, {0}});
  tree.statements[1].statement = ReturnStmt{ExprId{1}};
  for (auto kind : {CallableKind::kFunction, CallableKind::kArrow, CallableKind::kAsyncFunction,
                    CallableKind::kAsyncArrow, CallableKind::kAsyncMethod}) {
    tree.callable = kind;
    Expect(tree, TreeStructureError::kUnsupportedSyntax);
    tree.expressions[1].expression = YieldExpr{{0}, YieldForm::kDelegate};
    Expect(tree, TreeStructureError::kUnsupportedSyntax);
    tree.expressions[1].expression = YieldExpr{{0}};
  }
  for (auto kind : {CallableKind::kGenerator, CallableKind::kGeneratorMethod}) {
    tree.callable = kind;
    tree.expressions[1].expression = YieldExpr{{0}};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    tree.expressions[1].expression = YieldExpr{{0}, YieldForm::kDelegate};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    tree.expressions[1].expression = YieldExpr{{0}, static_cast<YieldForm>(255)};
    Expect(tree, TreeStructureError::kUnsupportedSyntax);
    tree.expressions[1].expression = AwaitExpr{{0}};
    Expect(tree, TreeStructureError::kUnsupportedSyntax);
  }
  tree.callable = CallableKind::kAsyncGenerator;
  tree.expressions[1].expression = YieldExpr{{0}, YieldForm::kDirect};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.expressions[1].expression = AwaitExpr{{0}};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
}
void InferredNames() {
  for (const auto callable : {CallableKind::kFunction, CallableKind::kArrow}) {
    for (const auto* name : {u"", u"__proto__", u"run", u"not an identifier"}) {
      auto tree = Minimal(); tree.callable = callable;
      tree.names.emplace_back(name); tree.inferred_name = NameId{0};
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
      // Syntax-only fixture: the runtime name is not a local symbol and does
      // not shadow any free read, even when its spelling matches that read.
      tree.names.emplace_back(u"run");
      tree.expressions[0].expression = GlobalNameExpr{{1}};
      Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
      const auto family = std::get<ConstructedFamily>(BuildFunctionFamily({{tree, {}, {}}}, tree.owner));
      std::ostringstream output;
      const auto printed = std::get<PrintedFamilyDraft>(PrintFamilyDraft(family, output));
      Check(output.str().starts_with("({[\"") && output.str().ends_with("\"]\n"));
      Check(output.str().substr(printed.members[0].expressions[0].begin,
          printed.members[0].expressions[0].end - printed.members[0].expressions[0].begin) == "run");
      Check(!tree.self && tree.symbols.empty());
      auto historical = family;
      historical.members[0].tree.identity.contract = SourceContract::kLanguageSourceV5;
      std::ostringstream compatible;
      Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(historical, compatible)));
      Check(compatible.str() == output.str());
      auto invalid_contract = family;
      invalid_contract.members[0].tree.identity.contract = static_cast<SourceContract>(0);
      std::ostringstream denied;
      Check(std::get<TreePrintFailure>(PrintFamilyDraft(invalid_contract, denied)) == TreePrintError::kUnsupportedContext);
      Check(denied.str().empty());
    }
  }
  auto tree = Minimal(); tree.inferred_name = NameId{0};
  Expect(tree, TreeStructureError::kName);
  tree.names.emplace_back(u"run");
  // A method without a self binding may carry its runtime name: an
  // object-literal method, printed only as its key (8cc3e103).
  for (const auto kind : {CallableKind::kMethod, CallableKind::kAsyncMethod, CallableKind::kGeneratorMethod}) {
    tree.callable = kind;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  }
  tree.callable = CallableKind::kFunction; tree.self = SymbolId{0};
  Expect(tree, TreeStructureError::kBinding); // Self still requires an actual immutable symbol/scope.
}
void Ownership() {
  auto tree = Minimal();
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.expressions.push_back({BinaryExpr{analysis::BinaryOperator::kAdd, {0}, {0}}, {0}});
  tree.statements[1].statement = ReturnStmt{ExprId{1}};
  Expect(tree, TreeStructureError::kOwnership);
  tree = Minimal();
  tree.expressions[0].expression = UnaryExpr{TreeUnary::kNot, {0}};
  Expect(tree, TreeStructureError::kOwnership);
  tree = Minimal();
  tree.expressions.push_back({TreeLiteral{NullLiteral{}}, {0}});
  Expect(tree, TreeStructureError::kOwnership);
  tree = Minimal();
  tree.children.push_back({1});
  std::get<BlockStmt>(tree.statements[0].statement).child_count = 2;
  Expect(tree, TreeStructureError::kOwnership);
  tree = Minimal();
  tree.children.push_back({1});
  Expect(tree, TreeStructureError::kOwnership);
}
FunctionTree Shadowed() {
  auto tree = Minimal();
  tree.scopes.push_back({ScopeKind::kBlock, ScopeId{1}});
  tree.names = {u"value", u"value"};
  tree.symbols = {{{1}, {0}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kDebugRange, {}},
                  {{2}, {1}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kDebugRange, {}}};
  tree.expressions[0].expression = SymbolExpr{{1}};
  tree.statements[0].statement = BlockStmt{{1}, 0, 2};
  tree.statements.push_back({DeclarationStmt{{0}, {}}, {0}});
  tree.statements.push_back({BlockStmt{{2}, 2, 2}, {0}});
  tree.statements.push_back({DeclarationStmt{{1}, {}}, {0}});
  tree.children = {{2}, {3}, {4}, {1}};
  return tree;
}
void ScopesAndBindings() {
  auto tree = Shadowed();
  const auto structure = std::get<TreeStructure>(VerifyTreeStructure(tree));
  Check(structure.expression_scopes == std::vector<ScopeId>{{2}});
  tree.expressions[0].expression = SymbolExpr{{0}};
  Expect(tree, TreeStructureError::kScope);
  tree = Shadowed();
  tree.scopes[2].parent = ScopeId{0};
  Expect(tree, TreeStructureError::kScope);
  tree = Shadowed();
  tree.symbols[1].scope = {1};
  Expect(tree, TreeStructureError::kName);
  tree = Shadowed();
  tree.symbols[1].declaration = DeclarationKind::kConst;
  Expect(tree, TreeStructureError::kBinding);
  tree = Shadowed();
  tree.names[1] = u"await";
  Expect(tree, TreeStructureError::kName);
  tree = Minimal();
  tree.expressions[0].expression = SymbolExpr{{0}};
  Expect(tree, TreeStructureError::kRange);
  tree = Minimal();
  tree.scopes.push_back({ScopeKind::kBlock, ScopeId{1}});
  Expect(tree, TreeStructureError::kScope);
  tree = Minimal();
  tree.names.push_back(u"param");
  tree.symbols.push_back({{0}, {0}, BindingKind::kParameter,
                          DeclarationKind::kParameter, NameEvidence::kMetadata, {}});
  Expect(tree, TreeStructureError::kBinding);
  tree.parameters.push_back({{0}, {}, false});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.parameters[0].rest = true;
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.parameters[0].initializer = ExprId{0};
  Expect(tree, TreeStructureError::kUnsupportedSyntax);
  tree.parameters[0].initializer.reset();
  tree.names.push_back(u"later");
  tree.symbols.push_back({{0}, {1}, BindingKind::kParameter,
      DeclarationKind::kParameter, NameEvidence::kMetadata, {}});
  tree.parameters.push_back({{1}, {}, false});
  Expect(tree, TreeStructureError::kUnsupportedSyntax);
}
void OriginsAndAnchors() {
  auto tree = Minimal();
  tree.origins.emplace_back(CombinedOrigin{0, 2});
  tree.origin_parts = {{0}, {1}};
  Expect(tree, TreeStructureError::kOrigin);
  tree.origin_parts[1] = {0};
  tree.expressions[0].origin = {1};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.origin_parts.push_back({0});
  Expect(tree, TreeStructureError::kOrigin);
  tree = Minimal();
  tree.anchors.push_back({BlockBoundary{{0}, 1}, {0}});
  Expect(tree, TreeStructureError::kOwnership);
  tree.operations.push_back({{0}, AnchorId{0}});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  std::get<BlockBoundary>(tree.anchors[0].position).index = 2;
  Expect(tree, TreeStructureError::kOrigin);
  tree.anchors[0].position = BlockBoundary{{1}, 0};
  Expect(tree, TreeStructureError::kOrigin);
  tree = Minimal();
  tree.operations = {{{0}, ExprId{0}}, {{0}, StmtId{1}}};
  Expect(tree, TreeStructureError::kOwnership);
  tree.operations = {{{0}, ExprId{1}}};
  Expect(tree, TreeStructureError::kRange);
}
void LiteralDefaults() {
  for (const TreeLiteral literal : {TreeLiteral{IntegerLiteral{-1}}, TreeLiteral{UndefinedLiteral{}},
                                   TreeLiteral{NumberLiteral{std::bit_cast<std::uint64_t>(-0.0)}}}) {
    auto tree = Minimal();
    tree.names.push_back(u"parameter");
    tree.symbols.push_back({{0}, {0}, BindingKind::kParameter,
        DeclarationKind::kParameter, NameEvidence::kSynthesized, {}});
    tree.parameters.push_back({{0}, ExprId{1}, false});
    tree.expressions.push_back({literal, {0}});
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    tree.parameters[0].initializer = ExprId{0};
    tree.expressions.pop_back();
    Expect(tree, TreeStructureError::kOwnership); // Cannot share a body expression.
    tree.expressions.push_back({SymbolExpr{{0}}, {0}});
    tree.parameters[0].initializer = ExprId{1};
    Expect(tree, TreeStructureError::kUnsupportedSyntax); // Requires ordered parameter TDZ proof.
    tree.expressions[1].expression = ThisExpr{tree.owner};
    Expect(tree, TreeStructureError::kUnsupportedSyntax);
    tree.parameters[0].initializer = ExprId{2};
    Expect(tree, TreeStructureError::kRange);
  }
}
void DeepTrees() {
  for (const std::uint32_t size : {200U, 201U, 4096U}) {
    auto tree = Minimal();
    for (std::uint32_t i = 1; i < size; ++i)
      tree.expressions.push_back({UnaryExpr{TreeUnary::kNot, {i - 1}}, {0}});
    tree.statements[1].statement = ReturnStmt{ExprId{size - 1}};
    auto checked = VerifyTreeStructure(tree);
    Check(std::holds_alternative<TreeStructure>(checked));
    const auto report = std::get<TreeStructure>(checked);
    Check(report.maximum_depth == size + 2);
    analysis::SemanticBudget budget;
    budget.work = report.work - 1;
    Check(std::get<TreeStructureError>(VerifyTreeStructure(tree, budget)) == TreeStructureError::kWorkLimit);
    budget.work = report.work;
    budget.bytes = report.allocated_bytes;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree, budget)));
    budget.bytes -= 1;
    Check(std::get<TreeStructureError>(VerifyTreeStructure(tree, budget)) == TreeStructureError::kResourceLimit);
  }
}
void LoopTargets() {
  auto tree = Minimal();
  tree.expressions.clear();
  tree.scopes.push_back({ScopeKind::kBlock, ScopeId{1}});
  tree.statements[1].statement = LoopStmt{{2}};
  tree.statements.push_back({BlockStmt{{2}, 1, 1}, {0}});
  tree.statements.push_back({ContinueStmt{{1}}, {0}});
  tree.children.push_back({3});
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.statements[3].statement = BreakStmt{{1}};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.statements[3].statement = BreakStmt{{2}};
  Expect(tree, TreeStructureError::kTarget);
  tree.statements[3].statement = ContinueStmt{{99}};
  Expect(tree, TreeStructureError::kTarget);
  // A nested loop cannot silently turn an outer transfer into an unlabelled
  // transfer to the inner loop merely because both are syntactically valid.
  tree.scopes.push_back({ScopeKind::kBlock, ScopeId{2}});
  tree.statements[3].statement = LoopStmt{{4}};
  tree.statements.push_back({BlockStmt{{3}, 2, 1}, {0}});
  tree.statements.push_back({ContinueStmt{{1}}, {0}});
  tree.children.push_back({5});
  Expect(tree, TreeStructureError::kTarget);
  const auto assigned = std::get<TreeStorage>(AssignTreeLabels(tree));
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  Check(tree.labels.size() == 1 && tree.labels[0] == StmtId{1});
  const auto capacity = tree.labels.capacity();
  const auto repeated = std::get<TreeStorage>(AssignTreeLabels(tree));
  Check(tree.labels.capacity() == capacity && tree.labels.size() == 1 && tree.labels[0] == StmtId{1});
  Check(assigned.bytes == repeated.bytes + capacity * sizeof(StmtId));
  Check(assigned.work == repeated.work);
  auto constrained = tree;
  constrained.labels.reserve(capacity);
  Check(std::get<TreeStructureError>(AssignTreeLabels(constrained, {repeated.bytes - 1, repeated.work})) ==
      TreeStructureError::kResourceLimit);
  const auto labelled = tree;
  std::get<ContinueStmt>(tree.statements[5].statement).label.reset();
  Expect(tree, TreeStructureError::kTarget);
  tree = labelled;
  std::get<ContinueStmt>(tree.statements[5].statement).label = LabelId{1};
  Expect(tree, TreeStructureError::kTarget);
  tree = labelled; tree.labels[0] = {3};
  Expect(tree, TreeStructureError::kTarget);
  tree = labelled; tree.statements[5].statement = BreakStmt{{1}, LabelId{0}};
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree.statements[5].statement = ContinueStmt{{3}};
  // Reassignment discards labels no longer required after a syntax rewrite.
  Check(std::holds_alternative<TreeStorage>(AssignTreeLabels(tree)));
  Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  tree = Minimal();
  tree.expressions.clear();
  tree.statements[1].statement = BreakStmt{{0}};
  Expect(tree, TreeStructureError::kTarget);
}
void DeepLoops() {
  for (const std::uint32_t depth : {200U, 201U, 4096U}) {
    auto tree = Minimal();
    tree.expressions.clear();
    tree.statements.resize(1);
    tree.children.clear();
    for (std::uint32_t i = 0; i < depth; ++i) {
      const auto loop = static_cast<std::uint32_t>(tree.statements.size());
      const auto scope = static_cast<std::uint32_t>(tree.scopes.size());
      tree.scopes.push_back({ScopeKind::kBlock, ScopeId{scope - 1}});
      tree.statements.push_back({LoopStmt{{loop + 1}}, {0}});
      tree.statements.push_back({BlockStmt{{scope}, i + 1, 1}, {0}});
      tree.children.push_back({loop});
    }
    const auto leaf = static_cast<std::uint32_t>(tree.statements.size());
    tree.statements.push_back({ContinueStmt{{leaf - 2}}, {0}});
    tree.children.push_back({leaf});
    const auto result = VerifyTreeStructure(tree);
    const auto* checked = std::get_if<TreeStructure>(&result);
    Check(checked && checked->maximum_depth == 2 * depth + 2);
    analysis::SemanticBudget budget;
    budget.work = checked->work;
    budget.bytes = checked->allocated_bytes;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree, budget)));
    --budget.work;
    Check(std::get<TreeStructureError>(VerifyTreeStructure(tree, budget)) == TreeStructureError::kWorkLimit);
    tree.statements.back().statement = ContinueStmt{{1}};
    Expect(tree, TreeStructureError::kTarget);
    Check(std::holds_alternative<TreeStorage>(AssignTreeLabels(tree)));
    Check(tree.labels.size() == 1 && tree.labels[0] == StmtId{1});
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
  }
}
void BlockExits() {
  for (const std::uint32_t depth : {1U, 200U, 201U, 402U}) {
    auto tree = Minimal(); tree.expressions.clear(); tree.statements.resize(1); tree.children.clear();
    tree.scopes.push_back({ScopeKind::kBlock, ScopeId{1}});
    tree.statements.push_back({BlockStmt{{2}, 1, 1}, {0}}); tree.children.push_back({1});
    for (std::uint32_t i = 0; i < depth; ++i) {
      const StmtId loop{static_cast<std::uint32_t>(tree.statements.size())};
      const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};
      tree.children.push_back(loop);
      tree.scopes.push_back({ScopeKind::kBlock, ScopeId{scope.value - 1}});
      tree.statements.push_back({LoopStmt{{loop.value + 1}}, {0}});
      tree.statements.push_back({BlockStmt{scope, static_cast<std::uint32_t>(tree.children.size()), 1}, {0}});
    }
    // An observable statement keeps the labelled loop from being elided as
    // inert (an effect-free terminating loop prints as nothing).
    std::get<BlockStmt>(tree.statements.back().statement).child_count = 2;
    tree.children.push_back(StmtId{static_cast<std::uint32_t>(tree.statements.size())});
    tree.statements.push_back({DebuggerStmt{}, {0}});
    const StmtId exit{static_cast<std::uint32_t>(tree.statements.size())};
    tree.statements.push_back({BreakStmt{{1}}, {0}}); tree.children.push_back(exit);
    Check(std::holds_alternative<TreeStorage>(AssignTreeLabels(tree)));
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    Check(tree.labels == std::vector<StmtId>{{1}});
    std::ostringstream output;
    Check(std::holds_alternative<PrintedFunction>(PrintFunctionTree(tree, output)));
    Check(output.str().find("exit0: {") != std::string::npos && output.str().find("break exit0;") != std::string::npos);
    auto invalid = tree;
    invalid.statements[exit.value].statement = ContinueStmt{{1}, LabelId{0}};
    Expect(invalid, TreeStructureError::kTarget);
    Check(std::get<TreeStructureError>(AssignTreeLabels(invalid)) == TreeStructureError::kTarget);
    invalid = tree; std::get<BreakStmt>(invalid.statements[exit.value].statement).label.reset();
    Expect(invalid, TreeStructureError::kTarget);
    invalid = tree; invalid.labels[0] = {0}; Expect(invalid, TreeStructureError::kTarget);
    invalid = tree; std::get<BlockStmt>(invalid.statements[0].statement).label = LabelId{0};
    Expect(invalid, TreeStructureError::kScope);
  }
}
void RequiredTryBlocks() {
  // A label belongs to a Statement, while try/catch/finally require a Block
  // directly. Valid label targets alone must not authorize invalid grammar.
  for (const StmtId target : {StmtId{2}, StmtId{3}}) {
    auto tree = Minimal(); tree.expressions.clear();
    tree.scopes.push_back({ScopeKind::kBlock, tree.body_scope});
    tree.scopes.push_back({ScopeKind::kBlock, tree.body_scope});
    tree.statements = {{BlockStmt{tree.body_scope, 0, 1}, {0}},
        {TryStmt{{2}, {}, StmtId{3}}, {0}}, {BlockStmt{{2}, 1, 0}, {0}},
        {BlockStmt{{3}, 1, 0}, {0}}};
    tree.children = {{1}};
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    const auto exit = StmtId{static_cast<std::uint32_t>(tree.statements.size())};
    tree.statements.push_back({BreakStmt{target}, {0}}); tree.children.push_back(exit);
    std::get<BlockStmt>(tree.statements[target.value].statement).child_count = 1;
    Check(std::holds_alternative<TreeStorage>(AssignTreeLabels(tree)));
    Expect(tree, TreeStructureError::kUnsupportedSyntax);
  }
}
void StaticElementSequences() {
  std::uint64_t previous_work = 0;
  for (unsigned count : {1U, 200U, 201U, 402U}) for (bool wrapped : {false, true}) for (bool reverse : {false, true}) {
    auto tree = Minimal(); tree.callable = CallableKind::kMethod;
    tree.expressions.clear(); tree.statements.resize(1); tree.children.clear();
    std::vector<StmtId> sequence;
    for (unsigned i = 0; i < count; ++i) {
      const NameId name{static_cast<std::uint32_t>(tree.names.size())}; tree.names.push_back(u"field");
      const ExprId receiver{static_cast<std::uint32_t>(tree.expressions.size())};
      tree.expressions.push_back({ThisExpr{tree.owner}, {0}});
      const ExprId value{static_cast<std::uint32_t>(tree.expressions.size())};
      tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
      const ExprId definition{static_cast<std::uint32_t>(tree.expressions.size())};
      tree.expressions.push_back({FieldDefinitionExpr{receiver,name,value}, {0}});
      StmtId field{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({ExpressionStmt{definition},{0}});
      if (wrapped) {
        const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};tree.scopes.push_back({ScopeKind::kBlock,tree.body_scope});
        const StmtId block{static_cast<std::uint32_t>(tree.statements.size())};
        tree.statements.push_back({BlockStmt{scope,static_cast<std::uint32_t>(tree.children.size()),1},{0}});tree.children.push_back(field);field=block;
      }
      sequence.push_back(field);
      sequence.push_back({static_cast<std::uint32_t>(tree.statements.size())});tree.statements.push_back({DebuggerStmt{},{0}});
    }
    sequence.push_back({static_cast<std::uint32_t>(tree.statements.size())});tree.statements.push_back({ReturnStmt{},{0}});
    tree.statements[0].statement=BlockStmt{tree.body_scope,static_cast<std::uint32_t>(tree.children.size()),static_cast<std::uint32_t>(sequence.size())};
    tree.children.insert(tree.children.end(),sequence.begin(),sequence.end());
    if (reverse) {
      const auto last=static_cast<std::uint32_t>(tree.statements.size()-1);
      std::reverse(tree.statements.begin(),tree.statements.end());
      tree.body.value=last-tree.body.value;
      for(auto& child:tree.children)child.value=last-child.value;
      for(auto& child:sequence)child.value=last-child.value;
    }
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    BindingInitializers bindings;
    const auto resize=[&] {const auto size=tree.statements.size();bindings.omitted.resize(size);bindings.statements.resize(size);bindings.declaration_values.resize(size);bindings.declaration_completions.resize(size);};
    resize();
    TreeCheckBudget cost({}); const auto plan=PlanStaticElementSequences(tree,bindings,cost);
    Check(plan.sequences[tree.body.value]); Check(std::count(plan.sequences.begin(),plan.sequences.end(),1)==1+(wrapped?count:0));
    TreeCheckBudget exact({cost.Bytes(),cost.Work()});Check(PlanStaticElementSequences(tree,bindings,exact)==plan);
    for (const auto limit : {analysis::SemanticBudget{cost.Bytes()-1,cost.Work()},analysis::SemanticBudget{cost.Bytes(),cost.Work()-1}}) {
      bool refused=false;try {TreeCheckBudget short_budget(limit);(void)PlanStaticElementSequences(tree,bindings,short_budget);}catch(TreeStructureError e){refused=e==TreeStructureError::kResourceLimit||e==TreeStructureError::kWorkLimit;}Check(refused);
    }
    if (wrapped) {if(count==402)Check(cost.Work()<previous_work*3);previous_work=cost.Work();}
    // Conditional regions need a separate projection proof; never flatten them.
    const ExprId condition{static_cast<std::uint32_t>(tree.expressions.size())};tree.expressions.push_back({TreeLiteral{BooleanLiteral{true}},{0}});
    auto consequent=sequence.front();
    if (!wrapped) {
      const ScopeId scope{static_cast<std::uint32_t>(tree.scopes.size())};tree.scopes.push_back({ScopeKind::kBlock,tree.body_scope});
      consequent={static_cast<std::uint32_t>(tree.statements.size())};
      tree.statements.push_back({BlockStmt{scope,static_cast<std::uint32_t>(tree.children.size()),1},{0}});tree.children.push_back(sequence.front());
    }
    const StmtId branch{static_cast<std::uint32_t>(tree.statements.size())};tree.statements.push_back({IfStmt{condition,consequent,{}},{0}});
    const auto first=std::get<BlockStmt>(tree.statements[tree.body.value].statement).first_child;tree.children[first]=branch;
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    resize();bool refused=false;try {TreeCheckBudget budget({});(void)PlanStaticElementSequences(tree,bindings,budget);}catch(TreeStructureError e){refused=e==TreeStructureError::kUnsupportedSyntax;}Check(refused);
  }
}
void StaticFieldPreludePlan() {
  std::uint64_t previous = 0;
  for (const unsigned count : {1U, 200U, 201U, 400U, 800U}) {
    auto tree = Minimal();
    tree.callable = CallableKind::kMethod;
    tree.expressions.clear();
    tree.statements.resize(1);
    tree.children.clear();
    tree.names.push_back(u"field");
    BindingInitializers bindings;
    const auto statement = [&](StmtNode node) {
      const StmtId id{static_cast<std::uint32_t>(tree.statements.size())};
      tree.children.push_back(id);
      tree.statements.push_back(std::move(node));
      return id;
    };
    const auto field = [&](ExprNode value) {
      const auto first = static_cast<std::uint32_t>(tree.expressions.size());
      tree.expressions.push_back({ThisExpr{tree.owner}, {0}});
      tree.expressions.push_back(std::move(value));
      tree.expressions.push_back({FieldDefinitionExpr{{first}, NameId{0}, {first + 1}}, {0}});
      return statement({ExpressionStmt{{first + 2}}, {0}});
    };
    std::vector<StmtId> barriers;
    for (unsigned i = 0; i < count; ++i) {
      const NameId name{static_cast<std::uint32_t>(tree.names.size())};
      const auto spelling = "snapshot" + std::to_string(i);
      tree.names.emplace_back(spelling.begin(), spelling.end());
      const SymbolId symbol{static_cast<std::uint32_t>(tree.symbols.size())};
      tree.symbols.push_back({tree.body_scope, name, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kSynthesized});
      const auto declaration = statement({DeclarationStmt{symbol, {}}, {0}});
      const auto first = field({SymbolExpr{symbol}, {0}});
      barriers.push_back(field({TreeLiteral{UndefinedLiteral{}}, {0}}));
      bindings.scope_uses.push_back({declaration, first, first});
    }
    statement({ReturnStmt{}, {0}});
    const auto size = tree.statements.size();
    tree.statements[0].statement = BlockStmt{tree.body_scope, 0, static_cast<std::uint32_t>(tree.children.size())};
    bindings.omitted.resize(size);
    bindings.statements.resize(size);
    bindings.declaration_values.resize(size);
    bindings.declaration_completions.resize(size);
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    TreeCheckBudget budget({});
    const auto plan = PlanStaticElementSequences(tree, bindings, budget);
    Check(plan.field_preludes.size() == size);
    for (const auto& use : bindings.scope_uses) Check(plan.field_preludes[use.declaration->value] == use.last);
    if (count >= 201) Check(budget.Work() < 3 * previous);
    previous = budget.Work();
    // A native field separates the two source destinations. A shared
    // binding cannot move to a lexical initializer spanning both fields.
    for (std::size_t i = 0; i < bindings.scope_uses.size(); ++i) bindings.scope_uses[i].last = barriers[i];
    TreeCheckBudget separated({});
    Check(PlanStaticElementSequences(tree, bindings, separated).field_preludes.empty());

    const auto completion = tree.children.back();
    std::vector<StmtId> preludes;
    const auto rhs = [&](StmtId at) -> ExprNode& {
      const auto id = std::get<ExpressionStmt>(tree.statements[at.value].statement).expression;
      const auto value = std::get<FieldDefinitionExpr>(tree.expressions[id.value].expression).value;
      return tree.expressions[value.value];
    };
    std::vector<StmtId> intervening_fields;
    for (auto& use : bindings.scope_uses) {
      intervening_fields.push_back(*use.first);
      std::swap(rhs(*use.first), rhs(*use.last));
      use.first = use.last;
    }
    TreeCheckBudget field_only({});
    const auto moved_into_field = PlanStaticElementSequences(tree, bindings, field_only);
    for (const auto& use : bindings.scope_uses) {
      Check(moved_into_field.field_preludes[use.last->value] == use.last);
      Check(moved_into_field.declaration_groups[use.declaration->value] == use.last);
    }
    tree.children.clear();
    for (std::size_t i = 0; i < bindings.scope_uses.size(); ++i) {
      const auto& use = bindings.scope_uses[i];
      tree.children.insert(tree.children.end(), {*use.declaration, intervening_fields[i]});
      preludes.push_back(statement({DebuggerStmt{}, {0}}));
      tree.children.push_back(*use.last);
    }
    tree.children.push_back(completion);
    tree.statements[0].statement = BlockStmt{tree.body_scope, 0, static_cast<std::uint32_t>(tree.children.size())};
    bindings.omitted.resize(tree.statements.size());
    bindings.statements.resize(tree.statements.size());
    bindings.declaration_values.resize(tree.statements.size());
    bindings.declaration_completions.resize(tree.statements.size());
    Check(std::holds_alternative<TreeStructure>(VerifyTreeStructure(tree)));
    TreeCheckBudget moved({});
    const auto relocated = PlanStaticElementSequences(tree, bindings, moved);
    for (std::size_t i = 0; i < preludes.size(); ++i) {
      const auto& use = bindings.scope_uses[i];
      Check(relocated.field_preludes[preludes[i].value] == use.last);
      Check(relocated.declaration_groups[use.declaration->value] == preludes[i]);
    }
  }
}
void StaticUndefinedFields() {
  for (const unsigned count : {1U, 200U, 201U, 402U}) {
    auto tree = Minimal();
    tree.callable = CallableKind::kMethod;
    tree.expressions.clear(); tree.statements.resize(1); tree.children.clear();
    for (unsigned i = 0; i < count; ++i) {
      const auto first = static_cast<std::uint32_t>(tree.expressions.size());
      const NameId name{static_cast<std::uint32_t>(tree.names.size())};
      const auto generated = "field" + std::to_string(i);
      tree.names.push_back(i == 0 ? u"constructor" : i == 1 ? u"prototype" :
          i == 2 ? u"field name" : std::u16string(generated.begin(), generated.end()));
      tree.expressions.push_back({ThisExpr{tree.owner}, {0}});
      tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
      tree.expressions.push_back({FieldDefinitionExpr{{first}, name, {first + 1}}, {0}});
      tree.children.push_back({static_cast<std::uint32_t>(tree.statements.size())});
      tree.statements.push_back({ExpressionStmt{{first + 2}}, {0}});
    }
    const ExprId completion{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
    tree.children.push_back({static_cast<std::uint32_t>(tree.statements.size())});
    tree.statements.push_back({ReturnStmt{completion}, {0}});
    tree.statements[0].statement = BlockStmt{tree.body_scope, 0, count + 1};
    std::ostringstream output;
    const auto result = PrintStaticFields(tree, output);
    Check(std::holds_alternative<PrintedFunction>(result));
    const auto& printed = std::get<PrintedFunction>(result);
    Check(output.str().find(" = ") == std::string::npos);
    Check(output.str().find("static [\"constructor\"];") != std::string::npos);
    if (count > 1) Check(output.str().find("static [\"prototype\"];") != std::string::npos);
    if (count > 2) Check(output.str().find("static [\"field name\"];") != std::string::npos);
    for (unsigned i = 0; i < count; ++i) {
      const auto& omitted = printed.expressions[i * 3 + 1];
      const auto& field = printed.expressions[i * 3 + 2];
      Check(omitted.begin == omitted.end && omitted.begin > 0);
      Check(omitted.begin >= field.begin && omitted.end <= field.end);
    }
    // Other expressions still execute. Syntax shortening is only for the
    // undefined literal, never a read/conversion or an arbitrary RHS producer.
    const ExprId operand{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}}, {0}});
    tree.expressions[1].expression = UnaryExpr{TreeUnary::kTypeof, operand};
    std::ostringstream evaluated;
    Check(std::holds_alternative<PrintedFunction>(PrintStaticFields(tree, evaluated)));
    Check(evaluated.str().find(" = ") != std::string::npos);
  }
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--named-tdz-constants") {
    NamedTdzConstants(argv[2]);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--named-tdz-source") {
    const auto printed = PrintFunctionTree(NamedTdzCarrier(), std::cout);
    Check(std::holds_alternative<PrintedFunction>(printed));
    return 0;
  }
  NamedTdz();
  SyntaxGrowthBudget();
  StaticElementSequences();
  StaticFieldPreludePlan();
  SuperContext();
  YieldContext();
  InferredNames();
  Ownership();
  ScopesAndBindings();
  OriginsAndAnchors();
  LiteralDefaults();
  DeepTrees();
  LoopTargets();
  DeepLoops();
  BlockExits();
  RequiredTryBlocks();
  StaticUndefinedFields();
}
