// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/carried_slot.h"
#include "../../../src/source/expression_forest.h"
#include "../../../src/source/capture_tree.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/tree_constants.h"
#include "../../../src/source/function_input.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/tree_semantics.h"
#include "../../support/analysis/ssa_fixture.h"
#include "../../../src/analysis/guarded_reads.h"
#include "../../../src/analysis/phased_value_import.h"
#include "abcd/abc/call_type.h"
#include "abcd/analysis/exception_captures.h"
#include "abcd/analysis/lexical.h"
#include "abcd/corpus/abc_file.h"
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
  Check(source == "state === void 0 ? (class value extends value {}) : state[\"0\"]");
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

template<class T, class Variant>
decltype(auto) Checked(Variant&& value, std::source_location where = std::source_location::current()) {
  Check(std::holds_alternative<T>(value), where);
  return std::get<T>(std::forward<Variant>(value));
}

template<class T>
T CheckedTree(std::variant<T, FunctionTreeFailure> result) {
  if (const auto* error = std::get_if<FunctionTreeFailure>(&result)) {
    std::cerr << "tree failure " << unsigned(error->kind) << " cause " << error->cause.index();
    if (error->tree) {
      std::cerr << " obligation " << unsigned(error->tree->obligation);
      if (error->tree->location.operation) std::cerr << " op " << error->tree->location.operation->value;
      if (error->tree->location.pc) std::cerr << " pc " << error->tree->location.pc->value;
    }
    if (const auto* semantic = std::get_if<TreeSemanticFailure>(&error->cause)) {
      std::cerr << " semantic " << unsigned(semantic->kind);
      if (const auto* flow = std::get_if<TreeFlowError>(&semantic->cause)) std::cerr << " flow " << unsigned(*flow);
    }
    std::cerr << '\n';
  }
  return Checked<T>(std::move(result));
}

