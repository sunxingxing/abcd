#include "../../../src/source/carried_slot.h"
#include "abcd/source/tree_printer.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <sstream>
#include <string_view>

namespace {
using namespace abcd;
using namespace abcd::source;
constexpr CarriedSlotBinding kBinding{{0}, {0}};
constexpr SymbolId kNext{1}, kRenderer{2}, kItem{3}, kSeed{4};
constexpr NameId kLoad{5};
constexpr TreeOriginId kRead{0}, kGuard{1}, kWrite{2};
constexpr TextId kGuardName{0};
constexpr abc::PoolIndex kRawName{17};
void Check(bool condition, std::source_location where = std::source_location::current()) {
  if (!condition) { std::fprintf(stderr, "check failed at %u\n", where.line()); std::abort(); }
}
struct Carrier {
  FunctionTree tree;
  Carrier() {
    tree.callable = CallableKind::kFunction;
    tree.strictness = Strictness::kStrict;
    tree.parameter_scope = {0};
    tree.body_scope = {1};
    tree.body = {0};
    tree.scopes = {{ScopeKind::kParameters, {}}, {ScopeKind::kFunctionBody, ScopeId{0}}};
    tree.names = {u"0", u"state", u"next", u"renderer", u"item", u"load", u"seed"};
    tree.texts = {u"value"};
    tree.symbols = {
        {{1}, {1}, BindingKind::kLocal, DeclarationKind::kLet, NameEvidence::kMetadata},
        {{0}, {2}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kMetadata},
        {{0}, {3}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kMetadata},
        {{0}, {4}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kMetadata},
        {{0}, {6}, BindingKind::kParameter, DeclarationKind::kParameter, NameEvidence::kMetadata}};
    tree.parameters = {{kNext}, {kRenderer}, {kItem}, {kSeed}};
    tree.origins = {OriginalSite{{0}, {12}}, OriginalSite{{1}, {34}}, OriginalSite{{2}, {56}}};
    const auto seed = Add(SymbolExpr{kSeed}, kRead);
    tree.statements = {{BlockStmt{{1}, 0, 2}, kRead}, {DeclarationStmt{kBinding.state, seed}, kRead}};
    tree.children = {{1}, {2}};
  }
  ExprId Add(TreeExpression expression, TreeOriginId origin) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(expression), origin});
    return id;
  }
  PropertyId Property(DataProperty property) {
    const PropertyId id{static_cast<std::uint32_t>(tree.properties.size())};
    tree.properties.push_back(property);
    return id;
  }
  ExprId HoleTest() {
    return EmitCarriedSlotHoleTest(kBinding.state, kRead,
        [this](auto expression, TreeOriginId origin) { return Add(expression, origin); });
  }
  ExprId Read() {
    return EmitCarriedSlotRead(kBinding, kRead,
        [this](auto expression, TreeOriginId origin) { return Add(expression, origin); });
  }
  ExprId Guarded() {
    return EmitCarriedSlotGuardedRead(kBinding, kRead, kGuardName, kGuard, kRead,
        [this](auto expression, TreeOriginId origin) { return Add(expression, origin); });
  }
  ExprId Store(ExprId value, CarriedStoreResult result) {
    return EmitCarriedSlotStore(kBinding, value, kWrite, result,
        [this](auto expression, TreeOriginId origin) { return Add(expression, origin); },
        [this](DataProperty property) { return Property(property); });
  }
  ExprId Load() {
    const auto renderer = Add(SymbolExpr{kRenderer}, kRead);
    const auto method = Add(MemberExpr{renderer, kLoad}, kRead);
    const auto item = Add(SymbolExpr{kItem}, kRead);
    tree.arguments.push_back(item);
    return Add(CallExpr{method, {0, 1}, CallReference::kMember}, kRead);
  }
  std::string Print(ExprId expression, CarriedStoreResult result = CarriedStoreResult::kValue) {
    if (result == CarriedStoreResult::kDiscarded)
      tree.statements.push_back({ExpressionStmt{expression}, kRead});
    else tree.statements.push_back({ReturnStmt{expression}, kRead});
    std::ostringstream out;
    const auto printed = PrintFunctionTree(tree, out);
    const auto* function = std::get_if<PrintedFunction>(&printed);
    Check(function != nullptr);
    const auto span = function->expressions[expression.value];
    auto source = std::move(out).str().substr(span.begin, span.end - span.begin);
    Check(!source.empty());
    return source;
  }
};