void WritableChild(const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
                   abc::EntityOffset method, const abc::FrameLayout& frame, const abc::MethodBody& body) {
  using namespace analysis;
  const auto flow = Checked<ExceptionFlow>(BuildExceptionFlow(body, header.profile, frame.registers, {}, {}, &frame));
  IdfQuota work{kDefaultSemanticWork};
  const auto ssa = Checked<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers, work));
  std::vector<EntryValueFact> entries;
  for (std::uint32_t v = 0; v < ssa.Values().size(); ++v) {
    const auto& value = ssa.Values()[v];
    const auto* reg = std::get_if<abc::RegisterId>(&value.slot);
    if (reg && std::holds_alternative<MethodEntry>(value.origin) && reg->value >= frame.locals)
      entries.push_back({{v}, ValueKinds::Language()});
  }
  const auto environments = Checked<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));
  const auto captures = Checked<ExceptionCaptures>(PlanExceptionCaptures(flow, environments));
  IdfQuota value_work{kDefaultSemanticWork};
  const auto values = Checked<ExceptionValueFlow>(ExceptionValueFlow::Build(flow, ssa, entries, value_work, {},
      PendingExceptionValues::kLanguage, captures.loads, {}, CallResultValues::kLanguage));
  const auto proof = Checked<ExceptionInputProof>(VerifyExceptionInputs(flow, ssa, environments, values,
      kDefaultSemanticWork, nullptr, ExceptionInputDomain::kHoleTransport));
  const PhasedValueInput input{flow, ssa, environments, values, proof, frame};
  const auto graph = Checked<ValueProgram>(ImportPhasedValues(input));
  Check(std::holds_alternative<PhasedImportProof>(VerifyImportedPhases(graph, input)));
  const auto guarded = Checked<GuardedReads>(ProveGuardedReads(graph));
  Check(!guarded.reads.empty());
  const auto plan = Checked<EvaluationPlan>(BuildPhasedEvaluationPlan(graph, {}, IncomingCells::kConditional,
      {}, {}, {}, {}, ClosureWrites::kLanguage, {}, guarded.reads));
  Check(std::holds_alternative<std::uint64_t>(VerifyPhasedEvaluationPlan(graph, plan)));
  auto constants = Checked<TreeConstants>(ResolveTreeConstants(file, header, index, method, graph));
  const auto sentinel = constants.texts.size();
  constants.texts.push_back(u"pre-existing");
  std::vector<OpId> guards;
  for (const auto& pair : guarded.reads) guards.push_back(pair.guard);
  std::sort(guards.begin(), guards.end());
  auto duplicate = guards;
  duplicate.insert(duplicate.begin(), guards.front());
  Check(Checked<TreeConstantError>(ResolveNamedTdzConstants(file, header, index, method, graph,
      duplicate, constants.operations, constants.texts)) == TreeConstantError::kGuardName);
  Check(std::holds_alternative<NamedTdzConstantCost>(ResolveNamedTdzConstants(file, header, index,
      method, graph, guards, constants.operations, constants.texts)));
  Check(constants.texts[sentinel] == u"pre-existing");
  for (const auto guard : guards) {
    const auto& named = *Checked<std::shared_ptr<const NamedTdzConstant>>(constants.operations[guard.value]);
    Check(*named.spelling == u"value" && constants.texts[named.name.value] == u"value");
  }
  constexpr FunctionOwnerId owner{1};
  const CellId cells[]{*plan.cells->cells.operations[guarded.reads.front().read.value]};
  const auto value_key = NameId{static_cast<std::uint32_t>(constants.names.size())};
  constants.names.push_back(u"0");
  const auto capture_name = NameId{static_cast<std::uint32_t>(constants.names.size())};
  constants.names.push_back(u"carrier");
  auto projected = constants.View();
  projected.carried_cells = CarriedExpressionCells{owner, graph.revision, graph.cfg_revision, cells, value_key};
  const CapturedSymbol target{{0}, {0}};
  const CarriedCapture source_capture[]{ {cells[0], target, {target, {0}, {0}, {0}}} };
  projected.carried_cells->captures = source_capture;
  auto result = BuildPhasedExpressionForest(graph, plan, frame.parameters, owner, projected,
      {}, {}, RecoveryMode::kCompleteOnly, constants.names);
  Check(std::holds_alternative<ExpressionForest>(result));
  const auto& forest = Checked<ExpressionForest>(result);
  unsigned stores = 0;
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation)) continue;
    ++stores;
    auto expression = *forest.operations[i];
    const auto expected_result = i < plan.assignment_consumers.size() && plan.assignment_consumers[i];
    Check(!expected_result);
    const auto& write = Checked<AssignmentExpr>(forest.expressions[expression.value].expression);
    Check(Checked<SymbolTarget>(write.target).symbol == forest.bindings.cells[cells[0].value]);
    const auto& wrapper = Checked<ObjectExpr>(forest.expressions[write.value.value].expression);
    Check(wrapper.kind == AggregateKind::kArray && wrapper.properties.count == 1 &&
        forest.properties[wrapper.properties.first].key == value_key);
    const auto& payload = forest.expressions[forest.properties[wrapper.properties.first].value.value];
    const auto operand = Checked<ValueId>(graph.uses[graph.ops[i].first_use.value].operand);
    Check(Checked<SymbolExpr>(payload.expression).symbol == Checked<SymbolId>(forest.bindings.values[operand.value]));
  }
  Check(stores == 1);
  const auto regions = Checked<ExceptionPlan>(BuildExceptionPlan(body, graph, input));
  const auto control = Checked<ExceptionControl>(BuildExceptionControl(body, graph, input, regions));
  const ExceptionTreeInput exceptions{body, input, regions, control};
  FunctionSyntax syntax{};
  syntax.owner = owner;
  syntax.method = method;
  syntax.callable = CallableKind::kArrow;
  syntax.strictness = Strictness::kStrict;
  syntax.names = constants.names;
  syntax.texts = constants.texts;
  syntax.parameters.resize(frame.parameters);
  syntax.captures.push_back({cells[0], target, capture_name});
  const auto draft = CheckedTree(
      BuildExceptionFunctionDraft(graph, exceptions, plan, syntax, projected));
  const auto& original = *draft.flow->original;
  for (const auto& pair : guarded.reads) {
    const auto& read = *original.carried_accesses[pair.read.value];
    const auto& guard = *original.carried_accesses[pair.guard.value];
    Check(read.kind == OriginalCarriedAccessKind::kLoad && guard.kind == OriginalCarriedAccessKind::kGuard &&
        guard.load == pair.read && guard.expression == read.expression && guard.name &&
        *guard.name->spelling == u"value");
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    if (!std::holds_alternative<ValueLexicalStore>(graph.ops[i].operation)) continue;
    const auto& carried = *original.carried_accesses[i];
    Check(carried.kind == OriginalCarriedAccessKind::kStore && original.cells->references[i] &&
        original.cells->references[i]->expression == carried.expression);
    const auto& write = Checked<AssignmentExpr>(draft.tree.expressions[carried.expression.value].expression);
    const auto& wrapper = Checked<ObjectExpr>(draft.tree.expressions[write.value.value].expression);
    auto forged = draft.tree;
    forged.properties[wrapper.properties.first].name_setting = analysis::PropertyNameSetting::kPropertyKey;
    Check(std::holds_alternative<TreeSemanticError>(
        VerifyExceptionTreeSemantics(graph, exceptions, plan, forged, projected)));
  }
}

void WritableAbc(const char* path) {
  using namespace analysis;
  auto file = Checked<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = Checked<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = Checked<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = Checked<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  std::size_t checked_writers = 0;
  for (const auto& method : index.methods) {
    if (!method.code) continue;
    const auto call = Checked<abc::CallType>(abc::ReadCallType(*file, header, index, method.annotations));
    const auto frame = Checked<abc::FrameLayout>(abc::BuildFrameLayout(
        method.code->registers, method.code->arguments, abc::DecodeCallFlags(call.value)));
    const auto body = Checked<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method.code));
    bool allocated = false, writes = false;
    for (const auto& instruction : body.instructions) {
      const auto lifted = LiftLexicalInstruction(instruction.decoded, frame.registers);
      allocated |= std::holds_alternative<PushEnvironment>(lifted);
      writes |= std::holds_alternative<LexicalStore>(lifted);
    }
    // Fixture callback has an outer mutable slot and no local environment.
    if (allocated || !writes) continue;
    ++checked_writers;
    WritableChild(*file, header, index, method.offset, frame, body);
  }
  Check(checked_writers == 1);
}