void Guard() {
  Carrier carrier;
  const auto guard_expression = carrier.Guarded();
  auto& tree = carrier.tree;
  analysis::ValueProgram graph;
  graph.origins = {{{1}, {34}, {}}};
  analysis::ValueOp guard{};
  guard.operation = analysis::ValueGuard{kRawName};
  guard.normal = guard.before_throw = analysis::LanguageEffect::kGuard;
  guard.exceptional = analysis::ExceptionalCompletion::kMayThrow;
  guard.use_count = 1;
  graph.ops.push_back(guard);
  const std::vector<ExpressionConstant> names{
      std::make_shared<const NamedTdzConstant>(NamedTdzConstant{kRawName, kGuardName,
          std::make_shared<const std::u16string>(u"value")})};
  const ExpressionConstants constants{names, tree.names.size(), tree.texts.size()};
  const auto verify = [&] {
    return VerifyCarriedSlotGuardedRead(graph, {0}, constants, tree, kBinding, guard_expression, kRead, kRead);
  };
  const auto facts = verify();
  Check(facts.has_value());
  Check(VerifyCarriedSlotStateValue(tree, kBinding.state, facts->test_state, kRead));
  Check(!VerifyCarriedSlotStateValue(tree, kBinding.state, facts->test_state, kGuard));
  auto& slot = tree.symbols[kBinding.state.value];
  slot.kind = BindingKind::kCapture;
  Check(verify().has_value());
  slot.kind = BindingKind::kCaptureRequirement;
  Check(!verify());
  slot.kind = BindingKind::kLocal;
  Check(!VerifyCarriedSlotRead(tree, {kBinding.state, {1}}, facts->read.value, kRead));
  auto& binding = std::get<SymbolExpr>(tree.expressions[facts->read.state.value].expression);
  binding.symbol = kNext;
  Check(!verify());
  binding.symbol = kBinding.state;
  auto& truth = std::get<ConditionalExpr>(tree.expressions[guard_expression.value].expression);
  auto& test = std::get<BinaryExpr>(tree.expressions[truth.condition.value].expression);
  test.operation = analysis::BinaryOperator::kEqual;
  Check(!verify());
  test.operation = analysis::BinaryOperator::kStrictEqual;
  auto& hole = std::get<TreeLiteral>(tree.expressions[test.right.value].expression);
  hole = NullLiteral{};
  Check(!verify());
  hole = UndefinedLiteral{};
  auto& member = std::get<MemberExpr>(tree.expressions[facts->read.value.value].expression);
  member.lookup = analysis::PropertyLookup::kSuper;
  Check(!verify());
  member.lookup = analysis::PropertyLookup::kObject;
  std::swap(truth.consequent, truth.alternate);
  Check(!verify());
  std::swap(truth.consequent, truth.alternate);
  tree.expressions[facts->throw_expression.value].origin = kRead;
  Check(!verify());
  tree.expressions[facts->throw_expression.value].origin = kGuard;
  const auto source = carrier.Print(guard_expression);
  Check(source == "state === (void 0) ? (class value extends value {}) : state[\"0\"]");
}

void Store() {
  using Effect = analysis::LanguageEffect;
  using Completion = analysis::ExceptionalCompletion;
  for (const auto result : {CarriedStoreResult::kDiscarded, CarriedStoreResult::kValue}) {
    Carrier carrier;
    const auto operand = carrier.Add(SymbolExpr{kNext}, kRead);
    const auto expression = carrier.Store(operand, result);
    auto& tree = carrier.tree;
    const auto verify = [&] { return VerifyCarriedSlotStore(tree, kBinding, expression, operand, kWrite, result); };
    const auto facts = verify();
    Check(facts.has_value() && facts->projected_result.has_value() == (result == CarriedStoreResult::kValue));
    auto& slot = tree.symbols[kBinding.state.value];
    slot.declaration = DeclarationKind::kConst;
    Check(!verify());
    slot.declaration = DeclarationKind::kLet;
    auto& field = tree.properties[0];
    field.value = {0};
    Check(!verify());
    field.value = operand;
    field.kind = ObjectPropertyKind::kGetter;
    Check(!verify());
    field.kind = ObjectPropertyKind::kData;
    auto& target = std::get<SymbolTarget>(std::get<AssignmentExpr>(
        tree.expressions[facts->write.value].expression).target);
    target.symbol = kNext;
    Check(!verify());
    target.symbol = kBinding.state;
    tree.expressions[facts->wrapper.value].origin = kRead;
    Check(!verify());
    tree.expressions[facts->wrapper.value].origin = kWrite;
    Check(!VerifyCarriedSlotStore(tree, kBinding, expression, {0}, kWrite, result));
    const auto source = carrier.Print(expression, result);
    Check(source.find("state = [next]") != std::string::npos);
    Check(source.ends_with("[\"0\"]") == (result == CarriedStoreResult::kValue));
  }
  Check(CarriedSlotEffects(CarriedSlotAction::kReadBinding).normal == (Effect::kEnvironmentRead | Effect::kLexicalRead));
  Check(CarriedSlotEffects(CarriedSlotAction::kReadPayload).Evaluation() == ExpressionEvaluation::kInert);
  const auto allocate = CarriedSlotEffects(CarriedSlotAction::kAllocateWrapper);
  Check(allocate.normal == Effect::kAllocation && allocate.before_throw == Effect::kNone &&
      allocate.exceptional == Completion::kImpossible);
  Check(CarriedSlotEffects(CarriedSlotAction::kWriteBinding).normal == (Effect::kEnvironmentRead | Effect::kLexicalWrite));
}

std::string Emit(std::string_view role) {
  Carrier carrier;
  if (role == "hole") return carrier.Print(carrier.HoleTest());
  if (role == "guard") return carrier.Print(carrier.Guarded());
  if (role == "read") return carrier.Print(carrier.Read());
  if (role == "call") return carrier.Print(carrier.Add(CallExpr{carrier.Read(), {}, CallReference::kValue}, kRead));
  if (role == "throw") return carrier.Print(carrier.Add(NamedTdzExpr{kGuardName}, kGuard));
  if (role == "write") {
    const auto value = carrier.Add(SymbolExpr{kNext}, kRead);
    return carrier.Print(carrier.Store(value, CarriedStoreResult::kValue));
  }
  Check(role == "load");
  return carrier.Print(carrier.Store(carrier.Load(), CarriedStoreResult::kDiscarded), CarriedStoreResult::kDiscarded);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2) { std::cout << Emit(argv[1]); return 0; }
  Guard();
  Store();
}