void ObservedAssignment() {
  using namespace analysis;
  const auto op = [](abc::Opcode opcode) { return static_cast<std::uint8_t>(opcode); };
  const auto body = test::Body({op(abc::Opcode::kLDA_V8), 0, op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),
      0, op(abc::Opcode::kRETURN)});
  const auto frame = Checked<abc::FrameLayout>(abc::BuildFrameLayout(0, 1, {}));
  RouteInputIdentity identity;
  identity.profile = abc::ProfileId::kDynamic1301;
  const auto input = Checked<FunctionInput>(FunctionInput::Build(identity, {300}, {100},
      body, frame, InputCaptureMode::kConditional));
  const auto values = Checked<FunctionValues>(BuildFunctionValues(input, body, frame));
  const auto& graph = values.graph;
  const auto plan = Checked<EvaluationPlan>(BuildEvaluationPlan(graph, {}, IncomingCells::kConditional));
  Check(std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, plan)));
  const auto store = std::find_if(graph.ops.begin(), graph.ops.end(),
      [](const auto& op) { return std::holds_alternative<ValueLexicalStore>(op.operation); });
  Check(store != graph.ops.end());
  const auto id = static_cast<std::size_t>(store - graph.ops.begin());
  Check(id < plan.assignment_consumers.size() && plan.assignment_consumers[id]);
  const CellId cells[]{*plan.cells->cells.operations[id]};
  constexpr FunctionOwnerId owner{1};
  const std::u16string names[]{u"0", u"carrier"};
  std::vector<ExpressionConstant> constants(graph.ops.size());
  ExpressionConstants view{constants, std::size(names)};
  view.carried_cells = CarriedExpressionCells{owner, graph.revision, graph.cfg_revision, cells, {0}};
  const CapturedSymbol target{{0}, {0}};
  const CarriedCapture capture[]{ {cells[0], target, {target, {0}, {0}, {0}}} };
  view.carried_cells->captures = capture;
  const auto forest = Checked<ExpressionForest>(BuildExpressionForest(graph, plan, frame.parameters,
      owner, view, {}, {}, RecoveryMode::kCompleteOnly, names));
  const auto consumer = Checked<OpId>(graph.uses[plan.assignment_consumers[id]->value].owner);
  const auto result = *forest.operations[id];
  Check(forest.operations[consumer.value] == result);
  const auto& projection = Checked<MemberExpr>(forest.expressions[result.value].expression);
  const auto& assignment = Checked<AssignmentExpr>(forest.expressions[projection.base.value].expression);
  Check(projection.key == MemberKey{NameId{0}} &&
      Checked<SymbolTarget>(assignment.target).symbol == forest.bindings.cells[cells[0].value]);
  const auto& wrapped = Checked<ObjectExpr>(forest.expressions[assignment.value.value].expression);
  Check(wrapped.kind == AggregateKind::kArray && wrapped.properties.count == 1);
  const auto& property = forest.properties[wrapped.properties.first];
  const auto operand = Checked<ValueId>(graph.uses[store->first_use.value].operand);
  Check(Checked<SymbolExpr>(forest.expressions[property.value.value].expression).symbol ==
      Checked<SymbolId>(forest.bindings.values[operand.value]));
  const auto control = Checked<ControlPlan>(BuildControlPlan(graph));
  FunctionSyntax syntax{};
  syntax.owner = owner;
  syntax.callable = CallableKind::kFunction;
  syntax.strictness = Strictness::kStrict;
  syntax.names = {u"0", u"carrier"};
  syntax.parameters.resize(frame.parameters);
  syntax.captures.push_back({cells[0], target, {1}});
  const auto built = CheckedTree(BuildFunctionTree(graph, control, plan, syntax, view));
  const auto& original = *built.flow->original;
  const auto& carried = *original.carried_accesses[id];
  const auto& store_site = *original.cells->references[id];
  const auto& projected_result = Checked<MemberExpr>(built.tree.expressions[carried.expression.value].expression);
  Check(carried.kind == OriginalCarriedAccessKind::kStore && projected_result.base == store_site.expression);
  auto forged = built.tree;
  auto& projected = Checked<MemberExpr>(forged.expressions[carried.expression.value].expression);
  projected.key = NameId{1};
  Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(graph, control, plan, forged, view)));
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
  if (argc == 3 && std::string_view(argv[1]) == "--writable-abc") { WritableAbc(argv[2]); return 0; }
  if (argc == 2) { std::cout << Emit(argv[1]); return 0; }
  Guard();
  Store();
  ObservedAssignment();
}
