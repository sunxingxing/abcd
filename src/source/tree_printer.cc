// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "dynamic_async.h"
#include "predicate_projection.h"
#ifdef ABCD_TRACE_EXIT_RECOVERY
#include <cstdio>
#endif
#include "../phase_arena.h"
#include "static_elements.h"
#include "record_close_frames.h"
#include "sendable_class.h"
#include "concurrent_references.h"
#include "concurrent_print.h"
#include "concurrent_tree.h"
#include "tree_print_trace.h"
#include "script_scope.h"
#include "module_reads.h"
#include "source_variables.h"
#include "generator_invocation_syntax.h"
#include "regexp_literal.h"
#include "template_literal.h"
#include "tail_completion.h"
#include "discarded_read.h"
#include "class_names.h"
#include "constructor_spelling.h"
#include "enum_declaration.h"
#include "class_stack.h"
#include "../analysis/register_value_rule.h"
#include "nullish_syntax.h"
#include "loop_syntax.h"
#include "binding_initializer.h"
#include "parameter_syntax.h"
#include "expression_children.h"
#include "statement_children.h"
#include "statement_expressions.h"
#include "abcd/source/tree_printer.h"
#include "abcd/source/module_enclosure.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <ostream>
#include <sstream>
#include <utility>
#include <stdexcept>

#include "abcd/source/scalar_expression.h"
#include "abcd/abc/module_specifier.h"
#include "abcd/source/string_literal.h"
#include "tree_print_tokens.h"
#include "grouping_plan.h"
#include "tree_globals.h"
#include "family_print.h"
#include "prepared_family.h"
#include "class_tree.h"
#include "family_enclosure.h"
#include "family_route_failure.h"
#include "class_tree_context.h"
#include "tree_checks.h"
#include "lexical_super.h"
#include "switch_syntax.h"
#include "member_key.h"
#include "class_identifier.h"
#include "module_default_export.h"
#include "module_store_plan.h"
#include "instance_initialization.h"

namespace abcd::source {
namespace {
using Error = TreePrintError;
template<class T, class Append>
void WriteNumericText(T value, Append&& append) {
  // General to_chars produces a shortest round-tripping representation.
  constexpr std::size_t kNumericBuffer = std::numeric_limits<double>::max_digits10 +
      std::numeric_limits<int>::digits10 + 8;
  std::array<char, kNumericBuffer> buffer{};
  const auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  if (converted.ec != std::errc{}) throw Error::kInvalidLiteral;
  append(std::string_view(buffer.data(), converted.ptr - buffer.data()));
}
template<class Append>
void WriteIntegerLiteral(std::int32_t value, Append&& append) {
  if (value < 0) append("(");
  WriteNumericText(value, append);
  if (value < 0) append(")");
}
template<class Append>
void WriteNumberLiteral(std::uint64_t bits, Append&& append) {
  const double number = std::bit_cast<double>(bits);
  if (std::isnan(number)) {
    // Source exposes native NaN. Private tags never acquire a Number premise.
    if (bits != std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN()) &&
        !analysis::detail::FloatNumberKinds({bits}).IsNumber())
      throw Error::kInvalidLiteral;
    append("(0 / 0)");
  } else if (std::isinf(number)) {
    append(std::signbit(number) ? "(-1 / 0)" : "(1 / 0)");
  } else {
    if (std::signbit(number)) append("(");
    WriteNumericText(number, append);
    if (std::signbit(number)) append(")");
  }
}
template<class Append>
void WriteSendablePrimitiveTypes(abc::SendableTypeMask mask, bool first, Append&& append) {
  constexpr std::array<std::pair<abc::SendableFieldType, std::string_view>, 6> types{{
      {abc::SendableFieldType::kNumber, "number"}, {abc::SendableFieldType::kString, "string"},
      {abc::SendableFieldType::kBoolean, "boolean"}, {abc::SendableFieldType::kBigInt, "bigint"},
      {abc::SendableFieldType::kNull, "null"}, {abc::SendableFieldType::kUndefined, "undefined"}}};
  for (const auto& [bit, name] : types) {
    if (!(mask.bits & static_cast<unsigned>(bit))) continue;
    if (!first) append(" | ");
    first = false;
    append(name);
  }
}
template<class Append>
void WriteSendableStorageNamespace(std::size_t suffix, Append&& append) {
  std::array<char, std::numeric_limits<std::size_t>::digits10 + 1> digits;
  const auto result = std::to_chars(digits.data(), digits.data() + digits.size(), suffix);
  if (result.ec != std::errc{}) throw Error::kUnsupportedContext;
  append(kSendableStorageNamespace);
  append(std::string_view(digits.data(), result.ptr - digits.data()));
}
template<class Append>
void WriteErasedSendableGenericType(const ClassNames* names, Append&& append) {
  if (!names || !names->sendable_storage_namespace) throw Error::kUnsupportedContext;
  WriteSendableStorageNamespace(*names->sendable_storage_namespace, append);
  append(".Generic");
}
// Keep the field mask even when the destination binds the name ESObject.
// The planned alias is unqualified so the frontend still emits TYPE_REF.
template<class Append>
void WriteSendableReferenceType(abc::SendableTypeMask mask, bool& first,
    std::optional<std::size_t> alias, Append&& append) {
  if (!ReferenceSendableType(mask)) return;
  if (!first) append(" | ");
  first = false;
  if (alias) WriteSendableStorageNamespace(*alias, append);
  else append(kSendableReferenceName);
}

enum class ClassPrintForm { kExpression, kInferredExpression, kNamedExpression, kBareNamedExpression, kDeclaration, kDerivedBody };
class TreePrinter;
std::variant<PrintedClassTree, TreePrintFailure, FamilyPrepareFailure> PrintClassPart(
    const ClassTree&, std::ostream&,
    const GlobalScope*, std::size_t, ClassPrintForm, const ClassCaptureDestination* = nullptr,
    const ClassNames* = nullptr, TreePrinter* = nullptr, ConcurrentReferenceProof* = nullptr, HostOperationSet* = nullptr);
struct DerivedClassBody { std::shared_ptr<const ClassTree> definition; ExprId expression; ClassPrintForm form; bool grouped; };
struct EndExpression { ExprId id; };
struct DispatchLabel {
  ExprId test;
  std::size_t depth;
  bool first;
  bool list_item;
  bool selector_on_right = false;
  std::optional<StmtId> terminal_default = {};
};
struct ProjectedExpression { ExprId id; std::size_t begin, end; GeneratedExtent extent = GeneratedExtent::kSpan; std::optional<ExprId> retained; };
struct ProjectElidedOperands { ExprId expression, retained; };
enum class FunctionNameForm : std::uint8_t { kWrapped, kInferred, kExplicit };
struct NoInferredName {};
struct DefaultInferredName {};
struct PrivateFieldInferredName {};
struct PropertyInferredName { NameId key; };
struct ComputedPropertyInferredName { analysis::PropertyNameSetting setting; };
using NameContext = std::variant<NoInferredName, NameId, DefaultInferredName, PropertyInferredName,
    ComputedPropertyInferredName, PrivateFieldInferredName>;
using PrivateFieldOwner = std::pair<abc::EntityOffset, abc::CodeOffset>;
NameContext PropertyNameContext(const DataProperty& property, AggregateKind kind) {
  if (property.key_coercion == PropertyKeyCoercion::kPortableAfterValue) return {};
  if (property.computed_key) return ComputedPropertyInferredName{property.name_setting};
  if (kind != AggregateKind::kObject || !property.key) return {};
  if (property.name_setting == analysis::PropertyNameSetting::kPropertyKey)
    return PropertyInferredName{*property.key};
  return *property.key;
}
enum class ExpressionObservation : std::uint8_t { kValue, kTruthiness, kDiscarded };
struct ExpressionOperand {
  ExprId id;
  TreeOperatorContext context;
  NameContext inferred_name = {};
  ExpressionObservation observation = ExpressionObservation::kValue;
  bool value_result = false;
  bool statement_start = false;
  bool module_specifier = false;
  MemberInstallation installation = MemberInstallation::kNone;
};
// Composition of language Boolean results, not a bytecode recovery pattern.
// Keep the original parent grammar until a remaining conversion is emitted.
struct BooleanOperand { ExpressionOperand expression; bool inverted; };
struct NullishValue {
  NullishRoot root;
  ExpressionObservation observation;
  bool statement_start = false;
  InOperatorGrammar in = InOperatorGrammar::kAllowed;
};
struct NullishEffects { NullishEffectId id; bool trailing_separator = true; bool elided = false; };
struct QuotedKey { NameId name; };
// `statement_start`: this spine opens an ExpressionStatement; only its
// leftmost base can trigger ECMA-262 statement-start lookahead hazards.
struct PostfixSpine {
  ExprId expression, access, base;
  std::optional<NullishEffectId> effects;
  std::optional<ExprId> guarded_prefix;
  bool statement_start = false;
};
struct StagedMemberReference { ExprId expression; };
enum class BlockForm : std::uint8_t { kBraced, kList, kElseIf, kSuffix, kDecisionArm, kDecisionSuffix };
struct Statement {
  StmtId id;
  std::size_t depth;
  BlockForm block = BlockForm::kBraced;
  bool list_item = false;
  bool predicate_cases = false;
  // One past this item in its owning list. Zero for non-list routes.
  std::uint32_t after = 0;
};
struct EndStatement { StmtId id; };
struct EndMovedSuffix { StmtId parent; std::size_t depth; };
struct PrintReceiverContinuation { Statement statement; ExprId expression; std::optional<SymbolId> binding = {}; };
struct PrintedReceiver { std::size_t owner; ExprId expression; std::optional<SymbolId> binding; bool used = false; };
struct EndReceiverContinuation { std::optional<PrintedReceiver> previous; };
// top: the piece fills a whole for/while slot (a full Expression context);
// its own outer grouping is then redundant.
struct LoopHeader {
  StmtId id;
  std::optional<StmtId> retained;
  bool discarded = false;
  bool top = false;
  InOperatorGrammar in = InOperatorGrammar::kAllowed;
};
struct LoopHeaderCursor { StmtId block; std::uint32_t index; std::uint32_t count; std::optional<StmtId> retained; bool discarded = false; bool top = false; bool multiline = false; };
struct LoopTransitionEnd { StmtId block; std::uint32_t first; };
// Prefix effects live in the enclosing statement list. Only the remaining
// header items are subject to the for initializer's Expression[~In] grammar.
struct LoopInitializerCursor {
  std::uint32_t index;
  std::uint32_t end;
  bool emitted = false;
  std::optional<std::size_t> prefix_depth = {};
  bool multiline = false;
};
struct LoopDeclarationCursor { std::uint32_t index; std::uint32_t end; bool emitted = false; bool multiline = false; };
struct LoopKeyword { std::optional<LabelId> label; };
struct ElideStatement { StmtId id; std::optional<ExprId> retained = {}; };
struct LoopBody { StmtId block; LoopConditionSyntax syntax; std::size_t depth; };
struct BlockCursor {
  StmtId id;
  std::uint32_t index;
  std::size_t depth;
  BlockForm form = BlockForm::kBraced;
  bool predicate_cases = false;
};
struct Indent { std::size_t depth; };
struct PropertyKey { MemberKey key; bool optional = false; };
struct PrivateFieldName {
  std::uint16_t ordinal;
  analysis::PrivateMemberKind kind = analysis::PrivateMemberKind::kField;
};
struct SymbolName { SymbolId id; };
struct FrameMarkerValue { bool marked; };
struct ClassSnapshotWrite {
  SymbolId symbol;
  std::u16string_view name;
  std::optional<DeclarationKind> declaration;
  std::size_t depth;
};
struct ArrayRestCursor { const ArrayPatternSurface* pattern; };
struct ArrayPatternCursor { const ArrayPatternSurface* pattern; std::uint32_t index; };
struct ArrayPatternFallback { const TreeLiteral* value; };
struct ObjectRestCursor { const ObjectRestSurface* pattern; std::uint32_t index; };
struct TemplateChunk { ExprId object; std::uint32_t index; };
struct TemplateStart { ExprId object; };
struct GuardedArguments {
  ArgumentRange range;
  std::optional<NullishEffectId> effects;
  std::optional<ExprId> prefix;
  bool mark_activation = false;
};
struct PrintGuardedCompletion { GuardedCallCompletion completion; std::size_t depth; };
struct StagedOptionalArgument { ExprId prefix, argument; };
struct ArgumentCursor { ArgumentRange range; std::uint32_t index; };
struct JoinedOptionalSpine { JoinedOptionalInvocation invocation; bool statement_start; };
struct ArrayArgumentCursor { ExprId array; };
struct ArrayCommas { std::uint64_t count; };
struct SnapshotCursor { ArgumentRange range; std::uint32_t index; };
struct ObjectCursor {
  PropertyRange range;
  std::uint32_t index;
  AggregateKind kind = AggregateKind::kObject;
  bool multiline = false;
};
struct EndProperty { PropertyId id; };
// method: object-literal method shorthand; the object cursor already printed
// any async/generator prefix and the key in the creating function's context.
enum class ObjectMethodForm : std::uint8_t { kNone, kShorthand, kNamedValue, kInstalledValue };
struct BeginFunction {
  bool grouped = true;
  std::optional<std::u16string_view> declaration;
  ObjectMethodForm method = ObjectMethodForm::kNone;
};
struct EndFunction { bool grouped = true; ObjectMethodForm method = ObjectMethodForm::kNone; };
struct EndStaticField { std::size_t depth; };
struct BeginGeneratorMethodBody {};
struct BeginGeneratorContinuation { std::size_t depth; };
struct EndGeneratorMethodBody {};
struct ParameterCursor { std::uint32_t index; };
struct EndParameter { std::uint32_t index; };
using PrintAction = std::variant<TemplateStart, TemplateChunk, std::string_view, ExprId, EndExpression, DispatchLabel, ProjectedExpression, ProjectElidedOperands, ExpressionOperand, BooleanOperand, PostfixSpine, StagedMemberReference, NullishValue, NullishExpressionPrefix, NullishEffects, QuotedKey, ClassSnapshotWrite,
    Statement, EndStatement, EndMovedSuffix, PrintReceiverContinuation, EndReceiverContinuation, BlockCursor, Indent, PropertyKey, PrivateFieldName, SymbolName, FrameMarkerValue, ArgumentCursor, JoinedOptionalSpine, GuardedArguments, PrintGuardedCompletion, StagedOptionalArgument,
    ObjectCursor, ObjectRestCursor, ArrayRestCursor, ArrayPatternCursor, ArrayPatternFallback, EndProperty, BeginFunction, EndFunction, BeginGeneratorMethodBody,
    BeginGeneratorContinuation, EndGeneratorMethodBody, EndStaticField,
    ParameterCursor, EndParameter, SnapshotCursor, DerivedClassBody, ArrayArgumentCursor, ArrayCommas, LoopHeader, LoopHeaderCursor, ElideStatement, LoopBody, LoopTransitionEnd, LoopInitializerCursor, LoopDeclarationCursor, LoopKeyword, BlockBoundary>;
struct OwnedAction { std::size_t owner; std::size_t depth; PrintAction action; };
struct LocatedAnchor { BlockBoundary boundary; AnchorId id; };
struct OwnerTree { FunctionOwnerId owner; std::size_t member; };
// Indexed by the original family ordinal, independent of sorted owner lookup.
// Only the emitted ranges and extents escape the printer.
struct PrintMember {
  explicit PrintMember(PhaseArena& scratch) : locations(&scratch) {}
  std::pmr::vector<LocatedAnchor> locations;
  const SourceVariables* borrowed = nullptr;
  FunctionNameForm name = FunctionNameForm::kWrapped;
  bool printed = false;
  bool detached_home = false;
  bool installation_warning = false;
};

class TreePrinter {
 public:
  TreePrinter(const FunctionTree& tree, std::ostream& output, const GlobalScope* scope,
              const OriginalFlow* original = nullptr, ConcurrentReferenceProof* concurrent = nullptr,
              const ClassNames* prepared = nullptr)
      : tree_(&tree), original_(original), output_(&output), scope_(scope), inherited_concurrent_(concurrent), enclosing_names_(prepared) {}
  TreePrinter(const VerifiedFunction& function, std::ostream& output, const GlobalScope* scope,
              std::span<const std::uint16_t> private_fields = {})
      : function_(&function), tree_(&function.Tree()), output_(&output),
        scope_(scope), private_fields_(private_fields) {}
  TreePrinter(const ConstructedFamily& family, std::ostream& output, const ClassTreeContext* member,
              const GlobalScope* scope, const ClassNames* prepared = nullptr, const ClassKeyWriter* key = nullptr,
              ConcurrentReferenceProof* concurrent = nullptr, const PrivateFieldPrintScope* private_scope = nullptr)
      : family_(&family), class_root_(member), class_key_(key), output_(&output), scope_(scope), private_scope_(private_scope),
        inherited_concurrent_(concurrent), enclosing_names_(prepared) {}
  // The input tree still owns the call as an ordinary effect statement.
  // Transfer it only if the exact post-creation statement can be consumed
  // by the matching single accessor in the original installation order.
  ExprId AccessorCallKey(const ClassTree& definition, const MemberDefinitionSite& site,
      ExprId creation, std::size_t ordinal) {
    const auto& tree = Tree();
    const auto* flow = Original();
    const auto* accessor = std::get_if<AccessorDefinition>(&site.members);
    if (!ProgramBody() || tree.identity.contract != SourceContract::kLanguageSourceV10 ||
        !flow || !flow->phases.empty() || !site.prototype || !accessor ||
        accessor->getter.has_value() == accessor->setter.has_value() ||
        definition.sendable || definition.class_self || definition.initializer_site ||
        definition.operation != site.creation ||
        site.creation.value >= flow->operations.size()) throw Error::kUnsupportedContext;
    const auto& owner = flow->operations[site.creation.value];
    const auto key = std::get<ComputedMemberKey>(site.key).use;
    if (key.value >= flow->uses.size() || !owner.statement || owner.expression != creation ||
        owner.statement->value >= tree.statements.size()) throw Error::kUnsupportedContext;
    const auto* root = std::get_if<ExpressionStmt>(&tree.statements[owner.statement->value].statement);
    const auto* store = root ? std::get_if<AssignmentExpr>(&tree.expressions[root->expression.value].expression) : nullptr;
    if (!store || store->value != creation || !std::holds_alternative<SymbolTarget>(store->target))
      throw Error::kUnsupportedContext;
    const auto& use = flow->uses[key.value];
    const auto* value = std::get_if<analysis::ValueId>(&use.operand);
    if (use.owner != decltype(use.owner){site.definition} || use.role != analysis::OperandRole::kKey ||
        use.previous || use.next || !value || value->value >= flow->values.size()) throw Error::kUnsupportedContext;
    const auto* result = std::get_if<analysis::OpResult>(&flow->values[value->value].origin);
    if (!result || result->op.value >= flow->operations.size()) throw Error::kUnsupportedContext;
    const auto& call = flow->operations[result->op.value];
    if (!call.statement || !call.expression || call.block != owner.block || call.result != *value ||
        call.intrinsic_expression != call.expression || call.result_expression != call.expression ||
        call.statement->value >= tree.statements.size() || call.expression->value >= tree.expressions.size())
      throw Error::kUnsupportedContext;
    const auto* statement = std::get_if<ExpressionStmt>(&tree.statements[call.statement->value].statement);
    const auto* invocation = std::get_if<ExplicitReceiverCallExpr>(&tree.expressions[call.expression->value].expression);
    if (const auto* direct = std::get_if<CallExpr>(&tree.expressions[call.expression->value].expression)) {
      if (!statement || statement->expression != *call.expression || direct->reference != CallReference::kValue ||
          direct->array_arguments || direct->arguments.first > tree.arguments.size() ||
          direct->arguments.count > tree.arguments.size() - direct->arguments.first) throw Error::kUnsupportedContext;
      const auto* callee = std::get_if<SymbolExpr>(&tree.expressions[direct->callee.value].expression);
      if (!callee || tree.symbols[callee->symbol.value].kind != BindingKind::kModule ||
          callee->loading != analysis::ModuleLoading::kOrdinary ||
          callee->domain != analysis::ModuleDomain::kOrdinary) throw Error::kUnsupportedContext;
      const auto storage = Initializers().Storage(callee->symbol);
      if (Names().BindingName(tree.names[tree.symbols[storage.value].name.value]) == definition.name)
        throw Error::kUnsupportedContext;
      // Only a verified module call may evaluate its own fresh constant array
      // here. No member lookup, spread, free read or deferred argument.
      for (auto id : std::span{tree.arguments}.subspan(direct->arguments.first, direct->arguments.count)) {
        const auto& argument = tree.expressions[id.value].expression;
        if (std::holds_alternative<TreeLiteral>(argument)) continue;
        if (const auto* array = std::get_if<ArrayExpr>(&argument)) {
          if (array->elements.count != array->buffered) throw Error::kUnsupportedContext;
          for (auto element : std::span{tree.arguments}.subspan(array->elements.first, array->elements.count)) {
            const auto* part = std::get_if<ArrayElement>(&tree.expressions[element.value].expression);
            const auto* value = part ? std::get_if<ArrayValueElement>(&part->element) : nullptr;
            if (!value || !std::holds_alternative<TreeLiteral>(tree.expressions[value->value.value].expression))
              throw Error::kUnsupportedContext;
          }
        } else if (const auto* object = std::get_if<ObjectExpr>(&argument)) {
          if (object->kind != AggregateKind::kArray || object->properties.count != object->buffered)
            throw Error::kUnsupportedContext;
          for (auto& prop : std::span{tree.properties}.subspan(object->properties.first, object->properties.count))
            if (!std::holds_alternative<TreeLiteral>(tree.expressions[prop.value.value].expression))
              throw Error::kUnsupportedContext;
        } else throw Error::kUnsupportedContext;
      }
    } else {
      if (!statement || statement->expression != *call.expression || !invocation ||
          invocation->surface != ReceiverCallSurface::kHost ||
          invocation->arguments.first > tree.arguments.size() ||
          invocation->arguments.count > tree.arguments.size() - invocation->arguments.first)
        throw Error::kUnsupportedContext;
      // No property replay, fresh allocation, class-name shadow or deferred
      // argument evaluation is authorized by the print projection.
      const auto helper = ResolveHostOperation(scope_, HostOperation::kCallReceiver);
      if (!helper || *helper == definition.name) throw Error::kUnsupportedContext;
      for (auto expr : {invocation->callee, invocation->receiver}) {
        const auto* symbol = std::get_if<SymbolExpr>(&tree.expressions[expr.value].expression);
        if (!symbol) throw Error::kUnsupportedContext;
        const auto storage = Initializers().Storage(symbol->symbol);
        if (Names().BindingName(tree.names[tree.symbols[storage.value].name.value]) == definition.name)
          throw Error::kUnsupportedContext;
      }
      for (auto id : std::span{tree.arguments}.subspan(invocation->arguments.first, invocation->arguments.count))
        if (!std::holds_alternative<TreeLiteral>(tree.expressions[id.value].expression)) throw Error::kUnsupportedContext;
    }
    const auto* body = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
    if (!body) throw Error::kUnsupportedContext;
    const auto children = std::span{tree.children}.subspan(body->first_child, body->child_count);
    if (accessor_positions_.empty()) {
      accessor_positions_.resize(tree.statements.size(), children.size());
      for (std::size_t i = 0; i < children.size(); ++i) accessor_positions_[children[i].value] = i;
      accessor_calls_.resize(tree.statements.size());
    }
    const auto start = accessor_positions_[owner.statement->value];
    if (start >= children.size() || ordinal >= children.size() - start - 1 ||
        children[start + 1 + ordinal] != *call.statement || accessor_calls_[call.statement->value])
      throw Error::kUnsupportedContext;
    accessor_calls_[call.statement->value] = *call.expression;
    ++pending_accessor_calls_;
    return *call.expression;
  }
  std::size_t PrintClassKey(ExprId expression, std::size_t offset, bool invoked = false) {
    if (!cached_class_keys_.empty()) {
      if (cached_class_index_ >= cached_class_keys_.size() || cached_class_keys_[cached_class_index_] != expression)
        throw Error::kUnsupportedContext;
      const auto start = written_;
      Append("["); GeneratorMethodName("classKeys"); Append("["); Numeric(++cached_class_index_); Append("]]");
      const auto bytes = written_ - start;
      written_ = start;
      return bytes;
    }
    const auto& node = Tree().expressions[expression.value].expression;
    const auto* key = std::get_if<UnaryExpr>(&node);
    if ((!invoked && (key ? key->operation != TreeUnary::kClassKey : !std::holds_alternative<SymbolExpr>(node))) || offset > std::numeric_limits<std::size_t>::max() - written_)
      throw Error::kUnsupportedContext;
    const auto saved_written = written_;
    const auto saved_owner = current_, saved_depth = depth_;
    const auto start = written_ + offset;
    written_ = start;
    const auto pending = actions_.size();
    if (key) BeginExpression(expression);
    else if (invoked) {
      Result().approximate = true;
      Append("/* APPROXIMATE: native syntax infers an accessor name the bytecode did not request. Key calls and "
             "coercion may observe different class initialization timing on re-entry or throw. */ ");
    } else {
      Result().approximate = true;
      Append("/* APPROXIMATE: using the encoded callable as key. Original key expression unknown. */ ");
    }
    Append("[");
    Push(std::string_view("]"));
    Push(ExpressionOperand{key ? key->operand : expression, {ExpressionGrammar::kAssignmentValue}});
    Drain(pending);
    const auto result = written_ - start;
    written_ = saved_written;
    current_ = saved_owner;
    depth_ = saved_depth;
    return result;
  }
  std::string ClassKeyComment(ExprId expression, std::size_t offset) {
    // Only partial drafts need a buffer. Preserve byte positions while
    // preventing nested syntax from terminating the diagnostic line.
    std::ostringstream buffer;
    struct RestoreOutput {
      std::ostream*& stream;
      std::ostream* original;
      ~RestoreOutput() { stream = original; }
    } restore{output_, output_};
    output_ = &buffer;
    const auto bytes = PrintClassKey(expression, offset);
    auto text = std::move(buffer).str();
    if (text.size() != bytes) throw Error::kUnsupportedContext;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '\r' || text[i] == '\n') text[i] = ' ';
      else if (text[i] == '\xe2' && i + 2 < text.size() && text[i + 1] == '\x80' &&
               (text[i + 2] == '\xa8' || text[i + 2] == '\xa9')) {
        text[i] = text[i + 1] = text[i + 2] = ' ';
        i += 2;
      }
    }
    return text;
  }
  PrintedFunction Print() {
    const auto* member = function_->ClassContext();
    const bool constructor = member && member->Constructor();
    const auto* method_template = member ? member->TemplateSite() : nullptr;
    const bool async_template = method_template && Tree().callable == CallableKind::kAsyncMethod;
    const bool native_generator = !private_fields_.empty() && Tree().callable == CallableKind::kGeneratorMethod;
    const bool raw_generator = Tree().generator_invocation_end && !IsGeneratorCallable(Tree().callable);
    if (!member || (private_fields_.empty() && !method_template ? !function_->ClassCreation() : !member->PrivateFieldOwner()) ||
        (!native_generator && !async_template && Tree().callable != (constructor ? CallableKind::kBaseConstructor : CallableKind::kMethod)) ||
        Tree().strictness != Strictness::kStrict || Tree().self ||
        (!method_template && private_fields_.empty() && (Tree().capture_scope || !Tree().captures.empty())))
      throw Error::kUnsupportedContext;
    if (raw_generator) {
      if (private_fields_.empty() || !member->MayHavePrivateGeneratorBody() || !Original())
        throw Error::kUnsupportedContext;
      class_root_ = member;
    }
    const auto private_owner = member->PrivateFieldOwner();
    // Standalone printing has no verified family/child lookup. Reject before
    // writing the header, never leave a partial fake function body behind.
    for (const auto& expression : Tree().expressions) {
      if (raw_generator) {
        generator_method_receiver_ |= std::holds_alternative<ThisExpr>(expression.expression);
        generator_method_arguments_ |= std::holds_alternative<ArgumentSnapshotExpr>(expression.expression);
      }
      if (const auto* field = std::get_if<PrivateFieldExpr>(&expression.expression)) {
        if (field->field.kind == analysis::PrivateMemberKind::kInstanceMethod &&
            field->action != analysis::PrivateFieldAction::kRead)
          throw Error::kUnsupportedContext;
        if (private_fields_.empty() || private_owner != std::pair{field->field.creator, field->field.creation})
          throw Error::kUnsupportedContext;
        if (!std::ranges::binary_search(private_fields_, field->field.ordinal,
            [&](auto left, auto right) { return left < right; }))
          throw Error::kUnsupportedContext;
      }
      if (std::holds_alternative<FunctionExpr>(expression.expression)) throw Error::kUnsupportedContext;
      if (std::holds_alternative<RealmObjectExpr>(expression.expression)) RecordRealm();
      if (std::holds_alternative<SymbolConstructorExpr>(expression.expression)) RecordSymbol();
      if (const auto operation = HostOperationOf(expression.expression)) RecordHostOperation(*operation);
      if (const auto* snapshot=std::get_if<ArgumentSnapshotExpr>(&expression.expression)) RecordArgumentSnapshot(snapshot->form);
    }
    Result().identity = Tree().identity;
    Result().owner = Tree().owner;
    Result().method = Tree().method;
    Result().value_revision = Tree().value_revision;
    Result().cfg_revision = Tree().cfg_revision;
    if (!Tree().modules.empty())
      Result().module_binding = PrintedFunction::ModuleBinding{
          *function_->Receipt().record, scope_->module_enclosure->Owner()};
    PreparePositionTables();
    PrepareAnchors();
    if (Variables().array_patterns.needs_discard_bindings || raw_generator ||
        !Nullish().guarded_call_completions.empty()) PrepareClassNames();
    if (constructor) {
      Append("constructor");
    } else {
      switch (member->Placement()) {
        case abc::ClassPlacement::kStatic: Append("static "); break;
        case abc::ClassPlacement::kPrototype: break;
        default: throw Error::kUnsupportedContext;
      }
      AccessorPrefix(member->MemberKind());
      if (async_template) Append("async ");
      if (native_generator) Append("*");
      if (method_template) {
        Append("#method");
        Append(std::to_string(method_template->slot.value));
      } else if (const auto key = member->UnresolvedMemberKey()) {
        if (private_fields_.empty()) throw Error::kUnsupportedContext;
        Append("["); Append(UnresolvedMemberKeyName(*key)); Append("]");
      } else Key(function_->Name());
    }
    Append("(");
    for (std::size_t i = 0; i < Tree().parameters.size(); ++i) {
      const auto& parameter = Tree().parameters[i];
      if (i != 0) Append(", ");
      Result().parameters[i].begin = written_;
      FormalBinding(i);
      if (parameter.initializer) {
        if (parameter.initializer->value >= Tree().expressions.size() ||
            !SupportedParameterInitializer(Tree(), Tree().expressions[parameter.initializer->value].expression))
          throw Error::kUnsupportedContext;
        Append(" = ");
        Push(ExpressionOperand{*parameter.initializer,{ExpressionGrammar::kAssignmentValue}});
        Drain();
      }
      Result().parameters[i].end = written_;
    }
    Append(") ");
    if (raw_generator) {
      if (!Names().private_generator_group) throw Error::kUnsupportedContext;
      Push(EndFunction{});
      Push(BeginGeneratorMethodBody{});
    } else {
      Push(Statement{Tree().body, 0});
    }
    Drain();
    FinalizeNullishRanges();
    for (std::size_t i = 0; !raw_generator && i < Tree().anchors.size(); ++i) {
      if (std::holds_alternative<FunctionExit>(Tree().anchors[i].position))
        Result().anchors[i] = written_;
    }
    Append("\n");
    result_.bytes = written_;
    Result().incomplete = method_template || !private_fields_.empty();
    Result().arkts = method_template || !private_fields_.empty() || NeedsArkSuperKeys();
    return std::move(result_);
  }
  PrintedFunction Direct(bool module = false, bool fields = false, std::size_t indent = 0,
      std::optional<ModuleDefaultExport> default_export = {}, bool instance = false,
      bool initializer_captures = false, const analysis::IndexedSendableLiteral* static_types = nullptr,
      const PrivateFieldPrintScope* private_scope = nullptr) {
    private_scope_ = private_scope;
    default_export_ = default_export;
    instance_fields_ = instance;
    module_body_ = module || fields;
    static_fields_ = fields;
    static_field_types_ = static_types;
    static_type_names_ = enclosing_names_;
    initializer_captures_ = initializer_captures;
    if (Tree().class_scope && !fields) throw Error::kUnsupportedContext;
    if (Tree().callable == CallableKind::kAsyncGenerator && Tree().home_object == HomeObjectBinding::kClass)
      throw Error::kUnsupportedContext;
    Site(TreePrintSite::kStructureVerification);
    CheckStructure();
    if (Tree().callable != CallableKind::kFunction && !IsArrowCallable(Tree().callable) &&
        Tree().callable != CallableKind::kAsyncFunction && Tree().callable != CallableKind::kGenerator &&
        Tree().callable != CallableKind::kAsyncGenerator && !(fields && Tree().callable == CallableKind::kMethod))
      throw Error::kUnsupportedContext;
    if (fields) {
      CheckStaticBody();
      const auto super = VerifyStandaloneSuper(Tree(), Original());
      if (const auto* error = std::get_if<FamilyError>(&super)) {
        if (*error == FamilyError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == FamilyError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kUnsupportedContext;
      }
    }
    if (module) { CheckProgramBody(); CheckDefaultExport(); }
    for (const auto& node : Tree().expressions) {
      if (std::holds_alternative<FunctionExpr>(node.expression)) throw Error::kUnsupportedContext;
      if (std::holds_alternative<RealmObjectExpr>(node.expression)) RecordRealm();
      if (std::holds_alternative<SymbolConstructorExpr>(node.expression)) RecordSymbol();
      if (const auto operation = HostOperationOf(node.expression)) RecordHostOperation(*operation);
      if (const auto* snapshot=std::get_if<ArgumentSnapshotExpr>(&node.expression)) {
        if (fields) throw Error::kUnsupportedContext;
        RecordArgumentSnapshot(snapshot->form);
      }
    }
    Result().identity = Tree().identity; Result().method = Tree().method;
    Result().owner = Tree().owner;
    Result().value_revision = Tree().value_revision; Result().cfg_revision = Tree().cfg_revision;
    Result().fragment = fields ? FunctionFragment::kStaticFields :
        module ? FunctionFragment::kModuleBody : FunctionFragment::kConditionalExpression;
    Result().arkts |= NeedsArkSuperKeys();
    const auto* approximate_frame = FrameApproximation();
    Result().incomplete = !Tree().recovery_issues.empty() ||
        (Tree().conditional_binding_join && !CloseSelection() && !approximate_frame);
    Result().approximate |= approximate_frame != nullptr;
    PreparePositionTables();
    PrepareAnchors();
    PrepareClassNames();
    WriteSendableTypePrelude(module);
    if (fields) PushStaticBody(indent);
    else if (module) PushModuleBody(indent);
    else Push(BeginFunction{});
    Drain();
    if (pending_accessor_calls_) throw Error::kUnsupportedContext;
    FinalizeNullishRanges();
    if (fields) EndStaticBody(indent);
    Append("\n");
    WriteModuleEntryInput();
    Result().bytes = written_;
    return std::move(result_);
  }
  TreePrinter& DelayedFields(bool enabled) {
    delayed_fields_ = enabled;
    return *this;
  }
  void CheckStaticBody() {
    const auto* body = std::get_if<BlockStmt>(&Tree().statements[Tree().body.value].statement);
    if (!body || !body->child_count || !Tree().parameters.empty() ||
        (!Tree().captures.empty() && !Tree().class_scope && !initializer_captures_) ||
        Tree().inferred_name || Tree().self ||
        !Tree().recovery_issues.empty() ||
        Tree().callable != CallableKind::kMethod ||
        Tree().strictness != Strictness::kStrict)
      throw Error::kUnsupportedContext;
    for (std::uint32_t i = 0; i < body->child_count; ++i) {
      const auto id = Tree().children[body->first_child + i];
      if (DiscardedInvocationRead(Tree(), id)) continue;
      const auto& node = Tree().statements[id.value].statement;
      if (i + 1 == body->child_count) {
        const auto* returned = std::get_if<ReturnStmt>(&node);
        if (!returned) throw Error::kUnsupportedContext;
        if (returned->value) {
          const auto* literal = std::get_if<TreeLiteral>(&Tree().expressions[returned->value->value].expression);
          if (!literal || !std::holds_alternative<UndefinedLiteral>(*literal)) throw Error::kUnsupportedContext;
        }
      } else {
        const auto* statement = std::get_if<ExpressionStmt>(&node);
        const auto* field = statement ? std::get_if<FieldDefinitionExpr>(
            &Tree().expressions[statement->expression.value].expression) : nullptr;
        if (!field) static_block_ = true;
      }
    }
    if (static_block_) {
      const auto tail = ImplicitTailCompletion(Tree());
      for (std::size_t s = 0; s < Tree().statements.size(); ++s) {
        if (std::holds_alternative<ReturnStmt>(
                Tree().statements[s].statement) &&
            (!tail || s != tail->statement.value))
          throw Error::kUnsupportedContext;
      }
    }
  }
  bool StaticBody() const { return static_fields_ && (!family_ || current_ == family_->root.value); }
  void PushStaticBody(std::size_t indent) {
    if (static_field_types_) next_static_field_ = static_field_types_->fields.instance_count;
    static_bindings_.resize(Tree().symbols.size());
    if (static_block_) PlanStaticElements();
    if (family_ && !static_sequences_.empty()) PlanStaticReceivers();
    if (static_block_) {
      if (instance_fields_) throw Error::kUnsupportedContext;
      Run(Indent{indent}); Append("static {\n"); static_scope_ = Tree().body;
    }
    Push(Statement{Tree().body, indent + (static_block_ ? 1 : 0)});
  }
  void EndStaticBody(std::size_t indent) {
    if (static_field_types_ && next_static_field_ != static_field_types_->fields.fields.size())
      throw Error::kUnsupportedContext;
    if (!static_block_ && static_scope_) StaticScope({}, indent);
    if (static_block_) { Run(Indent{indent}); Append("}"); }
    for (std::size_t i = 0; i < Tree().anchors.size(); ++i) {
      if (std::holds_alternative<FunctionExit>(Tree().anchors[i].position))
        Result().anchors[i] = written_;
    }
  }
  PrintedFamilyDraft PreparedDraft(std::size_t indent, const FamilyEnclosure& checked) {
    // Only PreparedFamily::PrintDraft supplies this reader proof. All other
    // routes (including module initializers) verify their own destination.
    reader_enclosure_ = &checked;
    return Draft(indent);
  }
  PrintedFamilyDraft Draft(std::size_t indent = 0, bool module = false,
      std::optional<ModuleDefaultExport> default_export = {}, bool script = false, bool fields = false,
      bool instance = false, bool initializer_captures = false,
      const analysis::IndexedSendableLiteral* static_types = nullptr,
      FamilyPositionRetention positions = FamilyPositionRetention::kRetain) {
    default_export_ = default_export;
    script_body_ = script;
    retain_family_positions_ = !script && positions == FamilyPositionRetention::kRetain;
    static_fields_ = fields;
    static_field_types_ = static_types;
    if (static_types) static_type_names_ = enclosing_names_;
    instance_fields_ = instance;
    initializer_captures_ = initializer_captures;
    module_body_ = module || script || fields;
    if (family_->root.value >= family_->members.size() ||
        (fields && family_->parents.size() != family_->members.size())) throw Error::kUnsupportedContext;
    if (class_root_) {
      const auto& root = family_->members[family_->root.value].tree;
      const bool async_generator = root.callable == CallableKind::kAsyncGenerator &&
          root.home_object == HomeObjectBinding::kClass && !root.self &&
          root.invocation == InvocationForm::kDeclared &&
          class_root_->MemberKind() == abc::ClassMethodKind::kOrdinary;
      if ((!async_generator && !IsMethodCallable(root.callable) && root.callable != CallableKind::kBaseConstructor && root.callable != CallableKind::kDerivedConstructor) ||
          root.callable != class_root_->Callable() || root.inferred_name ||
          root.identity != class_root_->Identity() || root.method != class_root_->Target() ||
          (!class_root_->Constructor() && class_root_->Placement() != abc::ClassPlacement::kStatic &&
           class_root_->Placement() != abc::ClassPlacement::kPrototype)) throw Error::kUnsupportedContext;
    }
    TreePrintSiteScope positions_site(TreePrintSite::kPositionTable);
    draft_.members.resize(family_->members.size()); draft_.functions.resize(family_->members.size());
    members_.reserve(family_->members.size());
    owners_.reserve(family_->members.size());
    for (std::size_t i = 0; i < family_->members.size(); ++i) {
      members_.emplace_back(scratch_);
      current_ = i;
      Site(TreePrintSite::kStructureVerification);
      CheckStructure();
      if (family_->members[i].dynamic && i == family_->root.value) {
        // A root plan emits its own closures. It must never be embedded
        // as an ordinary function, a field initializer or a program body.
        const auto& member = family_->members[i];
        if (!ClassRoot() || fields || module || script || family_->members.size() != 1 ||
            (Tree().callable != CallableKind::kMethod && Tree().callable != CallableKind::kDerivedConstructor) ||
            Tree().home_object != HomeObjectBinding::kClass ||
            Tree().identity.contract != SourceContract::kLanguageSourceV10 ||
            !scope_ || !IsModuleFamilyDestination(scope_->family_destination) ||
            !scope_->module_enclosure || scope_->module_enclosure->Identity() != Tree().identity ||
            member.record != member.dynamic->Record() || !member.dynamic->Covers(Tree()))
          throw Error::kUnsupportedContext;
      }
      if (Tree().strictness != Strictness::kStrict ||
          (Tree().callable != CallableKind::kFunction && !IsArrowCallable(Tree().callable) &&
           !IsMethodCallable(Tree().callable) && Tree().callable != CallableKind::kBaseConstructor && Tree().callable != CallableKind::kDerivedConstructor && Tree().callable != CallableKind::kAsyncFunction &&
           Tree().callable != CallableKind::kGenerator && Tree().callable != CallableKind::kAsyncGenerator))
        throw Error::kUnsupportedContext;
      // Only the actual class root is a class member. An arrow method carrier
      // retains its original callable kind and cannot observe its home object.
      // Other method callables use native object-method syntax. A private
      // method value can retain a name that differs from its destination key.
      if (Tree().callable == CallableKind::kAsyncGenerator && Tree().home_object == HomeObjectBinding::kClass && !ClassRoot())
        throw Error::kUnsupportedContext;
      if ((Tree().callable == CallableKind::kBaseConstructor || Tree().callable == CallableKind::kDerivedConstructor) && !ClassRoot())
        throw Error::kUnsupportedContext;
      owners_.push_back({Tree().owner, i});
      Result().identity = Tree().identity; Result().method = Tree().method;
      Result().owner = Tree().owner;
      Result().value_revision = Tree().value_revision; Result().cfg_revision = Tree().cfg_revision;
      Result().arkts |= NeedsArkSuperKeys();
      if (StaticBody()) CheckStaticBody();
      else if (ProgramBody()) { if(script_body_)CheckScriptBody();else { CheckProgramBody(); CheckDefaultExport(); } }
      Result().fragment = StaticBody() ? FunctionFragment::kStaticFields : Tree().ImplicitConstructor() ? FunctionFragment::kImplicitConstructor : ProgramBody() ? (script_body_ ? FunctionFragment::kScriptBody : FunctionFragment::kModuleBody) :
          ClassRoot() ? FunctionFragment::kClassMember : FunctionFragment::kConditionalExpression;
      const auto* approximate_frame = FrameApproximation();
      Result().incomplete = !Tree().recovery_issues.empty() ||
          (Tree().conditional_binding_join && !CloseSelection() && !approximate_frame);
      Result().approximate |= approximate_frame != nullptr;
      if (!Tree().modules.empty() && scope_ && scope_->module_enclosure) {
        if (!family_->members[i].record) throw Error::kUnsupportedContext;
        has_external_binding_ = true;
        Result().module_binding = PrintedFunction::ModuleBinding{
            *family_->members[i].record, scope_->module_enclosure->Owner()};
      }
      // Active scopes need ranges during emission, including nested functions
      // and class keys. Text-only publication can release each closed scope.
      if (retain_family_positions_) PreparePositionTables();
      PrepareVariables();
      if (retain_family_positions_) PrepareLocations();
      if (script_body_ && ProgramBody()) CheckPrivateScriptScope();
      for (const auto& node : Tree().expressions) {
        if (Tree().generator_invocation_end && !IsGeneratorCallable(Tree().callable)) {
          generator_method_receiver_ |= std::holds_alternative<ThisExpr>(node.expression);
          generator_method_arguments_ |= std::holds_alternative<ArgumentSnapshotExpr>(node.expression);
        }
        if (std::holds_alternative<RealmObjectExpr>(node.expression)) RecordRealm();
        if (std::holds_alternative<SymbolConstructorExpr>(node.expression)) RecordSymbol();
        if (const auto operation = HostOperationOf(node.expression)) RecordHostOperation(*operation);
        if (const auto* snapshot=std::get_if<ArgumentSnapshotExpr>(&node.expression)) {
          if (StaticBody()) throw Error::kUnsupportedContext;
          RecordArgumentSnapshot(snapshot->form);
        }
      }
    }
    if (has_external_binding_ && !reader_enclosure_) {
      Site(TreePrintSite::kDestinationVerification);
      const auto check = VerifyFamilyDestination(*family_, scope_,
          module_body_ && !fields ? ModuleRole::kInitializer : ModuleRole::kReader);
      const auto* enclosure = std::get_if<FamilyEnclosure>(&check);
      if (!enclosure) {
        switch (std::get<FamilyEnclosureFailure>(check).kind) {
          case FamilyEnclosureError::kResourceLimit: throw Error::kResourceLimit;
          case FamilyEnclosureError::kWorkLimit: throw Error::kWorkLimit;
          default: throw Error::kUnsupportedContext;
        }
      }
    }
    std::sort(owners_.begin(), owners_.end(), [&](const auto& a, const auto& b) { return a.owner < b.owner; });
    for (std::size_t i = 1; i < owners_.size(); ++i) {
      if (owners_[i - 1].owner == owners_[i].owner) throw Error::kUnsupportedContext;
    }
    PrepareFamilyStatus();
    PrepareClassNames();
    PrepareNativeNames();
    current_ = family_->root.value; depth_ = indent;
    WriteSendableTypePrelude(module);
    if (ProgramBody() && !script_body_) {
      for (const auto& candidate : ModuleEnumCandidates(*family_)) {
        current_ = candidate.function.value;
        auto inferred = InferEnumDeclaration(Tree(), Initializers());
        if (!inferred) continue;
        auto [where, inserted] = enums_.emplace(candidate.declaration, std::move(*inferred));
        if (!inserted) continue;
        for (auto& entry : where->second.entries) {
          if (auto* computed = std::get_if<EnumDeclaration::Computed>(&entry.value)) {
            enum_expressions_.emplace(std::pair{current_, computed->expression},
                EnumCapture{current_, where->second.name, computed});
          }
          if (!entry.adjacent_reverse) continue;
          enum_lines_.emplace(std::pair{current_, entry.forward}, EnumLine::kForward);
          enum_lines_.emplace(std::pair{current_, *entry.adjacent_reverse}, EnumLine::kReverse);
        }
      }
      current_ = family_->root.value;
    }
    if (!fields && !module && ClassRoot()) PlanCapturedReceivers();
    if (ClassRoot() && class_root_->Constructor() && !fields && !module)
      constructor_ = PlanParameterProjection(Tree(), Initializers(), Names(), scope_);
    if (Tree().delayed_instance_call) PlanInstanceBoundary();
    if (fields) { members_[current_].printed = true; PushStaticBody(indent); }
    else Push(BeginFunction{});
    Drain();
    if (pending_accessor_calls_) throw Error::kUnsupportedContext;
    for (std::size_t i = 0; i < family_->members.size(); ++i) {
      current_ = i; if (retain_family_positions_) FinalizeNullishRanges();
      draft_.host_operations.Merge(Result().host_operations);
    }
    if (fields) {
      current_ = family_->root.value;
      EndStaticBody(indent);
      draft_.functions[current_].end = written_;
      Result().bytes = written_;
    }
    Append("\n");
    current_ = family_->root.value;
    WriteModuleEntryInput();
    if (Tree().delayed_instance_call) VerifyInstanceBoundary();
    for (const auto& member : members_) if (!member.printed) throw Error::kUnsupportedContext;
    draft_.bytes = written_;
    return std::move(draft_);
  }
 private:
  void ConcurrentRefusal(const ConcurrentFailure& detail) {
    auto failure=TreePrintFailure{TreePrintError::kUnsupportedContext};failure.concurrent=detail;
    failure.location.method=detail.method;failure.written_bytes=written_;throw failure;
  }
  // Observations belong to the nearest lexical concurrent function. Class
  // printers run synchronously and borrow that proof. Computed keys can
  // reenter the creator, so owned proofs stay stable across stack growth.
  std::vector<std::unique_ptr<ConcurrentReferenceProof>> concurrent_proofs_;
  std::vector<std::vector<std::optional<ModuleSymbol>>> concurrent_modules_;
  std::vector<std::optional<ModuleSymbol>> direct_concurrent_modules_;
  ConcurrentReferenceProof* ActiveConcurrentProof() {
    return concurrent_proofs_.empty() ? inherited_concurrent_ : concurrent_proofs_.back().get();
  }
  const std::vector<std::optional<ModuleSymbol>>& ConcurrentModules() {
    if (family_ && concurrent_modules_.empty()) concurrent_modules_.resize(family_->members.size());
    auto& modules = family_ ? concurrent_modules_[current_] : direct_concurrent_modules_;
    if (modules.empty()) {
      modules.resize(Tree().symbols.size());
      for (const auto& alias : Tree().modules) {
        modules[alias.symbol.value] = alias.target;
      }
    }
    return modules;
  }
  template <class Check> auto CheckConcurrentUses(Check check) {
    try {
      auto result = check();
      return result;
    } catch (TreeStructureError error) {
      if (error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
      if (error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kUnsupportedContext;
    }
  }
  void WriteConcurrentRequestWitnesses(std::size_t indent) {
    if (concurrent_proofs_.empty()) throw Error::kUnsupportedContext;
    const auto& directive = *Tree().concurrent;
    if (!scope_ || !scope_->module_enclosure ||
        directive.Identity() != scope_->module_enclosure->Identity() ||
        directive.Record().value != scope_->module_enclosure->Owner().value) return;
    const auto& aliases = Names().concurrent_imports;
    if (aliases.empty()) return;
    auto& proof = *concurrent_proofs_.back();
    for (const auto& use : proof.Uses()) {
      if (use.observed) continue;
      const auto alias = std::lower_bound(aliases.begin(), aliases.end(), use.request,
          [&](const auto& entry, auto request) { return entry.request < request; });
      if (alias == aliases.end() || alias->request != use.request || !proof.Binds(*alias)) continue;
      // The Ark binder collects named/default import requests before dead code
      // elimination. This syntax preserves the annotation's module evaluation
      // set; the constant-false branch cannot evaluate the imported binding.
      Run(Indent{indent}); Append("if (false) { void "); Append(alias->name); Append("; }\n");
      const auto failure = CheckConcurrentUses([&]() { return proof.Observe(alias->target); });
      if (failure) ConcurrentRefusal(*failure);
    }
  }
  std::u16string_view ContextName(NameContext context) const {
    if (const auto* name = std::get_if<NameId>(&context)) return Names().BindingName(Tree().names[name->value]);
    if (std::holds_alternative<DefaultInferredName>(context)) return u"default";
    if (const auto* property = std::get_if<PropertyInferredName>(&context)) return Tree().names[property->key.value];
    return u"";
  }
  void PrepareClassNames() {
    if(enclosing_names_) {
      if(enclosing_names_->scope!=scope_)throw Error::kUnsupportedContext;
      return;
    }
    const auto prepared = family_ ? std::span<const SourceVariables>(family_variables_) :
        std::span<const SourceVariables>(&variables_, 1);
    Site(TreePrintSite::kClassNamePlanning);
    auto planned = family_ ? PlanPrintedClassNames(*family_, scope_, prepared) :
        PlanPrintedClassNames(Tree(), scope_, prepared);
    if (const auto* error = std::get_if<TreeStructureError>(&planned)) {
      if (auto* trace = TreePrintTrace::Active()) trace->failure.cause = *error;
      if (*error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
      if (*error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kUnsupportedContext;
    }
    class_names_ = std::get<ClassNames>(std::move(planned));
  }
  const ClassNames& Names() const {return enclosing_names_?*enclosing_names_:class_names_;}
  void WriteSendableTypePrelude(bool module) {
    if (enclosing_names_) return;
    const auto generic = class_names_.sendable_storage_namespace;
    const auto reference = class_names_.sendable_reference_alias;
    if ((generic || reference) && (!module || !scope_ || !scope_->module_enclosure))
      throw Error::kUnsupportedContext;
    if (!module || (!generic && !class_names_.sendable_reference_types)) return;
    Append("/* Sendable storage type whose original annotation is unavailable. */\n");
    const auto append = [&](std::string_view text) { Append(text); };
    // The frontend distinguishes qualified GENERIC from unqualified TYPE_REF.
    // Both declarations introduce a type spelling without a runtime slot.
    if (generic) {
      Append("declare namespace ");
      WriteSendableStorageNamespace(*generic, append);
      Append(" { export type Generic = unknown; }\n");
    }
    if (reference) {
      Append("type ");
      WriteSendableStorageNamespace(*reference, append);
      Append(" = unknown;\n");
    }
    Result().arkts = true;
  }
  bool NativeName() const { return family_ && members_[current_].name != FunctionNameForm::kWrapped; }
  bool SendableFunction() const { return Tree().sendable && !Tree().sendable->literal; }
  void PrepareNativeNames() {
    const auto set = [&](ExprId id, NameContext context, ObjectPropertyKind kind) {
      const auto* function = std::get_if<FunctionExpr>(&Tree().expressions[id.value].expression);
      if (!function) return;
      const auto child = std::lower_bound(owners_.begin(), owners_.end(), function->child,
          [&](const auto& item, FunctionOwnerId owner) { return item.owner < owner; });
      if (child == owners_.end() || child->owner != function->child) throw Error::kUnsupportedContext;
      const auto& target = family_->members[child->member].tree;
      const auto* computed = std::get_if<ComputedPropertyInferredName>(&context);
      if (computed || std::holds_alternative<PropertyInferredName>(context)) {
        const auto setting = computed ? computed->setting : analysis::PropertyNameSetting::kPropertyKey;
        if (!CanInferPropertyFunctionName(target, setting)) throw Error::kUnsupportedContext;
        members_[child->member].name = FunctionNameForm::kInferred;
        return;
      }
      const auto expected = ContextName(context);
      const std::u16string_view prefix = kind == ObjectPropertyKind::kGetter ? u"get " :
          kind == ObjectPropertyKind::kSetter ? u"set " : u"";
      const bool inferred = target.inferred_name && !target.self &&
          target.invocation == InvocationForm::kDeclared &&
          std::u16string_view(target.names[target.inferred_name->value]).starts_with(prefix) &&
          std::u16string_view(target.names[target.inferred_name->value]).substr(prefix.size()) == expected;
      auto& form = members_[child->member].name;
      // An anonymous quoted accessor is always spelled as a method.
      // Its object printer records the observable name approximation.
      const bool quoted_accessor = !prefix.empty() && !expected.empty() &&
          ClassifyMemberKey(expected) == MemberKeySyntax::kQuoted &&
          target.inferred_name && target.names[target.inferred_name->value].empty() &&
          !target.self && target.invocation == InvocationForm::kDeclared;
      if (inferred || quoted_accessor) form = FunctionNameForm::kInferred;
      else if (!target.sendable && std::holds_alternative<NameId>(context)) {
        // A named initializer keeps the original evaluation point and .name.
        // Its new immutable self scope must not hide an outer read or write.
        if (Names().CanNameFunction(target)) form = FunctionNameForm::kExplicit;
      }
    };
    // ECMA IsAnonymousFunctionDefinition/NamedEvaluation belongs to the actual
    // expression destination. Identifier bindings and own data properties infer
    // names; calls, returns, arrays, sequence/conditional/logical operands and
    // member assignments do not. Parentheses preserve this grammar context.
    // Retain creation-self envelopes and
    // arrow-method argument carriers. Standalone fragments have no destination
    // proof and retain their naming wrapper. Regression: native_function_names.
    // Walk retained destinations once. A forwarded value suppresses name
    // inference exactly as PrintOriginalExpression's GetValue envelope does.
    // Omitted stores must never override the name at the surviving occurrence.
    for (std::size_t i = 0; i < family_->members.size(); ++i) {
      current_ = i;
      struct Destination { ExprId expression; NameContext name; ObjectPropertyKind kind; };
      PhaseArena destinations;
      std::pmr::vector<Destination> pending(Tree().expressions.size(), &destinations);
      std::size_t count = 0;
      const auto push = [&](ExprId expression, NameContext name = {}, ObjectPropertyKind kind = ObjectPropertyKind::kData) {
        if (count >= pending.size()) throw Error::kUnsupportedContext;
        pending[count++] = {expression, name, kind};
      };
      for (const auto& parameter : Tree().parameters) {
        if (parameter.initializer) push(*parameter.initializer, Tree().symbols[parameter.symbol.value].name);
      }
      for (std::size_t at = 0; at < Tree().statements.size(); ++at) {
        if (Initializers().omitted[at]) continue;
        const auto& statement = Tree().statements[at].statement;
        if (script_body_ && ProgramBody() &&
            script_private_.At({static_cast<std::uint32_t>(at)}) == ScriptPrivateBlocks::Placement::kInitializer) {
          // This initializer is returned by the private scope. The common
          // name planner must use its actual destination rather than
          // expecting the global declaration to perform NamedEvaluation.
          const auto expression = std::get<ExpressionStmt>(statement).expression;
          push(*std::get<GlobalNameExpr>(Tree().expressions[expression.value].expression).value);
          continue;
        }
        if(const auto& completion=Initializers().declaration_completions[at]) {
          if(completion->evaluation)push(*completion->evaluation);
          continue;
        }
        if(const auto& value=Initializers().declaration_values[at]) {
          push(value->value,value->target?NameContext{Tree().symbols[Initializers().Storage(*value->target).value].name}:NameContext{});
          continue;
        }
        if (const auto* declaration = std::get_if<DeclarationStmt>(&statement)) {
          const bool default_value = ProgramBody() && default_export_ &&
              default_export_->declaration == StmtId{static_cast<std::uint32_t>(at)};
          if (declaration->initializer) push(*declaration->initializer, default_value ? NameContext{DefaultInferredName{}} :
              NameContext{Tree().symbols[declaration->symbol.value].name});
        } else VisitStatementExpressions(statement, [&](ExprId expression) {push(expression);});
      }
      while (count) {
        const auto destination = pending[--count];
        const auto id = destination.expression;
        if(Initializers().transports[id.value])continue;
        if (const auto replacement = Initializers().replacements[id.value]) {push(*replacement); continue;}
        const auto& expression = Tree().expressions[id.value].expression;
        set(id, destination.name, destination.kind);
        if (const auto* object = std::get_if<ObjectExpr>(&expression)) {
          for (std::uint32_t p = 0; p < object->properties.count; ++p) {
            const auto& property = Tree().properties[object->properties.first + p];
            if (property.computed_key) push(*property.computed_key);
            push(property.value, PropertyNameContext(property, object->kind), property.kind);
          }
        } else VisitExpressionChildren(Tree(), expression, [&](ExprId child) {
          NameContext name;
          if (const auto* assignment = std::get_if<AssignmentExpr>(&expression); assignment && child == assignment->value) {
            if (const auto* target = std::get_if<SymbolTarget>(&assignment->target)) name = Tree().symbols[Initializers().Storage(target->symbol).value].name;
          } else if (const auto* field = std::get_if<FieldDefinitionExpr>(&expression); field && child == field->value) {
            if (const auto* key = std::get_if<NameId>(&field->key)) name = *key;
          }
          else if (const auto* global = std::get_if<GlobalNameExpr>(&expression); global && global->value == child)
            name = global->name;
          push(child, name);
        });
      }
      // Only the resulting per-child names survive this member walk.
      std::pmr::vector<Destination>{&destinations}.swap(pending);
    }
  }
  bool ProgramBody() const { return module_body_ && (!family_ || current_ == family_->root.value); }
  void CheckDefaultExport() {
    if (!default_export_) return;
    const auto checked = CheckModuleDefaultExport(Tree(), family_, *default_export_);
    if (const auto* error = std::get_if<TreePrintFailure>(&checked)) throw *error;
    const auto& check = std::get<DefaultExportCheck>(checked);
    if (!check.eligible) throw Error::kUnsupportedContext;
  }
  void CheckPrivateScriptScope() {
    Site(TreePrintSite::kVariableProjection);
    try {
      script_private_ = PlanScriptPrivateBlocks(Tree(), Initializers());
    } catch (TreeStructureError error) {
      const auto kind = error == TreeStructureError::kResourceLimit ? Error::kResourceLimit :
          error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kUnsupportedContext;
      TreePrintFailure failure{kind};
      failure.cause = error;
      failure.site = TreePrintSite::kVariableProjection;
      failure.obligation = TreeObligation::kBindings;
      failure.location.method = Tree().method;
      failure.owner = Tree().owner;
      throw failure;
    }
  }
  bool ScriptPrivateBlock(BlockCursor at) {
    if (!script_body_ || !ProgramBody() || at.id != Tree().body ||
        script_block_ == script_private_.blocks.size()) return false;
    const auto& ending = script_private_.blocks[script_block_];
    if (at.index == ending.end) {
      if (!ending.initializer) {
        Run(Indent{at.depth});
        Append("}\n");
      }
      if (++script_block_ == script_private_.blocks.size()) return false;
    }
    const auto& block = script_private_.blocks[script_block_];
    if (at.index == block.begin) {
      Run(Indent{at.depth});
      if (const auto expression = block.initializer) {
        const auto& root = std::get<BlockStmt>(Tree().statements[at.id.value].statement);
        const auto statement = Tree().children[root.first_child + block.end - 1];
        const auto& global = std::get<GlobalNameExpr>(Tree().expressions[expression->value].expression);
        Result().statements[statement.value].begin = written_;
        BeginExpression(*expression);
        Append(global.declaration == GlobalDeclaration::kConst ? "const " : "let ");
        Identifier(Tree().names[global.name.value]);
        Append(" = (() => {\n");
      } else Append("{\n");
      for (; script_move_ < script_private_.declarations.size() &&
             script_private_.declarations[script_move_].block == block.begin; ++script_move_) {
        const auto base = actions_.size();
        const auto declaration = script_private_.declarations[script_move_].statement;
        Push(std::string_view("\n"));
        Push(Statement{declaration, at.depth + 1});
        Push(Indent{at.depth + 1});
        Drain(base);
      }
    }
    return at.index >= block.begin;
  }
  void PrintScriptInitializer(StmtId statement, ExprId expression, std::size_t depth) {
    const auto& global = std::get<GlobalNameExpr>(Tree().expressions[expression.value].expression);
    Run(Indent{depth + 1});
    Append("return ");
    const auto base = actions_.size();
    Push(ExpressionOperand{*global.value, {ExpressionGrammar::kAssignmentValue}});
    Drain(base);
    Append(";\n");
    Run(Indent{depth});
    Append("})();\n");
    Result().expressions[expression.value].end = written_;
    Result().statements[statement.value].end = written_;
  }
  void CheckScriptBody() {
    const auto& tree=Tree();
    if(!tree.script_scope || !tree.script_scope->Matches(tree) || !tree.script_record || *tree.script_record!=tree.script_scope->Record() ||
        tree.method!=tree.script_scope->Entry() || !GlobalScripts(tree.identity.contract))throw Error::kUnsupportedContext;
    CheckProgramBody(); // Shared body grammar, not module storage/ownership.
    if (!ImplicitTailCompletion(tree)) throw Error::kUnsupportedContext;
    const auto declarations = tree.script_scope->Declarations();
    if (declarations.empty()) return;
    std::size_t matched = 0;
    // The sealed scope lists original stores by OpId. The current tree's
    // placements follow structural emission order. Check every required store
    // against the unique placements verified by CheckStructure.
    for (const auto& placement : tree.operations) {
      const auto declaration = std::lower_bound(declarations.begin(), declarations.end(), placement.operation,
          [&](const auto& item, analysis::OpId id) { return item.store < id; });
      if (declaration == declarations.end() || declaration->store != placement.operation) continue;
      const auto* expression = std::get_if<ExprId>(&placement.node);
      if (!expression) throw Error::kUnsupportedContext;
      const auto* global = std::get_if<GlobalNameExpr>(&tree.expressions[expression->value].expression);
      if (!global || global->name != declaration->name || global->declaration != declaration->kind)
        throw Error::kUnsupportedContext;
      ++matched;
    }
    if (matched != declarations.size()) throw Error::kUnsupportedContext;
  }
  bool CallableEntryBody() const {
    return callable_entry_ && ProgramBody();
  }
  // Keep the entry as a real strict callable when no module declaration
  // would be moved inside it. Self references and all returns then refer
  // to the same invocation, including reentry through an escaped reference.
  void PushModuleBody(std::size_t depth) {
    if (CallableEntryBody()) {
      Append("(function ");
      Name(*Tree().self);
      Append("() {\n");
      Push(std::string_view("})();"));
      ++depth;
    }
    Push(Statement{Tree().body, depth});
  }
  void CheckProgramBody() {
    const bool async_module = !script_body_ && Tree().callable == CallableKind::kAsyncFunction;
    const auto* body = std::get_if<BlockStmt>(&Tree().statements[Tree().body.value].statement);
    if (!body || !body->child_count || !Tree().parameters.empty() || !Tree().captures.empty() ||
        (Tree().self && (script_body_ || Tree().self_form != SelfForm::kModuleEntryInput)) ||
        (!async_module && Tree().callable != CallableKind::kFunction) ||
        (async_module && Tree().self) || Tree().strictness != Strictness::kStrict)
      throw Error::kUnsupportedContext;
    if (script_body_ || async_module) {
      const auto last = Tree().children[body->first_child + body->child_count - 1];
      for (std::size_t i = 0; i < Tree().statements.size(); ++i) {
        const auto* returned = std::get_if<ReturnStmt>(&Tree().statements[i].statement);
        if (!returned) continue;
        if (i != last.value) throw Error::kUnsupportedContext;
        // Dropping an async result could also drop thenable assimilation.
        if (async_module && returned->value) {
          const auto* literal = std::get_if<TreeLiteral>(&Tree().expressions[returned->value->value].expression);
          if (!literal || !std::holds_alternative<UndefinedLiteral>(*literal)) throw Error::kUnsupportedContext;
        }
      }
    }
    bool awaits = false;
    for (const auto& node : Tree().expressions) {
      // Script and module entries both preserve native top-level `this`.
      // CommonInvokeEcmaEntrypoint passes the script's realm object, while
      // SourceTextModule::Evaluate passes undefined for modules.
      awaits |= std::holds_alternative<AwaitExpr>(node.expression);
      if (std::holds_alternative<YieldExpr>(node.expression) ||
          std::holds_alternative<ArgumentSnapshotExpr>(node.expression)) throw Error::kUnsupportedContext;
    }
    // A module without a suspension would be recompiled as synchronous.
    if (async_module != awaits) throw Error::kUnsupportedContext;
  }
  void WriteModuleEntryInput() {
    const auto& name = Result().module_entry_binding;
    if (!name) return;
    Append("// INCOMPLETE: the host must bind ");
    Append(*name);
    Append(" to the original module initializer function before evaluation.\n");
  }
  void PrepareFamilyStatus() {
    // Follow the actual syntax ownership, not a possibly stale construction
    // order. A gap affects every enclosing function, never its siblings.
    // Leaf-to-root reduction is iterative and visits each creation once.
    PhaseArena member_rows;
    std::pmr::vector<std::optional<std::size_t>> parents{&member_rows};
    std::pmr::vector<std::size_t> children{&member_rows}, pending{&member_rows};
    parents.resize(family_->members.size());
    children.resize(family_->members.size());
    pending.resize(family_->members.size());
    for (std::size_t parent = 0; parent < family_->members.size(); ++parent) {
      for (const auto& expression : family_->members[parent].tree.expressions) {
        const auto* function = std::get_if<FunctionExpr>(&expression.expression);
        if (!function) continue;
        const auto found = std::lower_bound(owners_.begin(), owners_.end(), function->child,
            [&](const auto& item, FunctionOwnerId owner) { return item.owner < owner; });
        if (found == owners_.end() || found->owner != function->child ||
            found->member == family_->root.value || parents[found->member])
          throw Error::kUnsupportedContext;
        parents[found->member] = parent;
        ++children[parent];
      }
    }
    std::size_t count = 0;
    for (std::size_t i = 0; i < parents.size(); ++i) {
      if (i != family_->root.value && !parents[i]) throw Error::kUnsupportedContext;
      if (children[i] == 0) pending[count++] = i;
    }
    for (std::size_t next = 0; next < count; ++next) {
      const auto child = pending[next];
      if (!parents[child]) continue;
      const auto parent = *parents[child];
      draft_.members[parent].incomplete |= draft_.members[child].incomplete;
      draft_.members[parent].approximate |= draft_.members[child].approximate;
      if (--children[parent] == 0) pending[count++] = parent;
    }
    if (count != parents.size()) throw Error::kUnsupportedContext;
  }
  void RecordRealm() {
    has_external_binding_ = true;
    if (Result().realm_binding) return;
    const auto binding = ResolveRealmBinding(scope_);
    if (!binding) throw Error::kUnsupportedContext;
    Result().realm_binding = PrintedFunction::RealmBinding{binding->origin, std::u16string{binding->name}};
  }
  void RecordSymbol() {
    has_external_binding_ = true;
    if (Result().symbol_binding) return;
    const auto binding = ResolveSymbolBinding(scope_);
    if (!binding) throw Error::kUnsupportedContext;
    Result().symbol_binding = PrintedFunction::SymbolBinding{std::u16string{*binding}};
  }
  bool ClassRoot() const { return class_root_ && (!family_ || current_ == family_->root.value); }
  std::u16string& HostBinding(HostOperation operation) {
    switch (operation) {
      case HostOperation::kAcquireIterator:
        if (Result().iterator_bindings) return Result().iterator_bindings->acquire;
        break;
      case HostOperation::kCheckObject:
        if (Result().iterator_bindings) return Result().iterator_bindings->check_object;
        break;
      case HostOperation::kCallReceiver:
        if (Result().receiver_call_binding) return *Result().receiver_call_binding;
        break;
      case HostOperation::kConstructApply:
        if (Result().construct_apply_binding) return *Result().construct_apply_binding;
        break;
    }
    throw Error::kUnsupportedContext;
  }
  void RecordHostOperation(HostOperation operation) {
    has_external_binding_ = true;
    switch (operation) {
      case HostOperation::kAcquireIterator:
      case HostOperation::kCheckObject:
        if (!Result().iterator_bindings) Result().iterator_bindings.emplace();
        break;
      case HostOperation::kCallReceiver:
        if (!Result().receiver_call_binding) Result().receiver_call_binding.emplace();
        break;
      case HostOperation::kConstructApply:
        if (!Result().construct_apply_binding) Result().construct_apply_binding.emplace();
        break;
    }
    auto& stored = HostBinding(operation);
    if (!stored.empty()) return;
    const auto name = ResolveHostOperation(scope_, operation);
    if (!name) throw Error::kUnsupportedContext;
    stored.assign(*name);
  }
  void RecordArgumentSnapshot(ArgumentSnapshotForm form) {
    if(form==ArgumentSnapshotForm::kNativeEntry)return;
    has_external_binding_ = true;
    if (Result().argument_snapshot_binding) return;
    const auto binding = ResolveArgumentSnapshotBinding(scope_);
    if (!binding) throw Error::kUnsupportedContext;
    Result().argument_snapshot_binding = PrintedFunction::ArgumentSnapshotBinding{
        std::u16string{*binding}, scope_->argument_snapshot_binding->abi};
  }
  const OriginalFlow* Original() const {
    if(family_)return family_->members[current_].flow.original.get();
    return function_?function_->Flow().original.get():original_;
  }
  bool NeedsArkSuperKeys() const {
    const auto* original = Original();
    return original && original->requires_ark_super_keys;
  }
  const FunctionTree& Tree() const { return family_ ? family_->members[current_].tree : *tree_; }
  const CloseFrameSelection* CloseSelection() const {
    return Tree().close_frame_selection && scope_ && scope_->close_frames ? scope_->close_frames->Find(Tree()) : nullptr;
  }
  bool AsyncDelegateCleanup() const {
    const auto& tree = Tree();
    if (tree.callable != CallableKind::kAsyncGenerator || tree.yield_returns.empty()) return false;
    // The enclosure inherits the originating yield statement's source site.
    // Exclude direct yields with independent RETURN handlers.
    std::vector<TreeOriginId> origins;
    for (const auto& route : tree.yield_returns)
      origins.push_back(tree.statements[route.enclosure.value].origin);
    std::ranges::sort(origins);
    for (const auto& node : tree.expressions)
      if (const auto* yield = std::get_if<YieldExpr>(&node.expression);
          yield && yield->form == YieldForm::kDelegate &&
          std::ranges::binary_search(origins, node.origin)) return true;
    return false;
  }
  // The previewer wraps an iterator result yielded while processing
  // RETURN in another done result. Native JS exposes the inner result.
  // Only visit certified cleanup subtrees, never a sibling delegated yield.
  bool SuspendsDuringReturn() const {
    const auto& tree = Tree();
    if (tree.yield_returns.empty() || tree.callable == CallableKind::kAsyncGenerator) return false;
    std::vector<StmtId> statements;
    std::vector<ExprId> expressions;
    for (const auto& route : tree.yield_returns) {
      StatementChildren(tree, route.enclosure, [&](StmtId id) {
        const auto* scope = std::get_if<TryStmt>(&tree.statements[id.value].statement);
        if (scope && scope->finalizer) statements.push_back(*scope->finalizer);
      });
    }
    while (!statements.empty()) {
      const auto id = statements.back();
      statements.pop_back();
      StatementChildren(tree, id, [&](StmtId child) { statements.push_back(child); });
      VisitStatementExpressions(tree.statements[id.value].statement,
          [&](ExprId expr) { expressions.push_back(expr); });
    }
    while (!expressions.empty()) {
      const auto id = expressions.back();
      expressions.pop_back();
      const auto& expr = tree.expressions[id.value].expression;
      if (std::holds_alternative<YieldExpr>(expr))
        return true;
      VisitExpressionChildren(tree, expr, [&](ExprId child) { expressions.push_back(child); });
    }
    return false;
  }
  const ConditionalFrameBinding* FrameApproximation() const {
    const auto& binding = Tree().conditional_binding_join;
    if (binding && binding->ordinary_frame_approximation) return binding.get();
    const auto& selection = Tree().close_frame_selection;
    return selection && !CloseSelection() ? selection->ordinary_fallback.get() : nullptr;
  }
  bool PreserveNativeSlots() const { return !(scope_ && scope_->close_frames) && !Tree().native_capture_slots.empty(); }
  PrintedFunction& Result() { return family_ ? draft_.members[current_] : result_; }
  PrintMember& Member() { return family_ ? members_[current_] : direct_; }
  const PrintMember& Member() const { return family_ ? members_[current_] : direct_; }
  std::pmr::vector<LocatedAnchor>& Located() { return Member().locations; }
  void Drain(std::size_t pending = 0) {
    while (actions_.size() > pending) {
      const auto action = actions_.back();
      actions_.pop_back();
      current_ = action.owner;
      depth_ = action.depth;
      Site(TreePrintSite::kTokenOutput);
      std::visit([&](const auto& value) {
        using T=std::decay_t<decltype(value)>;
        if constexpr(std::is_same_v<T,ExprId>) Locate(value);
        else if constexpr(std::is_same_v<T,Statement>) Locate(value.id);
        Run(value);
      }, action.action);
    }
  }
  void Site(TreePrintSite site) {
    if(auto* trace=TreePrintTrace::Active()) {
      trace->failure.site=site; trace->failure.location={};trace->failure.anchor.reset();
      trace->failure.location.method=Tree().method;trace->failure.owner=Tree().owner;
      trace->failure.written_bytes=written_;
    }
  }
  void Origin(TreeOriginId origin) {
    if(auto* trace=TreePrintTrace::Active();trace && origin.value<Tree().origins.size())
      std::visit([&](const auto& value) {
        using T=std::decay_t<decltype(value)>;
        if constexpr(std::is_same_v<T,OriginalSite>||std::is_same_v<T,ElidedOrigin>) {
          trace->failure.location.working_pc=value.pc;
          trace->failure.location.pc=value.original.value_or(value.pc);
        }
      },Tree().origins[origin.value]);
  }
  void Locate(ExprId id) {if(auto* trace=TreePrintTrace::Active())trace->failure.location.expression=id; if(id.value<Tree().expressions.size())Origin(Tree().expressions[id.value].origin);}
  void Locate(StmtId id) {if(auto* trace=TreePrintTrace::Active())trace->failure.location.statement=id; if(id.value<Tree().statements.size())Origin(Tree().statements[id.value].origin);}
  void CheckStructure() {
    if (Tree().self_form == SelfForm::kModuleEntryInput &&
        (!ProgramBody() || script_body_ || StaticBody() || !scope_ || !scope_->module_enclosure))
      throw Error::kUnsupportedContext;
    {
      if (ProgramBody() && Tree().self_form == SelfForm::kModuleEntryInput && Tree().self)
        callable_entry_ = !default_export_ && (Stores() || std::ranges::none_of(Tree().modules,
            [](const auto& alias) { return alias.local; }));
      if (const auto* stores = Stores(); stores && !Tree().modules.empty()) {
        if (store_slots_.empty()) store_slots_.resize(family_ ? family_->members.size() : 1);
        auto& slots = store_slots_[current_];
        slots.resize(Tree().symbols.size());
        const auto external = scope_->module_enclosure->Names().size();
        for (const auto& alias : Tree().modules) {
          const auto slot = alias.target.symbol.value;
          if (alias.symbol.value >= slots.size()) throw Error::kUnsupportedContext;
          if (alias.target.owner == scope_->module_enclosure->Owner() &&
              slot >= external && slot - external < stores->exports.size())
            slots[alias.symbol.value] = slot - external;
        }
      }
      // VerifyFamilyDestination has already verified every member with
      // this exact scope. Printing-specific checks still run below.
      if (!reader_enclosure_) {
        auto checked = ProgramBody() && !script_body_ && !StaticBody() && !CallableEntryBody() ?
            VerifyModuleTreeStructure(Tree(), scope_) : VerifyTreeStructure(Tree(), scope_);
        if(const auto* error=std::get_if<TreeStructureError>(&checked)) {
          if(*error==TreeStructureError::kResourceLimit)throw Error::kResourceLimit;
          if(*error==TreeStructureError::kWorkLimit)throw Error::kWorkLimit;
          throw Error::kUnsupportedContext;
        }
      }
      if (const auto* original = Original())
        Result().arkts |= original->requires_ark_generator || original->requires_ark_rest_keys;
    }
    for(const auto& expression:Tree().expressions) {
      const auto* global=std::get_if<GlobalNameExpr>(&expression.expression);
      if(!global || (!global->value && global->operation!=analysis::GlobalOp::kReadVar))continue;
      if(!Tree().script_record && IsStrictGlobalNameWrite(Tree(),*global))continue;
      const auto* proof=Tree().script_scope?Tree().script_scope.get():scope_?scope_->script_scope:nullptr;
      if(!proof || !proof->Owns(Tree()))throw Error::kUnsupportedContext;
      if((global->operation==analysis::GlobalOp::kReadVar || global->operation==analysis::GlobalOp::kWriteVar) &&
          !proof->HasVar(Tree().names[global->name.value]))throw Error::kUnsupportedContext;
      if((global->operation==analysis::GlobalOp::kInitMutable || global->operation==analysis::GlobalOp::kInitConst) &&
          (Tree().method!=proof->Entry() || !Tree().script_scope))throw Error::kUnsupportedContext;
    }
  }
  void Push(PrintAction action) {
    TreePrintSiteScope site(TreePrintSite::kActionStack);
    if (actions_.size() == actions_.capacity()) {
      // Grow the iterative stack independently of the host stack depth.
      constexpr std::size_t kInitialActions = 16;
      const auto old = actions_.capacity();
      if (old > std::numeric_limits<std::size_t>::max() / 2) {
        throw Error::kResourceLimit; }
      const auto capacity = old == 0 ? kInitialActions : old * 2;
      actions_.reserve(capacity);
    }
    actions_.push_back({current_, depth_, action});
  }
  void Append(std::string_view text) {
    TreePrintSiteScope site(TreePrintSite::kTokenOutput);
    if (text.size() > std::numeric_limits<std::size_t>::max() - written_) { throw Error::kOutputLimit; }
    if (enum_capture_) enum_capture_->value->spelling.append(text);
    output_->write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!*output_) throw Error::kWrite;
    written_ += text.size();
    if(auto* trace=TreePrintTrace::Active())trace->failure.written_bytes=written_;
  }
  void Quoted(std::u16string_view text) {
    TreePrintSiteScope site(TreePrintSite::kTokenOutput);
    if (enum_capture_) {
      std::ostringstream quoted;
      if (std::holds_alternative<EmitError>(WriteStringLiteral(text, quoted))) throw Error::kWrite;
      Append(quoted.view());
      return;
    }
    const auto written = WriteStringLiteral(text, *output_);
    if (const auto* bytes = std::get_if<std::size_t>(&written)) {
      if (*bytes > std::numeric_limits<std::size_t>::max() - written_) throw Error::kOutputLimit;
      written_ += *bytes;
      if (auto* trace = TreePrintTrace::Active()) trace->failure.written_bytes = written_;
    }
    else {
      switch (std::get<EmitError>(written)) {
        case EmitError::kOutputLimit: throw Error::kOutputLimit;
        case EmitError::kWrite: throw Error::kWrite;
        case EmitError::kInvalidBinding:
        case EmitError::kInvalidExpression:
        case EmitError::kNaNPayload: throw Error::kInvalidLiteral;
      }
    }
  }
  void Identifier(std::u16string_view name) {
    WriteIdentifier(name, [&](std::string_view text) { Append(text); });
  }
  void Key(std::u16string_view name) {
    if (IsSourceIdentifier(name)) Identifier(name);
    else Quoted(name);
  }
  void CheckStaticBinding(SymbolId stored) {
    const auto kind = Tree().symbols[stored.value].kind;
    if (kind == BindingKind::kModule || (initializer_captures_ && kind == BindingKind::kCapture) ||
        (Tree().class_scope && (kind == BindingKind::kClassInner || kind == BindingKind::kCapture))) return;
    // Reads, declarations and closures must share the projected static block
    // of a local binding. Native fields have no access to its storage.
    if (!static_scope_) throw Error::kUnsupportedContext;
    auto& scope = static_bindings_[stored.value];
    if (scope && scope != static_scope_) throw Error::kUnsupportedContext;
    scope = static_scope_;
  }
  bool NativeReceiver(SymbolId stored) const {
    if (receiver_aliases_.empty()) return false;
    if (StaticBody() || (family_ && current_ == family_->root.value)) return ReceiverReady(stored);
    if (receiver_links_.empty()) return false;
    const auto& links = receiver_links_[current_];
    return !links.empty() && links[stored.value] && ReceiverReady(*links[stored.value]);
  }
  bool ReceiverReady(SymbolId symbol) const {
    const auto& receiver = receiver_aliases_[symbol.value];
    return receiver && receiver->ready;
  }
  const ModuleStorePlan* Stores() const {
    return scope_ && scope_->module_enclosure ? scope_->module_enclosure->Stores() : nullptr;
  }
  std::optional<std::size_t> StoreSlot(SymbolId symbol) const {
    if (store_slots_.empty() || store_slots_[current_].empty()) return {};
    return store_slots_[current_][symbol.value];
  }
  void WriteThrough(SymbolId symbol) {
    if (const auto slot = StoreSlot(symbol)) {
      const auto& sink = Stores()->exports[*slot];
      if (!sink.empty()) { Append(sink); Append(" = "); }
    }
  }
  void ReadName(SymbolId symbol) {
    const auto slot = StoreSlot(symbol);
    if (!slot) { Name(symbol); return; }
    if (Stores()->exports[*slot].empty()) throw Error::kUnsupportedContext;
    // The sentinel is private to the record. The conditional produces a
    // value, preserving the undefined receiver of a plain function call.
    Append("("); Name(symbol); Append(" === "); Append(Stores()->hole); Append(" ? ");
    NamedTdz(Tree().names[Tree().symbols[symbol.value].name.value]);
    Append(" : "); Name(symbol); Append(")");
  }
  void Name(SymbolId id) {
    const auto stored=Initializers().Storage(id);
    if (stored == Tree().self && Tree().callable == CallableKind::kDerivedConstructor) {
      const auto where = Names().constructor_names.find(&Tree());
      if (!ClassRoot() || where == Names().constructor_names.end()) throw Error::kUnsupportedContext;
      Identifier(where->second);
      return;
    }
    if (NativeReceiver(stored)) throw Error::kUnsupportedContext;
    if (StaticBody()) CheckStaticBinding(stored);
    if (auto* proof = ActiveConcurrentProof(); proof && !Tree().modules.empty()) {
      const auto& modules = ConcurrentModules();
      if (stored.value < modules.size() && modules[stored.value]) {
        const auto failure = CheckConcurrentUses([&]() {
          return proof->Observe(*modules[stored.value]);
        });
        if (failure) ConcurrentRefusal(*failure);
      }
    }
    if (const auto& plan = ParameterSpelling(); !plan.names.empty()) {
      const auto parameter = plan.parameters[stored.value].value_or(stored);
      if (const auto key = plan.names[parameter.value]) { Identifier(Tree().names[key->value]); return; }
      if (parameter != stored) { Identifier(Names().BindingName(Tree().names[Tree().symbols[parameter.value].name.value])); return; }
    }
    const auto name = Names().BindingName(Tree().names[Tree().symbols[stored.value].name.value]);
    if (enum_capture_ && current_ == enum_capture_->owner && stored == Tree().parameters.front().symbol) {
      // The initializer parameter denotes the enum object. Only the
      // declaration uses its module name, never the executable binding.
      auto* capture = std::exchange(enum_capture_, nullptr);
      capture->value->spelling.append(capture->name.begin(), capture->name.end());
      Identifier(name);
      enum_capture_ = capture;
      return;
    }
    if (Tree().self_form == SelfForm::kModuleEntryInput && stored == Tree().self && !CallableEntryBody() &&
        !Result().module_entry_binding) {
      // The final name projection may discard an unused frame read.
      // Publish a dependency only for a reference that reaches the source.
      Result().module_entry_binding.emplace(name.begin(), name.end());
      Result().incomplete = true;
    }
    Identifier(name);
  }
  template <class T> void Numeric(T value) {
    WriteNumericText(value, [&](std::string_view text) { Append(text); });
  }
  void Literal(UndefinedLiteral) { Append("(void 0)"); }
  void Literal(NullLiteral) { Append("null"); }
  void Literal(BooleanLiteral value) { Append(value.value ? "true" : "false"); }
  void Literal(IntegerLiteral value) {
    WriteIntegerLiteral(value.value, [&](std::string_view text) { Append(text); });
  }
  void Literal(NumberLiteral value) {
    WriteNumberLiteral(value.bits, [&](std::string_view text) { Append(text); });
  }
  void Literal(TextId id) { Quoted(Tree().texts[id.value]); }
  void ContextLiteral(const TreeLiteral& node,const ExpressionOperand& operand) {
    if (operand.module_specifier) {
      if (const auto* text = std::get_if<TextId>(&node)) {
        Quoted(abc::SourceModuleSpecifier(Tree().texts[text->value]));
        return;
      }
    }
    const auto& context = operand.context;
    if (const auto* grammar = std::get_if<ExpressionGrammar>(&context.parent);
        grammar && *grammar == ExpressionGrammar::kAssignmentValue) {
      if (const auto* integer = std::get_if<IntegerLiteral>(&node)) { Numeric(integer->value); return; }
      if (const auto* number = std::get_if<NumberLiteral>(&node)) {
        const auto value = std::bit_cast<double>(number->bits);
        if (std::isfinite(value)) { Numeric(value); return; }
      }
    }
    // The spelling `void 0` is a UnaryExpression, not a primary literal.
    // The parent grammar controls whether its unary precedence is sufficient.
    if(!ReadableLiteralEnvelope(node,context).Parenthesized()) {
      Append("void 0");return;
    }
    Expression(node);
  }
  void Expression(NewTargetExpr) {
    // Top-level new.target is invalid source syntax. Both module evaluation
    // and EcmaVM::CommonInvokeEcmaEntrypoint pass undefined as newTarget.
    // CheckScriptBody has already verified the script entry certificate.
    if (ProgramBody()) {
      Append("(void 0)"); return;
    }
    Append("new.target");
  }
  void Expression(DynamicImportExpr node) {
    Append("import("); Push(std::string_view(")"));
    ExpressionOperand request{node.specifier, {ExpressionGrammar::kAssignmentValue}};
    request.module_specifier = true;
    Push(request);
  }
  void Expression(TemplateObjectExpr) { throw Error::kUnsupportedContext; }
  // Printed only by the verified ArrayPatternSurface statement projection.
  void Expression(ArrayPatternExpr) { throw Error::kUnsupportedContext; }
  void Expression(RegExpExpr node) {
    auto checked=BuildRegExpLiteral(Tree().texts[node.text.value],node.flags);
    if(const auto* error=std::get_if<RegExpLiteralError>(&checked))throw *error==RegExpLiteralError::kResourceLimit?Error::kResourceLimit:*error==RegExpLiteralError::kWorkLimit?Error::kWorkLimit:Error::kInvalidLiteral;
    const auto& literal=std::get<RegExpLiteralPlan>(checked);Append(literal.literal);
  }
  void Expression(BigIntExpr node) {
    for (const auto ch : Tree().texts[node.text.value]) { const char c = static_cast<char>(ch); Append({&c, 1}); }
    Append("n");
  }
  void Expression(const TreeLiteral& node) {
    std::visit([&](auto value) { Literal(value); }, node);
  }
  void MarkModuleRead(const SymbolExpr& read) {
    if (read.approximate_import) MarkApproximateImport();
    // VerifyModuleDestination has already proved the regular import slot.
    if (scope_ && scope_->module_enclosure &&
        Tree().symbols[read.symbol.value].kind == BindingKind::kModule &&
        AssumesStableImport(Tree().identity.profile, Tree().identity.contract, Tree().module_domain,
            analysis::ModuleSpace::kExternal, read.domain, read.loading, scope_->module_enclosure->Storage())) {
      Append("/* 近似恢复 (APPROXIMATE): this Sendable load in ordinary code assumes "
             "an indexed import binding without hot replacement. */ ");
      Result().approximate = true;
      return;
    }
    if (Tree().module_domain != analysis::ModuleDomain::kSendable ||
        Tree().symbols[read.symbol.value].kind != BindingKind::kModule ||
        !scope_ || !scope_->module_enclosure ||
        !AssumesInitializedModule(Tree().identity.profile, Tree().module_domain,
            analysis::ModuleSpace::kLocal, read.domain, scope_->module_enclosure->Storage())) return;
    Append("/* 近似恢复 (APPROXIMATE): this Sendable read assumes the module is already loaded "
           "and evaluated in the current runtime. */ ");
    Result().approximate = true;
  }
  void MarkApproximateImport() {
    Append("/* 近似恢复 (APPROXIMATE): the ABC load does not check initialization. "
           "JavaScript throws ReferenceError here if the import is uninitialized. */ ");
    Result().approximate = true;
  }
  void Expression(SymbolExpr node) {
    MarkModuleRead(node);
    if (NativeReceiver(Initializers().Storage(node.symbol))) Append("this");
    else ReadName(node.symbol);
  }
  void Expression(GlobalNameExpr node, InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    if(!node.value){Identifier(Tree().names[node.name.value]);return;}
    switch(node.declaration) {
      case GlobalDeclaration::kNone:break;
      case GlobalDeclaration::kLet:
        if(const auto* cls=std::get_if<ClassExpr>(&Tree().expressions[node.value->value].expression);cls && cls->definition &&
            cls->definition->name==Tree().names[node.name.value]) {
          const auto naming=Names().Lookup(*cls->definition);
          if(naming.named){BeginExpression(*node.value);ClassCreation(*cls,*node.value,ClassPrintForm::kDeclaration);return;}
        }
        Append("let ");break;
      case GlobalDeclaration::kConst:Append("const ");break;
      case GlobalDeclaration::kVar:
        if(!Tree().script_scope)throw Error::kUnsupportedContext;
        Append("var ");Identifier(Tree().names[node.name.value]);
        Push(ProjectedExpression{*node.value,written_,written_,GeneratedExtent::kBoundary,{}});return;
      case GlobalDeclaration::kFunction: {
        if(!family_||!Tree().script_scope)throw Error::kUnsupportedContext;
        const auto* function=std::get_if<FunctionExpr>(&Tree().expressions[node.value->value].expression);
        if(!function)throw Error::kUnsupportedContext;
        BeginExpression(*node.value);
        Expression(*function,false,std::u16string_view{Tree().names[node.name.value]});return;
      }
    }
    Identifier(Tree().names[node.name.value]);Append(" = ");
    Push(ExpressionOperand{*node.value, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}, node.name});
  }
  void Expression(RealmObjectExpr) {
    if (!Result().realm_binding) throw Error::kUnsupportedContext;
    Identifier(Result().realm_binding->name);
  }
  void Expression(SymbolConstructorExpr) {
    if (!Result().symbol_binding) throw Error::kUnsupportedContext;
    Identifier(Result().symbol_binding->name);
  }
  bool GeneratorMethodBody() const { return generator_method_body_ && ClassRoot(); }
  void GeneratorMethodName(std::string_view suffix) {
    const auto group = Names().private_generator_group;
    if (!group) throw Error::kUnsupportedContext;
    Append(kPrivateGenerator); Numeric(*group); Append("_"); Append(suffix);
  }
  void Expression(ThisExpr) {
    if (GeneratorMethodBody()) GeneratorMethodName("receiver");
    else Append("this");
  }
  void Expression(HostIteratorExpr node) {
    BeginHostCall(node.operation == IteratorHostOperation::kAcquire ? HostOperation::kAcquireIterator : HostOperation::kCheckObject);
    Push(std::string_view(")"));
    Push(ExpressionOperand{node.operand, {ExpressionGrammar::kAssignmentValue}});
  }
  void Expression(ExplicitReceiverCallExpr node, ExprId id) {
    if (node.surface == ReceiverCallSurface::kGroupedOptional) {
      const auto& joined = Nullish().joined_calls;
      if (joined.empty() || !joined[id.value]) throw Error::kUnsupportedContext;
      const auto guard = *joined[id.value];
      if (!Nullish().statement_projections[guard.value]) throw Error::kUnsupportedContext;
      Append("(");
      Push(std::string_view(")"));
      Push(ArgumentCursor{node.arguments, 0});
      Push(std::string_view(")("));
      const auto& projection = Nullish().Projection(NullishRoot{guard});
      const auto& optional = std::get<OptionalMemberSyntax>(projection);
      const auto& member = std::get<MemberExpr>(Tree().expressions[optional.member.value].expression);
      if (std::holds_alternative<ComputedKey>(member.key)) {
        BeginExpression(optional.member);
        PrintMemberKey(member.key, true);
        Push(ExpressionOperand{optional.base, {PostfixContext::kMemberBase}});
      } else PrintNullish(projection, ExpressionObservation::kValue);
      return;
    }
    BeginHostCall(HostOperation::kCallReceiver);
    // The private array already contains the expanded arguments. Passing
    // it directly avoids iterating it twice or nesting it as one argument.
    const bool apply = node.surface == ReceiverCallSurface::kHostApply;
    Push(std::string_view(apply ? ")" : "])"));
    Push(ArgumentCursor{node.arguments, 0});
    Push(std::string_view(apply ? ", " : ", ["));
    Push(ExpressionOperand{node.receiver, {ExpressionGrammar::kAssignmentValue}});
    Push(std::string_view(", "));
    Push(ExpressionOperand{node.callee, {ExpressionGrammar::kAssignmentValue}});
  }
  void BeginHostCall(HostOperation operation) {
    const auto& binding = HostBinding(operation);
    if (binding.empty()) throw Error::kUnsupportedContext;
    Append("(0, "); Identifier(binding); Append(")(");
    Result().host_operations.Add(operation);
  }
  void Expression(ArgumentSnapshotExpr node) {
    if (node.form == ArgumentSnapshotForm::kNativeEntry) {
      if (GeneratorMethodBody()) GeneratorMethodName("arguments");
      else Append("arguments");
      return;
    }
    if (!Result().argument_snapshot_binding) throw Error::kUnsupportedContext;
    Append("(0, "); Identifier(Result().argument_snapshot_binding->name);
    Append(")(");
    if (GeneratorMethodBody()) GeneratorMethodName("arguments");
    else Append("arguments");
    Append(", [");
    Push(std::string_view("])"));
    Push(SnapshotCursor{node.slots, 0});
  }
  void PrintMemberKey(const MemberKey& key, bool optional) {
    Push(PropertyKey{key, optional});
  }
  void Member(ExprId base, const MemberKey& key, PostfixContext context = PostfixContext::kMemberBase, bool optional = false, bool statement_start = false) {
    PrintMemberKey(key, optional); Push(ExpressionOperand{base, {context}, {}, ExpressionObservation::kValue, false, statement_start});
  }
  void SuperMember(const MemberExpr& node) {
    if (generator_method_body_ && (ClassRoot() || Tree().home_object == HomeObjectBinding::kLexicalClass))
      throw Error::kUnsupportedContext;
    const auto begin = written_; Append("super");
    PrintMemberKey(node.key, false);
    Push(ProjectedExpression{node.base, begin, written_});
  }
  void Expression(const MemberExpr& node) {
    if (node.lookup == analysis::PropertyLookup::kSuper) SuperMember(node);
    else Member(node.base, node.key);
  }
  void Expression(const PrivateFieldExpr& node, PostfixContext postfix, bool statement_start,
      InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    if (private_scope_) {
      if (private_scope_->owner != PrivateFieldOwner{node.field.creator, node.field.creation} ||
          (class_root_ && class_root_->PrivateFieldOwner() != private_scope_->owner) ||
          !std::ranges::binary_search(private_scope_->ordinals, node.field.ordinal,
              [&](auto left, auto right) { return left < right; }))
        throw Error::kUnsupportedContext;
    } else if (private_fields_.empty()) throw Error::kUnsupportedContext;
    if (node.action == analysis::PrivateFieldAction::kHas) {
      Append("(");
      Run(PrivateFieldName{node.field.ordinal});
      Append(" in ");
      Push(std::string_view(")"));
      Push(ExpressionOperand{node.receiver, {ExpressionPrecedence::kShift}});
      return;
    }
    if (node.stored_value) {
      Push(ExpressionOperand{*node.stored_value, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}});
      Push(std::string_view(" = "));
    }
    Push(PrivateFieldName{node.field.ordinal, node.field.kind});
    Push(std::string_view("."));
    Push(ExpressionOperand{node.receiver, {postfix}, {}, ExpressionObservation::kValue, false, statement_start});
  }
  void Expression(const DeleteExpr& node) {
    if (Tree().strictness != Strictness::kStrict) throw Error::kUnsupportedContext;
    Append("(delete "); Push(std::string_view(")")); Member(node.base, node.key);
  }
  void Expression(AwaitExpr node) {
    Append("await ");
    Push(ExpressionOperand{node.operand, {ExpressionPrecedence::kUnary}});
  }
  void Expression(YieldExpr node, InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    // YieldExpression is assignment-level (TreeExpressionPrecedence); the
    // enclosing operand context adds grouping where the grammar needs it.
    switch (node.form) {
      case YieldForm::kDirect:
        Append("yield ");
        break;
      case YieldForm::kDelegate:
        // Ark awaits delegated yield values and forwards a rejected return
        // payload to the iterator's throw method.
        if (Tree().callable == CallableKind::kAsyncGenerator && !Original()) Result().arkts = true;
        Append("yield* ");
        break;
    }
    Push(ExpressionOperand{node.operand, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}});
  }
  void Expression(UnaryExpr node) {
    if (node.operation == TreeUnary::kClassKey) throw Error::kUnsupportedContext;
    if (node.operation == TreeUnary::kSavedPropertyKey) {
      Result().approximate = true;
      // Native computed definition performs ToPropertyKey once, including
      // Symbol and __proto__. Obtain the converted key only after that effect.
      Append("(/* APPROXIMATE: assumes standard Reflect.ownKeys */ (object => Reflect.ownKeys(object)[0])({[");
      Push(std::string_view("]: 0}))"));
      Push(ExpressionOperand{node.operand, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    Append(TreeUnaryToken(node.operation));
    // A VM value load throws for an unresolvable global; bare typeof would
    // suppress that exception. Lexical symbols retain TDZ errors, and other
    // operand syntax already obtains a value. Do not wrap those in a comma.
    if (node.operation == TreeUnary::kTypeof &&
        std::holds_alternative<GlobalNameExpr>(Tree().expressions[node.operand.value].expression)) {
      Append("(0, "); Push(std::string_view(")")); Push(node.operand);
    } else Push(ExpressionOperand{node.operand, {node.operation}, {},
        node.operation == TreeUnary::kNot ? ExpressionObservation::kTruthiness : ExpressionObservation::kValue});
  }
  void Expression(BinaryExpr node, bool statement_start = false, InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    Push(ExpressionOperand{node.right, {node.operation, OperandSide::kRight, in}});
    Push(TreeBinaryToken(node.operation));
    Push(ExpressionOperand{node.left, {node.operation, OperandSide::kLeft, in}, {}, ExpressionObservation::kValue, false, statement_start});
  }
  void Expression(LogicalExpr node, ExpressionObservation observation, bool statement_start = false,
      InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    // &&/|| preserve truthiness and short-circuit effects in a Boolean context.
    // ?? selects by nullness: removing a Boolean conversion from its left would
    // change whether the right runs. Exact-value consumers keep both operands.
    auto left = observation == ExpressionObservation::kDiscarded ? ExpressionObservation::kTruthiness : observation;
    auto right = observation;
    if (node.operation == TreeLogical::kNullish) {
      left = ExpressionObservation::kValue;
      if (observation != ExpressionObservation::kDiscarded) right = ExpressionObservation::kValue;
    }
    Push(ExpressionOperand{node.right, {node.operation, OperandSide::kRight, in}, {}, right});
    Push(TreeLogicalToken(node.operation));
    Push(ExpressionOperand{node.left, {node.operation, OperandSide::kLeft, in}, {}, left, false, statement_start});
  }
  void Expression(PatternFailureExpr) { Append("({} = null)"); }
  void Expression(NamedTdzExpr node) {
    NamedTdz(Tree().texts[node.name.value]);
  }
  void NamedTdz(std::u16string_view name) {
    // A later sibling can require ArkTS after this module member prints.
    // Use the common lexical form in both module destinations.
    if ((scope_ && IsModuleFamilyDestination(scope_->family_destination)) ||
        Names().ark_construct_spread) {
      // A legal lexical closure reads the named binding before its declaration
      // initializes it. This invokes only a private callback and triggers the
      // VM's own named TDZ, including when the public ReferenceError is replaced.
      const auto read = name == u"tdzRead" ? "tdzRead1" : "tdzRead";
      Append("((() => { const "); Append(read);
      Append(" = () => "); Identifier(name); Append("; "); Append(read);
      Append("(); let "); Identifier(name); Append(" = 0; })())");
      return;
    }
    Result().javascript_only = true;
    Append("(class "); Identifier(name); Append(" extends "); Identifier(name); Append(" {})");
  }
  void Expression(ObjectRestExpr) { throw Error::kUnsupportedContext; }
  void Expression(SequenceExpr node, ExpressionObservation observation, bool statement_start = false,
      InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    Push(ExpressionOperand{node.right, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}, {}, observation});
    Push(std::string_view(", "));
    Push(ExpressionOperand{node.left, {ExpressionGrammar::kExpression, OperandSide::kLeft, in}, {}, ExpressionObservation::kDiscarded, false, statement_start});
  }
  void Expression(MemberMutationExpr node, bool statement_start = false, InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    const auto target = [&](bool head) {
      Member(node.target.base, node.target.key, PostfixContext::kMemberBase, false, head);
    };
    if (const auto* update = std::get_if<MemberIncrement>(&node.operation)) {
      const std::string_view token = update->direction == UpdateDirection::kIncrement ? "++" : "--";
      const bool postfix = update->result == UpdateResult::kPostfix;
      if (postfix) Push(token);
      target(postfix && statement_start);
      if (!postfix) Push(token);
    } else {
      const auto& compound = std::get<MemberCompound>(node.operation);
      Push(ExpressionOperand{compound.rhs, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}});
      auto token = TreeBinaryToken(compound.operation);
      Push(std::string_view("= ")); Push(token.substr(1, token.size() - 2)); Push(std::string_view(" "));
      target(statement_start);
    }
  }
  void Expression(UpdateExpr node) {
    const auto token = node.direction == UpdateDirection::kIncrement ? "++" : "--";
    if (node.result == UpdateResult::kPostfix) Push(std::string_view(token));
    Push(SymbolName{node.symbol});
    if (node.result == UpdateResult::kPrefix) Append(token);
  }
  void Expression(ConditionalExpr node, ExpressionObservation observation, bool statement_start = false,
      InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    auto condition = node.condition;
    bool inverted = false;
    // ECMA-262 2024 13.14: only the condition's truthiness is observed. Strip
    // NOT polarity and swap the retained arms, without moving or replaying any
    // operand. This is language AST algebra, never a bytecode shape admission.
    while (const auto* unary = std::get_if<UnaryExpr>(&Tree().expressions[condition.value].expression)) {
      if (unary->operation != TreeUnary::kNot) break;
      inverted = !inverted; condition = unary->operand;
    }
    // A repeated primitive fallback can be selected once. Comparing literal
    // payloads (including Number bits) preserves signed zero and excludes
    // getters, allocations and every other observable arm.
    const auto yes = inverted ? node.alternate : node.consequent;
    const auto no = inverted ? node.consequent : node.alternate;
    const auto plain = [&](ExprId id) {
      // A recovered optional chain owns its guard, receiver and argument
      // effects. Expanding the underlying conditional would detach its call.
      return !Initializers().replacements[id.value] && !Initializers().transports[id.value] &&
          (Nullish().projections.empty() || !Nullish().projections[id.value]);
    };
    const auto& test = Tree().expressions[condition.value].expression;
    const bool nested_else = std::holds_alternative<ConditionalExpr>(Tree().expressions[no.value].expression);
    const auto branch = nested_else ? no : yes;
    const auto common = nested_else ? yes : no;
    const auto* inner = std::get_if<ConditionalExpr>(&Tree().expressions[branch.value].expression);
    const auto sameFallback = [&](ExprId id) {
      if (!plain(id) || !plain(common)) return false;
      const auto* a = std::get_if<TreeLiteral>(&Tree().expressions[id.value].expression);
      const auto* b = std::get_if<TreeLiteral>(&Tree().expressions[common.value].expression);
      return a && b && *a == *b;
    };
    const auto conjunction = [&](ExprId left, bool negate_left, ExprId right, bool negate_right,
                                 ExprId selected, ExprId fallback) {
      Push(ExpressionOperand{fallback, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}, {}, observation});
      Push(std::string_view(" : "));
      Push(ExpressionOperand{selected, {ExpressionGrammar::kAssignmentValue}, {}, observation});
      Push(std::string_view(" ? "));
      Push(BooleanOperand{{right, {TreeLogical::kAnd, OperandSide::kRight, in}, {},
                           ExpressionObservation::kTruthiness}, negate_right});
      Push(TreeLogicalToken(TreeLogical::kAnd));
      Push(BooleanOperand{{left, {TreeLogical::kAnd, OperandSide::kLeft, in}, {},
                           ExpressionObservation::kTruthiness, false, statement_start}, negate_left});
    };
    const bool swap = inner && sameFallback(inner->consequent);
    if (inner && plain(branch) && (swap || sameFallback(inner->alternate))) {
      const auto duplicate = swap ? inner->consequent : inner->alternate;
      BeginExpression(branch);
      Push(ProjectedExpression{duplicate, written_, written_, GeneratedExtent::kBoundary, {}});
      conjunction(node.condition, inverted != nested_else, inner->condition, swap,
                  swap ? inner->alternate : inner->consequent, common);
      return;
    }
    // De Morgan in a condition only: preserve short circuiting and exchange
    // branch positions without changing either operand's evaluation count.
    if (const auto* either = std::get_if<LogicalExpr>(&test);
        either && plain(condition) && either->operation == TreeLogical::kOr) {
      const auto negated = [&](ExprId id) {
        const auto* unary = std::get_if<UnaryExpr>(&Tree().expressions[id.value].expression);
        return plain(id) && unary && unary->operation == TreeUnary::kNot;
      };
      if (negated(either->left) && negated(either->right) && condition == node.condition) {
        BeginExpression(condition);
        conjunction(either->left, true, either->right, true, no, yes);
        return;
      }
    }
    // Preserve the conditional and its short-circuit arms. Each scheduled
    // operand retains its own indentation, including the loop test on reentry.
    const auto nested = [&](ExprId id) {
      return std::holds_alternative<ConditionalExpr>(Tree().expressions[id.value].expression);
    };
    const bool multiline = observation == ExpressionObservation::kTruthiness ||
        nested(condition) || nested(node.consequent) || nested(node.alternate);
    const auto separator = [&](std::string_view compact, std::string_view token) {
      Push(multiline ? token : compact);
      if (multiline) {
        Push(Indent{depth_});
        Push(std::string_view("\n"));
      }
    };
    if (multiline) ++depth_;
    // The consequent resets the In parameter. The alternate and test retain it.
    Push(ExpressionOperand{inverted ? node.consequent : node.alternate,
        {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}, {}, observation});
    separator(" : ", ": ");
    Push(ExpressionOperand{inverted ? node.alternate : node.consequent, {ExpressionGrammar::kAssignmentValue}, {}, observation});
    separator(" ? ", "? ");
    if (multiline) --depth_;
    // Omitted NOTs retain the actual condition's span. Their end actions run
    // before either branch; no node is falsely located over a swapped arm.
    for (auto id = node.condition; id != condition;) {
      BeginExpression(id);
      id = std::get<UnaryExpr>(Tree().expressions[id.value].expression).operand;
    }
    Push(ExpressionOperand{condition, {ExpressionGrammar::kConditionalTest, OperandSide::kLeft, in}, {}, ExpressionObservation::kTruthiness, false, statement_start});
  }
  void Expression(const FieldDefinitionExpr& node, ExprId id) {
    const bool prelude = static_prelude_field_ == id;
    if (!StaticBody() || (static_scope_ && !prelude)) throw Error::kUnsupportedContext;
    // Only committed expression replacements can remove the explicit
    // receiver's storage. Native syntax supplies the remaining initialized this.
    auto projected = node.receiver;
    for (;;) {
      if (Initializers().transports[projected.value]) throw Error::kUnsupportedContext;
      const auto replacement = Initializers().replacements[projected.value];
      if (!replacement) break;
      projected = *replacement;
    }
    const auto& expression = Tree().expressions[projected.value].expression;
    const auto* receiver = std::get_if<ThisExpr>(&expression);
    const auto* read = std::get_if<SymbolExpr>(&expression);
    bool available = receiver && receiver->owner == Tree().owner;
    if (read && !Initializers().ReadLiteral(projected, read->symbol))
      available = NativeReceiver(Initializers().Storage(Initializers().ReadBinding(projected, read->symbol)));
    if (!available && !receiver_aliases_.empty()) {
      if (const auto target = ReceiverAssignment(projected)) {
        auto& native = receiver_aliases_[target->value];
        if (native && native->assignment == projected) available = native->ready = true;
      }
    }
    if (!available) throw Error::kUnsupportedContext;
    if (projected != node.receiver || !receiver)
      Push(ProjectedExpression{node.receiver, written_, written_, GeneratedExtent::kBoundary, {}});
    if (prelude) {
      Append("return ");
      Push(EndStaticField{depth_ - 1});
      // Returning a value from the wrapper does not use field NamedEvaluation.
      // The ordinary expression projection retains the actual function name.
      Push(ExpressionOperand{node.value, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    if (delayed_fields_) {
      const auto* key = std::get_if<NameId>(&node.key);
      if (!key || !instance_fields_) throw Error::kUnsupportedContext;
      Append("this["); Quoted(Tree().names[key->value]); Append("] = ");
      Push(ExpressionOperand{node.value, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    WriteStaticFieldHead(node);
    const auto* literal = std::get_if<TreeLiteral>(&Tree().expressions[node.value.value].expression);
    if (literal && std::holds_alternative<UndefinedLiteral>(*literal)) {
      // A declaration without an initializer still defines an own undefined
      // data property. Omit only this inert literal, never a read/conversion;
      // retain its provenance as a zero-width event at the field's name.
      Result().expressions[node.value.value] = {written_, written_};
      return;
    }
    Append(" = ");
    // Private slot definition stores an already evaluated value. The generated
    // spelling must not become the inferred name of an anonymous class/function.
    const auto* key = std::get_if<NameId>(&node.key);
    const auto context = key ? NameContext{*key} : NameContext{PrivateFieldInferredName{}};
    Push(ExpressionOperand{node.value, {ExpressionGrammar::kAssignmentValue}, context});
  }
  void WriteStaticFieldHead(const FieldDefinitionExpr& node) {
    if (!instance_fields_) Append("static ");
    if (const auto* key = std::get_if<analysis::PrivateFieldId>(&node.key)) {
      if (!private_scope_ || private_scope_->owner != PrivateFieldOwner{key->creator, key->creation})
        throw Error::kUnsupportedContext;
      Run(PrivateFieldName{key->ordinal});
    } else if (const auto* key = std::get_if<ComputedKey>(&node.key)) {
      const auto* symbol = std::get_if<SymbolExpr>(&Tree().expressions[key->expression.value].expression);
      if (!symbol || Tree().symbols[symbol->symbol.value].kind != BindingKind::kCapture || static_field_types_)
        throw Error::kUnsupportedContext;
      Append("[");
      const auto pending = actions_.size();
      Push(ExpressionOperand{key->expression, {ExpressionGrammar::kAssignmentValue}});
      Drain(pending);
      Append("]");
    } else WritePublicFieldName(std::get<NameId>(node.key));
  }
  void Run(EndStaticField at) {
    Append(";\n");
    Run(Indent{at.depth});
    Append("})()");
    static_scope_.reset();
    static_prelude_field_.reset();
  }
  void WritePublicFieldName(NameId field_name) {
    const auto& name = Tree().names[field_name.value];
    if (static_field_types_) {
      // The pinned frontend records static slot descriptors in declaration
      // order and runs the field definitions in the same order. Preserve both
      // when giving the recovered own definition its storage type annotation.
      const auto* key = static_field_types_->FieldName(next_static_field_);
      if (!key || *key != name) throw Error::kUnsupportedContext;
      const auto& field = static_field_types_->fields.fields[next_static_field_++];
      if (field.placement != abc::SendableFieldPlacement::kStatic ||
          (!PrimitiveSendableType(field.type) && !ReferenceSendableType(field.type) &&
           !GenericSendableType(field.type)))
        throw Error::kUnsupportedContext;
      if (ClassifyMemberKey(name) == MemberKeySyntax::kIdentifier) Identifier(name);
      else Quoted(name);
      Append(": ");
      const auto append = [&](std::string_view text) { Append(text); };
      bool first = true;
      if (GenericSendableType(field.type)) {
        WriteErasedSendableGenericType(static_type_names_, append);
        first = false;
      }
      const auto reference_alias = static_type_names_ ? static_type_names_->sendable_reference_alias : std::nullopt;
      WriteSendableReferenceType(field.type, first, reference_alias, append);
      WriteSendablePrimitiveTypes(field.type, first, append);
    } else if (ClassifyObjectKey(name) == MemberKeySyntax::kIdentifier && name != u"prototype" && name != u"constructor") {
      Identifier(name);
    } else {
      Append("["); Quoted(name); Append("]");
    }
  }
  void InstallMember(const AssignmentExpr& node, ExpressionObservation observation) {
    const auto* target = std::get_if<MemberTarget>(&node.target);
    if (!family_ || Tree().identity.contract != SourceContract::kLanguageSourceV10 ||
        !target || node.lookup != analysis::PropertyLookup::kObject ||
        observation != ExpressionObservation::kDiscarded)
      throw Error::kUnsupportedContext;
    // Keep all original operands in the caller's lexical scope. The call
    // evaluates the destination, key and method once, in that order. Omit
    // the opposite accessor entirely so a preceding component survives.
    Result().approximate = true;
    if (!members_[current_].installation_warning) {
      members_[current_].installation_warning = true;
      Append("/* APPROXIMATE: method installations assume standard Object intrinsics and enumerable, "
             "configurable properties. Prototype members may be non-enumerable. "
             "Method names and home objects may differ. */ ");
    }
    Append("((o, k, f) => ({}).constructor.defineProperty(o, k, { __proto__: null, ");
    switch (node.installation) {
      case MemberInstallation::kMethod: Append("value: f, writable: true"); break;
      case MemberInstallation::kGetter: Append("get: f"); break;
      case MemberInstallation::kSetter: Append("set: f"); break;
      default: throw Error::kUnsupportedContext;
    }
    Append(", enumerable: true, configurable: true }))(");
    Push(std::string_view(")"));
    ExpressionOperand method{node.value, {ExpressionGrammar::kAssignmentValue}};
    method.installation = node.installation;
    Push(method);
    Push(std::string_view(", "));
    if (const auto* name = std::get_if<NameId>(&target->key)) Push(QuotedKey{*name});
    else Push(ExpressionOperand{std::get<ComputedKey>(target->key).expression, {ExpressionGrammar::kAssignmentValue}});
    Push(std::string_view(", "));
    Push(ExpressionOperand{target->base, {ExpressionGrammar::kAssignmentValue}});
  }
  void InstalledValue(ExprId id, MemberInstallation installation) {
    const auto* function = std::get_if<FunctionExpr>(&Tree().expressions[id.value].expression);
    if (!family_ || !function) throw Error::kUnsupportedContext;
    const auto child = std::lower_bound(owners_.begin(), owners_.end(), function->child,
        [](const auto& item, FunctionOwnerId owner) { return item.owner < owner; });
    if (child == owners_.end() || child->owner != function->child) throw Error::kUnsupportedContext;
    const auto& method = family_->members[child->member].tree;
    if (method.home_object != HomeObjectBinding::kNone && method.home_object != HomeObjectBinding::kObject)
      throw Error::kUnsupportedContext;
    if (installation != MemberInstallation::kMethod) {
      const auto count = installation == MemberInstallation::kGetter ? 0U : 1U;
      if (method.callable != CallableKind::kMethod || method.parameters.size() != count ||
          (count && method.parameters.front().rest)) throw Error::kUnsupportedContext;
    }
    const auto parent = current_;
    current_ = child->member;
    members_[current_].detached_home = true;
    Push(BeginFunction{false, {}, ObjectMethodForm::kInstalledValue});
    current_ = parent;
  }
  void Expression(const AssignmentExpr& node, bool statement_start = false, InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    const auto* symbol = std::get_if<SymbolTarget>(&node.target);
    Push(ExpressionOperand{node.value, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in},
        symbol ? NameContext{Tree().symbols[Initializers().Storage(symbol->symbol).value].name} : NameContext{}});
    Push(std::string_view(" = "));
    if (symbol) { WriteThrough(symbol->symbol); Push(SymbolName{symbol->symbol}); }
    else {
      const auto& member = std::get<MemberTarget>(node.target);
      if (node.lookup == analysis::PropertyLookup::kSuper)
        SuperMember(MemberExpr{member.base, member.key, node.lookup});
      else Member(member.base, member.key, PostfixContext::kMemberBase, false, statement_start);
    }
  }
  bool PlainValueCallee(ExprId id) {
    // Validated ScopeKind has no object/with alternative, and strict source
    // cannot introduce with. These declarative/module/global references supply
    // undefined as call receiver (ECMA-262 EvaluateCall/WithBaseObject).
    // Do not infer this from an opcode, or from the pre-projection spelling.
    if (Tree().strictness != Strictness::kStrict ||
        Initializers().transports[id.value] || Initializers().replacements[id.value]) return false;
    const auto& expression = Tree().expressions[id.value].expression;
    if (const auto* read = std::get_if<SymbolExpr>(&expression)) {
      if (Initializers().ReadLiteral(id, read->symbol)) return false;
      const auto binding = Initializers().ReadBinding(id, read->symbol);
      const auto storage = Initializers().Storage(binding);
      return Tree().names[Tree().symbols[storage.value].name.value] != u"eval";
    }
    if (const auto* global = std::get_if<GlobalNameExpr>(&expression))
      return Tree().names[global->name.value] != u"eval";
    return false;
  }
  void CallArguments(const CallExpr& call, std::optional<NullishEffectId> effects = {},
      std::optional<ExprId> guarded_prefix = {}, bool mark_activation = false) {
    if (call.array_arguments) {
      if (effects || guarded_prefix || mark_activation) throw Error::kUnsupportedContext;
      Push(ArrayArgumentCursor{*call.array_arguments});
    } else if (effects || guarded_prefix || mark_activation) {
      if (!call.arguments.count) throw Error::kUnsupportedContext;
      Push(GuardedArguments{call.arguments, effects, guarded_prefix, mark_activation});
    }
    else Push(ArgumentCursor{call.arguments, 0});
  }
  void Expression(const CallExpr& node, bool statement_start = false) {
    // A guarded member call has only the native optional-call spelling.
    if (node.reference == CallReference::kGuardedMember) {
      Site(TreePrintSite::kGuardedMemberCall);
      throw Error::kUnsupportedContext;
    }
    if(!node.array_arguments&&node.arguments.count) {
      const auto object=Tree().arguments[node.arguments.first];
      if(const auto* site=std::get_if<TemplateObjectExpr>(&Tree().expressions[object.value].expression)) {
        if(!site->quasis||site->quasis->size()!=node.arguments.count||!TaggedTemplates(Tree().identity.contract))throw Error::kUnsupportedContext;
        Push(EndExpression{object});
        Push(std::string_view("`"));
        for(std::size_t q=site->quasis->size();q-->0;){Push(TemplateChunk{object,static_cast<std::uint32_t>(q)});if(q){Push(std::string_view("}"));Push(ExpressionOperand{Tree().arguments[node.arguments.first+q],{ExpressionGrammar::kExpression}});Push(std::string_view("${"));}}
        Push(std::string_view("`"));
        Push(TemplateStart{object});
        if(node.reference==CallReference::kValue&&!PlainValueCallee(node.callee)){Push(std::string_view(")"));Push(node.callee);Push(std::string_view("(0, "));}
        else Push(ExpressionOperand{node.callee,{PostfixContext::kCallCallee},{},ExpressionObservation::kValue,false,statement_start});
        return;
      }
    }

    if (node.reference == CallReference::kValue && !PlainValueCallee(node.callee)) {
      Append("(0, ");
      Push(std::string_view(")"));
      CallArguments(node);
      Push(std::string_view(")("));
      // Value projection also preserves indirect eval for an identifier named
      // eval. Never omit it merely because a lexical callee looks callable.
      Push(node.callee);
    } else {
      Push(std::string_view(")"));
      CallArguments(node);
      Push(std::string_view("("));
      Push(ExpressionOperand{node.callee, {PostfixContext::kCallCallee}, {}, ExpressionObservation::kValue, false, statement_start});
    }
  }
  void Expression(const ConstructExpr& node) {
    const auto* array = std::get_if<ArrayArguments>(&node.arguments);
    if (array && array->form == ArrayArgumentForm::kHostConstructApply) {
      BeginHostCall(HostOperation::kConstructApply);
      Push(std::string_view(")"));
      Push(ExpressionOperand{array->array, {ExpressionGrammar::kAssignmentValue}});
      Push(std::string_view(", "));
      Push(ExpressionOperand{node.constructor, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    const bool projected = array && array->form == ArrayArgumentForm::kCommonJsConstructSpread;
    if (projected || (array && array->form == ArrayArgumentForm::kArkConstructSpread)) {
      const auto& elements = std::get<ArrayExpr>(Tree().expressions[array->array.value].expression).elements;
      const auto slots = std::span(Tree().arguments).subspan(elements.first, elements.count);
      const bool spread = std::ranges::any_of(slots, [&](ExprId id) {
        return std::holds_alternative<ArraySpreadElement>(
            std::get<ArrayElement>(Tree().expressions[id.value].expression).element);
      });
      if (!spread) throw Error::kUnsupportedContext;
      if (projected) {
        if (!scope_ || scope_->family_destination != FamilySourceDestination::kCommonJs ||
            Tree().identity.contract != SourceContract::kLanguageSourceV10 || scope_->construct_apply_binding)
          throw Error::kUnsupportedContext;
        Append("/* APPROXIMATE: JavaScript new may skip the construct trap of a Proxy with a non-constructible target. */ ");
        Result().approximate = true;
      } else Result().arkts = true;
    }
    Append("new ");
    Push(std::string_view(")"));
    if (const auto* arguments = std::get_if<ArgumentRange>(&node.arguments)) Push(ArgumentCursor{*arguments, 0});
    else Push(ArrayArgumentCursor{std::get<ArrayArguments>(node.arguments).array});
    Push(std::string_view("("));
    Push(ExpressionOperand{node.constructor, {PostfixContext::kConstructor}});
  }
  void Expression(const SuperCallExpr& node) {
    if (Tree().callable != CallableKind::kDerivedConstructor || !ClassRoot() ||
        (node.source != analysis::SuperArgumentSource::kExplicit &&
         !(node.source == analysis::SuperArgumentSource::kInvocationFrame &&
           Tree().parameter_form == ParameterForm::kInvocationRest &&
           std::holds_alternative<SpreadArguments>(node.arguments))))
      throw Error::kUnsupportedContext;
    Append("super(");
    Push(std::string_view(")"));
    if (const auto* range = std::get_if<ArgumentRange>(&node.arguments)) Push(ArgumentCursor{*range, 0});
    else {
      Append("...");
      Push(ExpressionOperand{std::get<SpreadArguments>(node.arguments).iterable, {ExpressionGrammar::kAssignmentValue}});
    }
  }
  void Expression(EmptyArrayExpr) { Append("[]"); }
  void Expression(ArrayExpr node) {
    if (node.elements.count == 1) {
      const auto id = Tree().arguments[node.elements.first];
      const auto& element = std::get<ArrayElement>(Tree().expressions[id.value].expression);
      if (element.spread_start) {
        Result().approximate = true;
        Append("/* APPROXIMATE: assumes a valid starting array length and no inherited indexed setters. "
               "Iterator closing and overflow may differ. */ "
               "((a, n, xs) => { a.length = n; for (const x of xs) a[a.length] = x; return a; })([], ");
        Push(std::string_view(")"));
        Push(ArgumentCursor{node.elements, 0});
        return;
      }
    }
    Append("["); Push(std::string_view("]"));
    auto commas = std::uint64_t{node.trailing_elisions};
    if (node.elements.count && (commas || std::holds_alternative<ArrayElision>(
        std::get<ArrayElement>(Tree().expressions[Tree().arguments[node.elements.first + node.elements.count - 1].value].expression).element)))
      ++commas;
    if (commas) Push(ArrayCommas{commas});
    Push(ArgumentCursor{node.elements, 0});
  }
  void Expression(const ArrayElement& node) {
    if (node.elisions_before) { Run(ArrayCommas{node.elisions_before}); Append(" "); }
    if (const auto* value = std::get_if<ArrayValueElement>(&node.element)) Push(ExpressionOperand{value->value, {ExpressionGrammar::kAssignmentValue}});
    else if (const auto* spread = std::get_if<ArraySpreadElement>(&node.element)) {
      if (node.spread_start) {
        Push(ExpressionOperand{spread->iterable, {ExpressionGrammar::kAssignmentValue}});
        Push(std::string_view(", "));
        Push(ExpressionOperand{*node.spread_start, {ExpressionGrammar::kAssignmentValue}});
        return;
      }
      Append("..."); Push(ExpressionOperand{spread->iterable, {ExpressionGrammar::kAssignmentValue}});
    }
  }
  void Expression(EmptyObjectExpr, bool grouped = true) { Append(grouped ? "({})" : "{}"); }
  void Expression(const ClassExpr& node, ExprId expression, NameContext inferred_name, const ExpressionOperand& operand) {
    if (!node.definition) throw Error::kUnsupportedContext;
    // Identifier initialization/assignment performs NamedEvaluation without
    // adding an immutable inner class binding. Other naming contexts use the
    // common lexical plan, which proves no actual reference is shadowed.
    const bool property = std::holds_alternative<PropertyInferredName>(inferred_name);
    if (property && (!node.definition->name.empty() || node.definition->initializer_site))
      throw Error::kUnsupportedContext;
    const bool inferred = property || ContextName(inferred_name) == node.definition->name;
    const auto name = Names().Lookup(*node.definition);
    const bool known = !std::holds_alternative<std::monostate>(operand.context.parent);
    const bool grouped = ReadableGrouping(TreeExpression{node},
        {operand.context, operand.statement_start}, ExpressionHeadFacts(TreeExpression{node})).Parenthesized();
    if (inferred && known && grouped) { Append("("); Push(std::string_view(")")); }
    ClassCreation(node, expression, inferred ? ClassPrintForm::kInferredExpression :
        name.named ? (known && !grouped ? ClassPrintForm::kBareNamedExpression : ClassPrintForm::kNamedExpression) : ClassPrintForm::kExpression);
  }
  void ClassCreation(const ClassExpr& node, ExprId expression, ClassPrintForm form) {
    if (node.definition && node.definition->sendable_module_declaration &&
        (!ProgramBody() || form != ClassPrintForm::kDeclaration))
      throw Error::kUnsupportedContext;
    if (node.definition && (node.definition->sendable_needs_name ||
        node.definition->sendable_module_declaration ||
        (node.definition->class_self && node.definition->class_self->certificate))) {
      const auto name = Names().Lookup(*node.definition);
      // A certified inner reference requires an actual native name. The
      // existing name plan must still prove that adding it shadows no other
      // capture/global reference in any constructor/member/initializer family.
      if (!name.named) throw Error::kUnsupportedContext;
      if (form != ClassPrintForm::kDeclaration &&
          form != ClassPrintForm::kDerivedBody &&
          form != ClassPrintForm::kBareNamedExpression)
        form = ClassPrintForm::kNamedExpression;
    }
    // Final preparation and the family's original-barrier verification own
    // admission. Printing checks the actual creator and lexical destination;
    // a descendant is not a different class-emission language.
    if (!node.definition || !node.definition->DraftPrepared() || node.definition->identity != Tree().identity ||
        node.definition->creation.creator != Tree().method) throw Error::kUnsupportedContext;
    Result().arkts |= node.key_timing == ClassKeyTiming::kArk;
    if (node.heritage) {
      if (node.definition->callable != CallableKind::kDerivedConstructor) throw Error::kUnsupportedContext;
      // NamedEvaluation sets .name but does not introduce the immutable
      // constructor binding required by a saved invocation function.
      if (form == ClassPrintForm::kInferredExpression && !Names().constructor_names.empty()) {
        const auto& family = node.definition->constructor->Family();
        if (Names().constructor_names.contains(&family.members[family.root.value].tree))
          form = ClassPrintForm::kNamedExpression;
      }
      if (form == ClassPrintForm::kNamedExpression || form == ClassPrintForm::kBareNamedExpression || form == ClassPrintForm::kDeclaration) {
        Append(form == ClassPrintForm::kNamedExpression ? "(class " : "class ");
        Identifier(node.definition->name); Append(" extends ");
      }
      else {
        if (form == ClassPrintForm::kExpression) { Append("({["); Quoted(node.definition->name); Append("]: "); }
        Append("class extends ");
      }
      if (node.key_timing == ClassKeyTiming::kSaved) {
        if (!ClassStackAvailable()) throw Error::kResourceLimit;
        if (current_ >= class_key_cache_.size() || !class_key_cache_[current_] || !cached_class_keys_.empty() ||
            !node.keys.count || !scope_ || scope_->family_destination != FamilySourceDestination::kCommonJs)
          throw Error::kUnsupportedContext;
        // Finish all conversions before superclass validation can run a Proxy trap. Assign
        // the entire tuple last, so a nested class in an operand cannot overwrite a key.
        Result().javascript_only = true;
        Append("("); GeneratorMethodName("classKeys"); Append(" = [");
        const auto keys = std::span(Tree().arguments).subspan(node.keys.first, node.keys.count);
        const auto operand = [&](ExprId id) {
          const auto pending = actions_.size(), owner = current_, depth = depth_;
          Push(ExpressionOperand{id, {ExpressionGrammar::kAssignmentValue}});
          Drain(pending);
          current_ = owner;
          depth_ = depth;
        };
        operand(*node.heritage);
        for (const auto id : keys) {
          const auto* key = std::get_if<UnaryExpr>(&Tree().expressions[id.value].expression);
          if (!key || key->operation != TreeUnary::kSavedPropertyKey) throw Error::kUnsupportedContext;
          Append(", "); operand(id);
        }
        Append("], "); GeneratorMethodName("classKeys"); Append("[0])");
        cached_class_keys_ = keys;
        Run(DerivedClassBody{node.definition, expression, form, false});
        if (cached_class_index_ != keys.size()) throw Error::kUnsupportedContext;
        cached_class_keys_ = {};
        cached_class_index_ = 0;
        return;
      }
      const auto& base = Tree().expressions[node.heritage->value].expression;
      const auto* global = std::get_if<GlobalNameExpr>(&base);
      const auto* symbol = std::get_if<SymbolExpr>(&base);
      const bool grouped = Initializers().replacements[node.heritage->value] ||
          Initializers().transports[node.heritage->value] ||
          !((symbol && !Initializers().ReadLiteral(*node.heritage, symbol->symbol)) ||
            (global && !global->value));
      if (grouped) Append("(");
      Push(DerivedClassBody{node.definition, expression, form, grouped}); Push(*node.heritage);
    } else ClassPart(*node.definition, form, expression);
  }
  void Run(const DerivedClassBody& body) {
    if (body.grouped) Append(")");
    ClassPart(*body.definition, ClassPrintForm::kDerivedBody, body.expression);
    if (body.form == ClassPrintForm::kNamedExpression) Append(")");
    else if (body.form == ClassPrintForm::kExpression) { Append("})["); Quoted(body.definition->name); Append("]"); }
  }
  void ClassPart(const ClassTree& definition, ClassPrintForm form, ExprId expression) {
    if (!ClassStackAvailable()) throw Error::kResourceLimit;
    const ClassCaptureDestination parent{Tree(), expression};
    HostOperationSet class_host_operations;
    auto emitted = PrintClassPart(definition, *output_, scope_, depth_,
        form, &parent, &Names(), this, ActiveConcurrentProof(),
        script_body_ ? &class_host_operations : nullptr);
    if (const auto* error = std::get_if<TreePrintFailure>(&emitted)) throw *error;
    if (const auto* failure = std::get_if<FamilyPrepareFailure>(&emitted)) {
      const auto route = FamilyRouteFailure(*failure);
      switch (route.failure_class) {
        case RouteFailureClass::kMemoryLimit: throw Error::kResourceLimit;
        case RouteFailureClass::kWorkLimit: throw Error::kWorkLimit;
        case RouteFailureClass::kOutputFailure: throw Error::kWrite;
        case RouteFailureClass::kUnsupported: case RouteFailureClass::kUnproved:
        case RouteFailureClass::kInvalidInput: case RouteFailureClass::kInvariantViolation:
          throw Error::kUnsupportedContext;
      }
    }
    auto positions = std::get<PrintedClassTree>(std::move(emitted));
    Result().incomplete |= positions.incomplete;
    Result().approximate |= positions.approximate;
    Result().arkts |= positions.arkts;
    Result().javascript_only |= positions.javascript_only;
    if (script_body_) {
      // Record scripts publish source and host requirements without position maps.
      Result().host_operations.Merge(class_host_operations);
      written_ += positions.bytes;
      return;
    }
    const auto retain = [&](PrintedFunction function, std::size_t offset) {
      TreePrintSiteScope site(TreePrintSite::kClassMemberRetention);
      auto& retained = Result().class_members;
      if (retained.size() == retained.capacity()) {
        const auto capacity = retained.capacity();
        if (capacity > std::numeric_limits<std::size_t>::max() / 2) {throw Error::kResourceLimit;}
        const auto next = capacity ? capacity * 2 : 1;
        retained.reserve(next);
        // The old allocation was live during reserve and is now gone.
      }
      function.enclosing_offset = written_ + offset;
      Result().host_operations.Merge(function.host_operations);
      retained.push_back(std::move(function));
    };
    for (auto& member : positions.members)
      for (auto& function : member.positions.members) retain(std::move(function), member.offset);
    if (positions.initializer) {
      const auto offset = positions.initializer->enclosing_offset;
      retain(std::move(*positions.initializer), offset);
    }
    if (positions.instance_fields) {
      const auto offset = positions.instance_fields->enclosing_offset;
      retain(std::move(*positions.instance_fields), offset);
    }
    written_ += positions.bytes;
    positions = {};
  }
  void Expression(FunctionExpr node, bool grouped, std::optional<std::u16string_view> declaration = {},
      bool native_sendable = false) {
    if (!family_) throw Error::kUnsupportedContext;
    const auto child = std::lower_bound(owners_.begin(), owners_.end(), node.child,
        [&](const auto& item, FunctionOwnerId owner) { return item.owner < owner; });
    if (child == owners_.end() || child->owner != node.child) throw Error::kUnsupportedContext;
    const auto parent = current_; current_ = child->member;
    if (members_[parent].detached_home && IsArrowCallable(Tree().callable)) members_[current_].detached_home = true;
    if (native_sendable && !SendableFunction()) throw Error::kUnsupportedContext;
    Push(BeginFunction{grouped,declaration}); current_ = parent;
  }
  void AccessorPrefix(abc::ClassMethodKind kind) {
    if (const auto arity = ClassAccessorArity(kind)) {
      if (Tree().callable != CallableKind::kMethod || Tree().parameters.size() != *arity ||
          (*arity && Tree().parameters.front().rest))
        throw Error::kUnsupportedContext;
      Append(kind == abc::ClassMethodKind::kGetter ? "get " : "set ");
    }
  }
  void Run(BeginFunction start) {
    // Extracting a concise method changes its home. Reject super in that
    // method and every arrow inheriting it, including nested arrows.
    if (family_ && members_[current_].detached_home &&
        std::ranges::any_of(Tree().expressions, [](const auto& node) {
          return SuperPropertyBase(node.expression) || std::holds_alternative<SuperCallExpr>(node.expression);
        })) throw Error::kUnsupportedContext;
    // A qualified cleanup is emitted with Ark's inline iterator-close and
    // finally semantics. ECMAScript may route a cleanup failure differently.
    if (const auto* original = Original(); original && original->iterations &&
        !original->iterations->retained_returns.empty())
      Result().arkts = true;
    if (static_fields_ && family_ && family_->parents[current_] &&
        family_->parents[current_]->function == family_->root) {
      const auto child = current_;
      const auto parent = *family_->parents[child];
      current_ = parent.function.value;
      if (parent.expression.value >= Tree().expressions.size()) throw Error::kUnsupportedContext;
      const auto* creation = std::get_if<FunctionExpr>(&Tree().expressions[parent.expression.value].expression);
      if (!creation || creation->child != family_->members[child].tree.owner) throw Error::kUnsupportedContext;
      const auto captures = creation->captures;
      for (std::uint32_t i = 0; i < captures.count; ++i) {
        const auto original = Tree().closure_captures[captures.first + i];
        const auto stored = Initializers().Storage(original);
        if (original != stored || receiver_aliases_.empty() || !ReceiverReady(stored)) CheckStaticBinding(stored);
      }
      current_ = child;
    }
    if (Tree().sendable) {
      if (Tree().sendable->literal) {
        const auto* site = ClassRoot() ? class_root_->Constructor() : nullptr;
        if (!site || site->creation.kind != abc::ClassKind::kSendable ||
            Tree().sendable != SendableDirective{site->target, site->creator, site->pc,
                site->creation.constructor, site->creation.literal}) throw Error::kUnsupportedContext;
      } else if (ClassRoot() || ProgramBody()) {
        throw Error::kUnsupportedContext;
      } else if (!Tree().self && Tree().inferred_name &&
          !Tree().names[Tree().inferred_name->value].empty()) {
        // An explicit name changes lookup in nested closures as well as in
        // this body. Consume the same printed-scope proof as ordinary names.
        if (!Names().CanNameFunction(Tree())) throw Error::kUnsupportedContext;
      }
      Result().arkts = true;
    }
    if (Tree().concurrent) {
      const auto& directive = *Tree().concurrent;
      ConcurrentPrint::Directive(directive);
      if (!Tree().modules.empty() && Tree().phased_defaults) {
        concurrent_owner_ = current_;
        concurrent_parameters_ = PlanParameterProjection(Tree(), Initializers(), Names(), scope_);
      }
      if (!MatchesConcurrentCaptureSyntax(Tree(), true) ||
          (Tree().self && Tree().self_form == SelfForm::kCreationBinding)) {
        ConcurrentFailure failure;
        failure.kind = ConcurrentError::kCaptures;
        failure.method = Tree().method;
        ConcurrentRefusal(failure);
      }
    }

    if (const auto* selection = CloseSelection()) {
      if (close_emissions_.empty()) close_emissions_.resize(family_ ? family_->members.size() : 1);
      close_emissions_[current_].sites.resize(selection->reads.size() + selection->returns.size() +
          (selection->live ? selection->live->reads.size() + Initializers().frame_markers.size() +
              Initializers().frame_resets_before.size() + Initializers().frame_resets_return.size() +
              Initializers().frame_transfers_before.size() + Initializers().frame_transfers_return.size() +
              Initializers().frame_resets_after.size() + Initializers().frame_capture_handlers.size() +
              Initializers().frame_predicate_resets.size() : 0));
      Result().incomplete |= selection->live && Initializers().frame_markers.empty() &&
          Initializers().frame_transfers_before.empty() && Initializers().frame_transfers_return.empty();
      Result().incomplete |= !selection->returns.empty() && !Initializers().frame_returns_verified;
    }
    if(start.declaration && family_)members_[current_].name = FunctionNameForm::kInferred;
    if (family_) {
      if (members_[current_].printed) throw Error::kUnsupportedContext;
      members_[current_].printed = true; draft_.functions[current_].begin = written_;
    }
    if (!retain_family_positions_) {
      if (family_) PositionStorage([](auto& rows, auto& spare) { rows.swap(spare); });
      PreparePositionTables();
      PrepareLocations();
    }
    if (Tree().ImplicitConstructor()) {
      if (!ClassRoot() || !class_root_->Constructor() || Tree().callable != CallableKind::kDerivedConstructor ||
          Result().incomplete || !Tree().captures.empty() || !Tree().modules.empty()) throw Error::kUnsupportedContext;
      const auto begin = written_;
      Run(Indent{depth_}); Append("/* implicit default constructor */");
      const GeneratedRange range{begin, written_};
      for (auto& at : Result().parameters) at = range;
      for (auto& at : Result().expressions) at = range;
      for (auto& at : Result().statements) at = range;
      for (auto& at : Result().anchors) at = begin;
      Run(EndFunction{start.grouped}); return;
    }
    if (const auto* original = Original(); original && original->iterations &&
        std::ranges::any_of(original->iterations->retained_returns,
            [](const auto& route) { return route.shared_rethrow; })) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE): if return-path cleanup throws, Ark may resume "
             "the loop through its inner catch. JavaScript exits through finally. */ ");
    }
    if (Tree().repeated_receiver_frame) {
      Result().approximate = true;
      Append("/* APPROXIMATE: repeated receiver frames at PC ");
      Append(std::to_string(Tree().repeated_receiver_frame->value));
      Append(" share a read-only this binding. Assumes successful allocations and no dynamic scope inspection. */ ");
    }
    if (Tree().approximate_rest_close) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE): a failed array rest write may close the iterator "
             "here. The original propagates that write failure without closing it. */ ");
    }
    if (!Tree().assumed_parent_reads.empty()) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE) Out-of-range lexical receiver reads at input PCs");
      for (const auto pc : Tree().assumed_parent_reads) {
        Append(" ");
        Append(std::to_string(pc.value));
      }
      Append(". Assumes the parent slot used for the same property. Actual invalid-slot behavior is unknown. */ ");
    }
    if (Tree().approximate_import_branch) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE): branch selection assumes the eager package import resolves to "
             "the unique constant export in this ABC without hot replacement. Other resolutions may take a different path. */ ");
    }
    if (Tree().approximate_resume) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE): await uses NEXT (2) on fulfillment and THROW (1) on rejection. "
             "The dynamic comparison is retained. A synchronous failure while suspending may also enter the catch. */ ");
    }
    if (Tree().approximate_async_prelude) {
      Result().approximate = true;
      Append(ProgramBody() ?
             "/* 近似恢复 (APPROXIMATE): a binding write before async entry may throw synchronously "
             "in the ABC. Here it can reject module evaluation. */ " :
             "/* 近似恢复 (APPROXIMATE): an exception before async entry can escape synchronously "
             "in the ABC. Here it rejects the returned Promise. */ ");
    }
    if (AsyncDelegateCleanup()) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE): async delegate return cleanup may run again "
             "if cleanup throws into the original handler. */ ");
    }
    if (SuspendsDuringReturn()) {
      Result().approximate = true;
      Append("/* 近似恢复 (APPROXIMATE): during return(), Ark may wrap a suspended iterator "
             "result in a completed result. JavaScript exposes the suspended result directly. */ ");
    }
    if (const auto* approximate_frame = FrameApproximation()) {
      const auto& binding = *approximate_frame;
      Append("/* 近似恢复 (APPROXIMATE): ordinary lexical bindings are assumed after "
             "exceptional frame changes; ");
      Append(binding.approximation_at_join
          ? "unresolved frame join at input PC " : "first unresolved read at input PC ");
      Append(std::to_string(binding.ordinary_frame_approximation->value));
      if (binding.approximation_at_join && binding.frame_slot_range) {
        Append(". A read at input PC ");
        Append(std::to_string(binding.frame_slot_range->pc.value));
        Append(" exceeds an alternate frame's slot capacity. Reads, writes and closures use the ordinary frame. */ ");
      } else {
        if (!binding.assumed_writes.empty()) {
          Append(". These writes use the ordinary capture depth. An exceptional path may update a different variable");
          for (const auto& write : binding.assumed_writes) {
            Append(". Input PC ");
            Append(std::to_string(write.pc.value));
            Append(", slot ");
            Append(std::to_string(write.slot.value));
            Append(", ordinary depth ");
            Append(std::to_string(write.ordinary.value));
            Append(", alternate depth ");
            Append(std::to_string(write.alternate.value));
          }
        } else if (binding.approximation_at_join) Append(". Alternate lexical write destinations are not reproduced");
        Append(". Alternate physical-frame reads, including native out-of-range/internal-frame "
               "behavior, are not reproduced. */ ");
      }
    }
    if (Result().incomplete) {
      if (Tree().conditional_binding_join) {
        Append("/* INCOMPLETE: lexical binding after caught iterator close, input PC ");
        Append(std::to_string(Tree().conditional_binding_join->join.value));
        if (const auto access = Tree().close_frame_entry_access) {
          Append(". A close path accesses the module entry environment at input PC ");
          Append(std::to_string(access->value));
        }
        Append(". */");
      } else {
        Append("/* INCOMPLETE: partial decompilation; not executable-equivalent. */");
      }
      // Nested function expressions can follow return/throw. A newline inside
      // this annotation would insert a semicolon before the recovered value.
      Append(family_ && current_ != family_->root.value ? " " : "\n");
    }
    if (ProgramBody()) {
      if(script_body_)Append("\"use strict\";\n");
      Push(EndFunction{start.grouped}); PushModuleBody(depth_); return;
    }
    if (ClassRoot()) {
      const auto* member = class_root_->DefinedMember();
      const auto key = member ? member->computed_key : std::nullopt;
      if (key != (class_key_ ? std::optional{class_key_->use} : std::nullopt)) throw Error::kUnsupportedContext;
      Run(Indent{depth_});
      const auto buffered_name = class_root_->Name();
      if (class_root_->ApproximateMethodName()) {
        if (!scope_ || !scope_->module_enclosure || scope_->module_enclosure->Identity() != Tree().identity ||
            !IsModuleFamilyDestination(scope_->family_destination)) throw Error::kUnsupportedContext;
        Result().approximate = true;
        Append("/* 近似恢复 (APPROXIMATE): Native syntax changes the function .name. "
               "The property key is unchanged. */ ");
      }
      const bool keyword_key = !class_root_->Constructor() && !member && !class_root_->ArkLiteralName() &&
          !IsSourceIdentifier(buffered_name) && ClassifyMethodKey(buffered_name) == MemberKeySyntax::kIdentifier;
      // Buffered members follow the constructor or another method. Consume a
      // separator after that body so es2panda's ParseClassElement lexes the
      // next method key with KEYWORD_TO_IDENT and retains its runtime name.
      if (keyword_key) Append("; ");
      if (!class_root_->Constructor() && class_root_->Placement() == abc::ClassPlacement::kStatic) Append("static ");
      if (Tree().callable == CallableKind::kAsyncMethod || Tree().callable == CallableKind::kAsyncGenerator)
        Append("async ");
      if (IsGeneratorCallable(Tree().callable)) Append("*");
      AccessorPrefix(class_root_->MemberKind());
      if (const auto* site = class_root_->TemplateSite()) {
        if (!private_scope_ || class_root_->PrivateFieldOwner() != private_scope_->owner ||
            !std::ranges::binary_search(private_scope_->ordinals, site->slot.value))
          throw Error::kUnsupportedContext;
        Append("#method");
        Append(std::to_string(site->slot.value));
        if (!private_scope_->installed_methods) {
          Result().incomplete = true;
          Result().arkts = true;
        }
      } else if (class_key_) {
        written_ += class_key_->write(class_key_->context, written_);
      } else if (class_root_->ArkLiteralName()) {
        if (!scope_ || !scope_->module_enclosure ||
            !IsModuleFamilyDestination(scope_->family_destination))
          throw Error::kUnsupportedContext;
        Quoted(class_root_->Name());
        Result().arkts = true;
      } else if (keyword_key) {
        Identifier(buffered_name);
      } else {
        const auto name = class_root_->Name();
        if (!class_root_->Constructor() && !member && !name.empty() && !IsSourceIdentifier(name)) {
          // This buffered template already carries the key as its runtime
          // name. Ark would erase it when recompiling the quoted spelling.
          if (scope_ && scope_->module_enclosure &&
              Tree().identity.contract == SourceContract::kLanguageSourceV10 &&
              scope_->module_enclosure->Identity() == Tree().identity &&
              scope_->family_destination == FamilySourceDestination::kArkTsModule &&
              class_root_->MemberKind() == abc::ClassMethodKind::kOrdinary &&
              ClassifyMethodKey(name) == MemberKeySyntax::kQuoted) {
            Result().approximate = true;
            Append("/* 近似恢复 (APPROXIMATE): Ark may erase the function .name of this "
                   "quoted method on recompilation. The property key is unchanged. */ ");
          } else {
            Result().javascript_only = true;
          }
        }
        Key(name);
      }
      Append("(");
    } else if (IsMethodCallable(Tree().callable) != (start.method != ObjectMethodForm::kNone)) {
      throw Error::kUnsupportedContext;
    } else if (start.method != ObjectMethodForm::kNone) {
      if (Tree().self || Tree().invocation != InvocationForm::kDeclared ||
          (Tree().callable != CallableKind::kMethod && Tree().callable != CallableKind::kAsyncMethod &&
           Tree().callable != CallableKind::kGeneratorMethod)) throw Error::kUnsupportedContext;
      if (start.method == ObjectMethodForm::kNamedValue || start.method == ObjectMethodForm::kInstalledValue) {
        // Keep a native callable of the original kind. Extracting the fresh
        // own data property preserves the method name without an ambient call.
        // Extraction would replace the literal home used by super. Arrows
        // inheriting an object home are not admitted by family preparation.
        if (start.method == ObjectMethodForm::kNamedValue &&
            (!Tree().inferred_name || Tree().home_object != HomeObjectBinding::kObject ||
            std::ranges::any_of(Tree().expressions, [](const auto& node) {
              return SuperPropertyBase(node.expression).has_value();
            })))
          throw Error::kUnsupportedContext;
        Append("({");
        if (Tree().callable == CallableKind::kAsyncMethod) Append("async ");
        if (Tree().callable == CallableKind::kGeneratorMethod) Append("*");
        // The effect-free sequence requests runtime name setting even on
        // frontends that buffer a constant method key and erase its spelling.
        Append("[(0, "); Quoted(Tree().inferred_name ? std::u16string_view(Tree().names[Tree().inferred_name->value]) : u""); Append(")]");
      } else if (!NativeName()) throw Error::kUnsupportedContext;
      Append("(");
    } else if (start.declaration || (Tree().self && Tree().self_form == SelfForm::kNamedFunction) ||
               (family_ && members_[current_].name == FunctionNameForm::kExplicit)) {
      if (start.declaration && (!AllowsNamedSelf(Tree().callable) || !Tree().inferred_name ||
          Tree().names[Tree().inferred_name->value] != *start.declaration || Tree().self))
        throw Error::kUnsupportedContext;
      if (start.grouped) Append("(");
      Append(Tree().callable == CallableKind::kAsyncGenerator ? "async function* " :
          Tree().callable == CallableKind::kGenerator ? "function* " :
          Tree().callable == CallableKind::kAsyncFunction ? "async function " : "function ");
      if (Tree().self) Name(*Tree().self);
      else Identifier(Tree().names[Tree().inferred_name->value]);
      Append("(");
    } else if (SendableFunction()) {
      if (!Tree().inferred_name) throw Error::kUnsupportedContext;
      const auto& name = Tree().names[Tree().inferred_name->value];
      // Shared functions must receive their name at creation. An unnamed
      // function also needs a context that suppresses later NamedEvaluation.
      if (name.empty()) Append("(0, ");
      else if (start.grouped) Append("(");
      Append(Tree().callable == CallableKind::kAsyncFunction ? "async function" : "function");
      if (!name.empty()) { Append(" "); Identifier(name); }
      Append("(");
    } else if (Tree().inferred_name && !NativeName()) {
      if (Tree().self) {
        // The private const is initialized before the target can be invoked.
        // An arrow envelope preserves enclosing lexical this/arguments/target.
        Append("(() => { const "); Name(*Tree().self); Append(" = ");
      }
      // NamedEvaluation, not a new lexical self scope. Computed keys preserve
      // even an empty name or __proto__, without Object.defineProperty calls.
      // A native async method supplies this VM invocation's arguments without
      // introducing an extra promise/await turn; lexical receiver reads remain
      // explicit capture bindings, as required by the arrow ABI checks.
      // This object is the name-preserving member base. In a proven value
      // position its braces need no envelope; self-binding IIFEs keep theirs.
      if(start.grouped || Tree().self)Append("(");
      Append(Tree().invocation != InvocationForm::kDeclared && IsAsyncCallable(Tree().callable)
          ? "{async [" : "{[");
      Quoted(Tree().names[Tree().inferred_name->value]);
      if (Tree().invocation != InvocationForm::kDeclared) Append("](");
      else {
        Append("]: ");
        Append(Tree().callable == CallableKind::kAsyncArrow ? (family_ && family_->members[current_].dynamic ? "(" : "async (") : Tree().callable == CallableKind::kArrow ? "(" :
            Tree().callable == CallableKind::kAsyncGenerator ? "async function*(" :
            Tree().callable == CallableKind::kGenerator ? "function*(" :
            Tree().callable == CallableKind::kAsyncFunction ? "async function(" : "function(");
      }
    } else {
      if (start.grouped) Append("(");
      Append(Tree().callable == CallableKind::kAsyncArrow ? (family_ && family_->members[current_].dynamic ? "(" : "async (") : Tree().callable == CallableKind::kArrow ? "(" :
          Tree().callable == CallableKind::kAsyncGenerator ? "async function*(" :
          Tree().callable == CallableKind::kGenerator ? "function*(" :
          Tree().callable == CallableKind::kAsyncFunction ? "async function(" : "function(");
    }
    Push(EndFunction{start.grouped, start.method});
    if (Tree().generator_invocation_end && !IsGeneratorCallable(Tree().callable)) {
      if (!ClassRoot() || !class_root_->MayHavePrivateGeneratorBody() || !Names().private_generator_group || !Original())
        throw Error::kUnsupportedContext;
      // The same verified invocation prefix and private continuation preserve
      // the ordinary method ABI and intrinsic generator prototype in Ark.
      Result().javascript_only |= !private_scope_ &&
          (!scope_ || scope_->family_destination != FamilySourceDestination::kArkTsModule);
      Push(BeginGeneratorMethodBody{});
    } else Push(Statement{Tree().body, depth_});
    Push(std::string_view(IsArrowCallable(Tree().callable) &&
        Tree().invocation == InvocationForm::kDeclared ? ") => " : ") "));
    Push(ParameterCursor{0});
  }
  void Run(BeginGeneratorMethodBody) {
    generator_invocation_cut_ = Variables().generator_prefix;
    Append("{\n");
    if (generator_invocation_cut_)
      Result().statements[Tree().body.value].begin = written_;
    Push(BeginGeneratorContinuation{depth_});
    if (generator_invocation_cut_)
      Push(BlockCursor{Tree().body, 0, depth_ + 1, BlockForm::kList});
  }
  void Run(BeginGeneratorContinuation continuation) {
    depth_ = continuation.depth;
    generator_invocation_end_ = written_;
    if (generator_method_receiver_) {
      Run(Indent{depth_ + 1}); Append("const "); GeneratorMethodName("receiver"); Append(" = this;\n");
    }
    if (generator_method_arguments_) {
      Run(Indent{depth_ + 1}); Append("const "); GeneratorMethodName("arguments"); Append(" = arguments;\n");
    }
    Run(Indent{depth_ + 1}); Append("const "); GeneratorMethodName("body"); Append(" = function*() ");
    generator_method_body_ = true;
    Push(EndGeneratorMethodBody{});
    if (generator_invocation_cut_) {
      Append("{\n");
      Push(EndStatement{Tree().body});
      Push(BlockCursor{Tree().body, generator_invocation_cut_, depth_ + 1});
    } else Push(Statement{Tree().body, depth_ + 1});
  }
  void Run(EndGeneratorMethodBody) {
    generator_method_body_ = false;
    generator_method_exit_ = written_;
    Append(";\n");
    // A fresh generator's own prototype is writable. A non-object value
    // selects the function realm's intrinsic generator prototype directly.
    Run(Indent{depth_ + 1}); GeneratorMethodName("body"); Append(".prototype = null;\n");
    Run(Indent{depth_ + 1}); Append("return "); GeneratorMethodName("body"); Append("();\n");
    Run(Indent{depth_}); Append("}");
  }
  void Run(EndFunction end) {
    if (ClassRoot() && generator_invocation_cut_) {
      VisitGeneratorEvents(Tree(), *Original(), [&](bool invocation, bool effect, const auto& node) {
        if (!node || (!effect && !invocation)) return;
        const auto range = std::visit([&](auto id) {
          using Id = decltype(id);
          if constexpr (std::is_same_v<Id, ExprId>) return Result().expressions[id.value];
          else if constexpr (std::is_same_v<Id, StmtId>) return Result().statements[id.value];
          else return Result().properties[id.value];
        }, *node);
        if (invocation ? range.end > generator_invocation_end_ || range.end <= range.begin
                       : range.end > range.begin && range.begin < generator_invocation_end_)
          throw Error::kUnsupportedContext;
      });
    }
    if (!Variables().generator_formal_properties.empty()) {
      const auto boundary = Result().statements[Tree().body.value].begin;
      for (const auto& field : Variables().generator_formal_properties) {
        const auto range = Result().expressions[field.read.value];
        if (range.end > boundary || range.end <= range.begin) throw Error::kUnsupportedContext;
      }
    }
    if (CloseSelection()) {
      Result().incomplete |= !close_emissions_[current_].declared || std::ranges::find(close_emissions_[current_].sites, 0) != close_emissions_[current_].sites.end();
    }
    if (Tree().concurrent) {
      if (concurrent_proofs_.empty()) throw Error::kUnsupportedContext;
      const auto& proof = *concurrent_proofs_.back();
      const auto failure = CheckConcurrentUses([&]() { return proof.Finish(); });
      if (failure) ConcurrentRefusal(*failure);
      concurrent_proofs_.pop_back();
    }

    for (std::size_t i = 0; i < Tree().anchors.size(); ++i) {
      if (std::holds_alternative<FunctionExit>(Tree().anchors[i].position))
        Result().anchors[i] = Tree().generator_invocation_end && !IsGeneratorCallable(Tree().callable)
            ? generator_method_exit_ : written_;
    }
    // Class-body syntax closes with the block itself, not an expression wrap.
    if (end.method == ObjectMethodForm::kNamedValue || end.method == ObjectMethodForm::kInstalledValue) {
      Append("})["); Quoted(Tree().inferred_name ? std::u16string_view(Tree().names[Tree().inferred_name->value]) : u""); Append("]");
    } else if (!ClassRoot() && !ProgramBody() && end.method == ObjectMethodForm::kNone) {
      if (SendableFunction()) {
        if (end.grouped || (!Tree().self && Tree().names[Tree().inferred_name->value].empty())) Append(")");
      } else if (Tree().inferred_name && !NativeName() && (!Tree().self || Tree().self_form == SelfForm::kCreationBinding)) {
        Append(end.grouped || Tree().self ? "})[" : "}["); Quoted(Tree().names[Tree().inferred_name->value]); Append("]");
        if (Tree().self) { Append("; return "); Name(*Tree().self); Append("; })()"); }
      } else if (end.grouped) Append(")");
    }
    if (family_) {
      draft_.functions[current_].end = written_;
      Result().bytes = written_ - draft_.functions[current_].begin;
      if (!retain_family_positions_) RetirePositions();
    }
  }
  void FormalBinding(std::size_t ordinal) {
    const auto& parameter = Tree().parameters[ordinal];
    const auto& fields = Variables().generator_formal_properties;
    auto at = std::lower_bound(fields.begin(), fields.end(), ordinal, [&](const auto& item, auto index) {
      return item.parameter < index;
    });
    if (at == fields.end() || at->parameter != ordinal) {
      if (parameter.rest) Append("...");
      Name(parameter.symbol);
      return;
    }
    Append("{");
    const auto first = at;
    for (; at != fields.end() && at->parameter == ordinal; ++at) {
      if (at != first) Append(", ");
      const auto previous = at == fields.begin() ? 0 : std::prev(at)->root_index + 1;
      OmitFormalDeclarations(previous, at->root_index);
      Boundary({Tree().body, at->root_index});
      const auto begin = written_;
      const auto& read = std::get<MemberExpr>(Tree().expressions[at->read.value].expression);
      if (const auto* key = std::get_if<NameId>(&read.key)) Key(Tree().names[key->value]);
      else {
        const auto expression = std::get<ComputedKey>(read.key).expression;
        const auto& literal = std::get<TreeLiteral>(Tree().expressions[expression.value].expression);
        Literal(std::get<TextId>(literal));
        Result().expressions[expression.value] = {begin, written_};
        Result().expression_extents[expression.value] = GeneratedExtent::kSpan;
      }
      Append(": "); Name(at->binding);
      Result().statements[at->statement.value] = {begin, written_};
      Result().statement_extents[at->statement.value] = GeneratedExtent::kSpan;
      Result().expressions[at->read.value] = {begin, written_};
      Result().expression_extents[at->read.value] = GeneratedExtent::kSpan;
      Result().expressions[read.base.value] = {begin, begin};
      Result().expression_extents[read.base.value] = GeneratedExtent::kBoundary;
      if (const auto* statement = std::get_if<ExpressionStmt>(&Tree().statements[at->statement.value].statement)) {
        Result().expressions[statement->expression.value] = {begin, written_};
        Result().expression_extents[statement->expression.value] = GeneratedExtent::kSpan;
      }
      if (std::next(at) == fields.end()) OmitFormalDeclarations(at->root_index + 1, Variables().generator_prefix);
    }
    Append("}");
  }
  void OmitFormalDeclarations(std::uint32_t begin, std::uint32_t end) {
    const auto& body = std::get<BlockStmt>(Tree().statements[Tree().body.value].statement);
    for (auto i = begin; i < end; ++i) {
      const auto statement = Tree().children[body.first_child + i];
      if (!Initializers().omitted[statement.value]) continue;
      Boundary({Tree().body, i});
      Result().statements[statement.value] = {written_, written_};
      Result().statement_extents[statement.value] = GeneratedExtent::kBoundary;
    }
  }
  void Run(ParameterCursor cursor) {
    if (cursor.index == Tree().parameters.size()) return;
    if (cursor.index) Append(", ");
    const auto& parameter = Tree().parameters[cursor.index];
    Result().parameters[cursor.index].begin = written_;
    FormalBinding(cursor.index);
    Push(ParameterCursor{cursor.index + 1}); Push(EndParameter{cursor.index});
    if (const auto& defaults = ParameterSpelling().defaults; !defaults.empty() && defaults[cursor.index]) {
      Append(" = ");
      if (parameter.initializer)
        Push(ProjectedExpression{*parameter.initializer, written_, written_, GeneratedExtent::kBoundary, {}});
      Push(ExpressionOperand{*defaults[cursor.index], {ExpressionGrammar::kAssignmentValue}});
    } else if (parameter.initializer) {
      if (!SupportedParameterInitializer(Tree(), Tree().expressions[parameter.initializer->value].expression))
        throw Error::kUnsupportedContext;
      Append(" = "); Push(ExpressionOperand{*parameter.initializer,{ExpressionGrammar::kAssignmentValue}});
    }
  }
  void Run(EndParameter end) { Result().parameters[end.index].end = written_; }
  void Expression(ObjectExpr node, bool grouped = true) {
    const bool array = node.kind == AggregateKind::kArray;
    if (node.properties.count) {
      const auto& first = Tree().properties[node.properties.first];
      if (first.effect == ObjectPropertyEffect::kEmptyAccessor) {
        // Keep the actual literal as the getter's home. A data slot reserves
        // the original insertion order until the dynamic key is known. Only
        // an unmatched slot needs a descriptor change, never a new function.
        Result().approximate = true;
        Append("/* APPROXIMATE: assumes standard Object intrinsics and private construction. "
               "Getter naming and key coercion timing may differ. */ "
               "((o, k) => { const c = ({}).constructor; "
               "const d = { __proto__: null, ...c.getOwnPropertyDescriptor(o, k) }; "
               "if ('value' in d) c.defineProperty(o, k, { __proto__: null, get: void 0, set: void 0 }); "
               "return o; })(");
        Push(std::string_view(")"));
        Push(QuotedKey{*first.key});
        Push(std::string_view(", "));
      }
    }
    constexpr std::uint32_t kInlineObjectProperties = 3;
    bool multiline = !array && node.properties.count > kInlineObjectProperties;
    // Layout follows typed literal nesting, never sample names or printed text. Scan each owned
    // property once.
    for (std::uint32_t i = 0; i < node.properties.count; ++i) {
      const auto value = Tree().properties[node.properties.first + i].value;
      const auto* child = std::get_if<ObjectExpr>(&Tree().expressions[value.value].expression);
      multiline |= child && child->properties.count != 0;
    }
    Append(array ? "[" : grouped ? "({" : "{");
    Push(std::string_view(array ? "]" : grouped ? "})" : "}"));
    if (multiline) {
      Push(Indent{depth_}); Push(std::string_view("\n"));
      Append("\n"); ++depth_;
    }
    Push(ObjectCursor{node.properties, 0, node.kind, multiline});
  }
  void Run(ObjectCursor cursor) {
    if (cursor.index == cursor.range.count) return;
    if (cursor.index != 0) Append(cursor.multiline ? ",\n" : ", ");
    if (cursor.multiline) Run(Indent{depth_});
    const PropertyId id{cursor.range.first + cursor.index};
    const auto& property = Tree().properties[id.value];
    if (property.elisions_before) {
      Run(ArrayCommas{property.elisions_before});
      Append(" ");
    }
    Result().properties[id.value].begin = written_;
    if (property.kind != ObjectPropertyKind::kData) {
      const auto* function = std::get_if<FunctionExpr>(&Tree().expressions[property.value.value].expression);
      if (!family_ || !function || cursor.kind != AggregateKind::kObject ||
          property.key.has_value() == property.computed_key.has_value() || property.effect != ObjectPropertyEffect::kDefine)
        throw Error::kUnsupportedContext;
      const auto child = std::lower_bound(owners_.begin(), owners_.end(), function->child,
          [&](const auto& item, FunctionOwnerId owner) { return item.owner < owner; });
      if (child == owners_.end() || child->owner != function->child) throw Error::kUnsupportedContext;
      const auto& method = family_->members[child->member].tree;
      const auto callable = method.callable;
      const bool retain_name = property.kind == ObjectPropertyKind::kMethod && members_[child->member].name == FunctionNameForm::kWrapped;
      if (retain_name && property.name_setting != analysis::PropertyNameSetting::kNone)
        throw Error::kUnsupportedContext;
      if (property.computed_key && (retain_name ||
          property.name_setting != analysis::PropertyNameSetting::kPropertyKey ||
          property.key_coercion != PropertyKeyCoercion::kBeforeValue)) throw Error::kUnsupportedContext;
      // Native accessors are synchronous non-generator methods. Setter defaults
      // are legal; rest parameters and getter parameters are not.
      if (property.kind == ObjectPropertyKind::kGetter || property.kind == ObjectPropertyKind::kSetter) {
        const auto count = property.kind == ObjectPropertyKind::kGetter ? 0U : 1U;
        if (callable != CallableKind::kMethod || method.parameters.size() != count ||
            (count && method.parameters.front().rest)) throw Error::kUnsupportedContext;
      }
      Push(ObjectCursor{cursor.range, cursor.index + 1, cursor.kind, cursor.multiline});
      Push(EndProperty{id});
      BeginExpression(property.value);
      if (!retain_name) {
        if (property.kind == ObjectPropertyKind::kGetter) Append("get ");
        if (property.kind == ObjectPropertyKind::kSetter) Append("set ");
        if (callable == CallableKind::kAsyncMethod) Append("async ");
        if (callable == CallableKind::kGeneratorMethod) Append("*");
      }
      if (property.computed_key) {
        Append("[");
        const auto parent = current_; current_ = child->member;
        Push(BeginFunction{false, std::nullopt, ObjectMethodForm::kShorthand});
        current_ = parent;
        Push(std::string_view("]"));
        Push(ExpressionOperand{*property.computed_key, {ExpressionGrammar::kAssignmentValue}});
        return;
      }
      const auto& name = Tree().names[property.key->value];
      if ((property.kind == ObjectPropertyKind::kGetter || property.kind == ObjectPropertyKind::kSetter) &&
          method.inferred_name && method.names[method.inferred_name->value].empty() &&
          !name.empty() && ClassifyMemberKey(name) == MemberKeySyntax::kQuoted) {
        // A literal accessor keeps its home object, key and receiver. A JS
        // consumer can still observe an inferred name via the descriptor.
        Result().approximate = true;
        Quoted(name);
      } else if (ClassifyObjectKey(name) == MemberKeySyntax::kIdentifier) Identifier(name);
      else { Append("["); Quoted(name); Append("]"); }
      if (retain_name) Append(": ");
      const auto parent = current_; current_ = child->member;
      Push(BeginFunction{false, std::nullopt, retain_name ? ObjectMethodForm::kNamedValue : ObjectMethodForm::kShorthand});
      current_ = parent;
      return;
    }
    if (property.key_coercion == PropertyKeyCoercion::kPortableAfterValue) {
      // Evaluate the original operands in their own scope as arguments. The
      // fresh single-data-property object is private and spreads without a
      // user read, setter, or second key coercion. No ambient intrinsic is used.
      Append("...((key, value) => ({[key]: value}))(");
      Push(ObjectCursor{cursor.range, cursor.index + 1, cursor.kind, cursor.multiline});
      Push(EndProperty{id});
      Push(std::string_view(")"));
      Push(ExpressionOperand{property.value, {ExpressionGrammar::kAssignmentValue}});
      Push(std::string_view(", "));
      Push(ExpressionOperand{*property.computed_key, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    if (property.key_coercion == PropertyKeyCoercion::kAfterValue) Result().arkts = true;
    if(property.effect == ObjectPropertyEffect::kSetPrototype)Append("__proto__: ");
    else if(property.computed_key)Append("[");
    else if(!property.key)Append("...");
    else if (cursor.kind == AggregateKind::kObject) {
      const auto& name = Tree().names[property.key->value];
      // Ordinary IdentifierName keys keep native object syntax. __proto__ must
      // remain computed: a colon definition otherwise mutates the prototype.
      if (ClassifyObjectKey(name) == MemberKeySyntax::kIdentifier) {
        Identifier(name); Append(": ");
      } else {
        Append("["); Quoted(name); Append("]: ");
      }
    }
    Push(ObjectCursor{cursor.range, cursor.index + 1, cursor.kind, cursor.multiline});
    Push(EndProperty{id}); Push(ExpressionOperand{property.value, {ExpressionGrammar::kAssignmentValue},
        PropertyNameContext(property, cursor.kind)});
    if (property.computed_key) {
      Push(std::string_view("]: "));
      Push(ExpressionOperand{*property.computed_key, {ExpressionGrammar::kAssignmentValue}});
    }
  }
  void Run(EndProperty property) { Result().properties[property.id.value].end = written_; }
  void MatchName() {
    if (!Names().branch_match) throw Error::kUnsupportedContext;
    Append(kBranchMatch);
    Numeric(*Names().branch_match);
  }
  void GuardedCallActivationName() {
    const auto name = Names().guarded_call_activation;
    if (!name) throw Error::kUnsupportedContext;
    Append(kGuardedCallActivation);
    Numeric(*name);
  }
  void Run(GuardedArguments arguments) {
    Append("(");
    if (arguments.mark_activation) {
      GuardedCallActivationName();
      Append(" = true, ");
    }
    Push(ArgumentCursor{arguments.range, 1});Push(std::string_view(")"));
    const auto first = Tree().arguments[arguments.range.first];
    if (arguments.prefix) Push(StagedOptionalArgument{*arguments.prefix, first});
    else Push(ExpressionOperand{first, {ExpressionGrammar::kAssignmentValue}});
    if (arguments.effects) Push(NullishEffects{*arguments.effects});
  }
  void Run(StagedOptionalArgument argument) {
    const auto* sequence = std::get_if<SequenceExpr>(&Tree().expressions[argument.prefix.value].expression);
    if (!sequence) {
      Push(ExpressionOperand{argument.argument, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    BeginExpression(argument.prefix);
    Push(StagedOptionalArgument{sequence->right, argument.argument});
    Push(std::string_view(", "));
    Push(ExpressionOperand{sequence->left, {ExpressionGrammar::kAssignmentValue}, {}, ExpressionObservation::kDiscarded});
  }
  void Run(ArgumentCursor cursor) {
    if (cursor.index == cursor.range.count) return;
    if (cursor.index != 0) Append(", ");
    Push(ArgumentCursor{cursor.range, cursor.index + 1});
    Push(ExpressionOperand{Tree().arguments[cursor.range.first + cursor.index], {ExpressionGrammar::kAssignmentValue}});
  }
  void Run(ArrayCommas action) {
    constexpr std::string_view commas = ",,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,,";
    while (action.count) {
      const auto count = std::min<std::uint64_t>(action.count, commas.size());
      Append(commas.substr(0, count));
      action.count -= count;
    }
  }
  void Run(ArrayArgumentCursor cursor) {
    // A checked private array is an argument carrier, never a spread iterable.
    // Keep its origin span and each property's span while omitting only the
    // unobservable allocation; resource failures are excluded by tree admission.
    Result().expressions[cursor.array.value].begin = written_;
    Push(EndExpression{cursor.array});
    const auto& syntax = Tree().expressions[cursor.array.value].expression;
    if (std::holds_alternative<EmptyArrayExpr>(syntax)) return;
    if (const auto* elements = std::get_if<ArrayExpr>(&syntax)) {
      if (elements->trailing_elisions) throw Error::kUnsupportedContext;
      Push(ArgumentCursor{elements->elements, 0}); return;
    }
    const auto* array = std::get_if<ObjectExpr>(&syntax);
    if (!array || array->kind != AggregateKind::kArray || array->elisions) throw Error::kUnsupportedContext;
    Push(ObjectCursor{array->properties, 0, AggregateKind::kArray});
  }
  void Run(SnapshotCursor cursor) {
    if (cursor.index == cursor.range.count) return;
    if (cursor.index != 0) Append(", ");
    Append("(arguments.length > "); Numeric(cursor.index); Append(" ? ");
    Push(SnapshotCursor{cursor.range, cursor.index + 1});
    Push(std::string_view(" : void 0)"));
    Push(ExpressionOperand{Tree().arguments[cursor.range.first + cursor.index], {ExpressionGrammar::kAssignmentValue}});
  }
  void Run(TemplateStart start) {
    Result().expressions[start.object.value].begin = written_;
    Result().expression_extents[start.object.value] = GeneratedExtent::kSpan;
  }
  void Run(TemplateChunk chunk) {
    const auto& site=std::get<TemplateObjectExpr>(Tree().expressions[chunk.object.value].expression);
    const auto& raw=Tree().texts[(*site.quasis)[chunk.index].raw.value];
    for(std::size_t i=0;i<raw.size();++i){std::uint32_t cp=raw[i];if(cp>=0xd800&&cp<=0xdbff){if(++i>=raw.size()||raw[i]<0xdc00||raw[i]>0xdfff)throw Error::kInvalidLiteral;cp=0x10000+((cp-0xd800)<<10)+(raw[i]-0xdc00);}else if(cp>=0xdc00&&cp<=0xdfff)throw Error::kInvalidLiteral;
      char bytes[4];std::size_t size=0;if(cp<0x80)bytes[size++]=char(cp);else if(cp<0x800){bytes[size++]=char(0xc0|(cp>>6));bytes[size++]=char(0x80|(cp&63));}else if(cp<0x10000){bytes[size++]=char(0xe0|(cp>>12));bytes[size++]=char(0x80|((cp>>6)&63));bytes[size++]=char(0x80|(cp&63));}else{bytes[size++]=char(0xf0|(cp>>18));bytes[size++]=char(0x80|((cp>>12)&63));bytes[size++]=char(0x80|((cp>>6)&63));bytes[size++]=char(0x80|(cp&63));}Append({bytes,size});}
  }
  void Run(std::string_view token) { Append(token); }
  void Run(SymbolName symbol) { Name(symbol.id); }
  void Run(ClassSnapshotWrite write) {
    Append("\n"); Run(Indent{write.depth});
    if (write.declaration) Append(*write.declaration == DeclarationKind::kConst ? "const " : "let ");
    Name(write.symbol); Append(" = "); Identifier(write.name); Append(";");
  }
  void Run(PrivateFieldName name) {
    Append(name.kind == analysis::PrivateMemberKind::kField ? "#field" : "#method");
    WriteNumericText(name.ordinal, [&](std::string_view text) { Append(text); });
  }
  void Run(PropertyKey key) {
    // ECMA-262 MemberExpression uses IdentifierName, including keywords.
    // Only a string value with no remaining evaluation can lose its brackets.
    // The member Reference (and hence the call receiver) stays unchanged.
    if (const auto* computed = std::get_if<ComputedKey>(&key.key)) {
      const auto id = computed->expression;
      const auto& node = Tree().expressions[id.value].expression;
      const auto* literal = std::get_if<TreeLiteral>(&node);
      if (const auto* read = std::get_if<SymbolExpr>(&node); read && !CloseSelection()) {
        if (const auto value = Initializers().ReadLiteral(id, read->symbol))
          literal = &Initializers().primitives[value->value];
      }
      if (literal && !Initializers().replacements[id.value] && !Initializers().transports[id.value]) {
        if (const auto* text = std::get_if<TextId>(literal)) {
          const auto& name = Tree().texts[text->value];
          if (ClassifyMemberKey(name) == MemberKeySyntax::kIdentifier) {
            Append(key.optional ? "?." : ".");
            BeginExpression(id);
            Identifier(name);
            return;
          }
        }
      }
      Append(key.optional ? "?.[" : "[");
      Push(std::string_view("]"));
      Push(ExpressionOperand{id, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    const auto& name = Tree().names[std::get<NameId>(key.key).value];
    if (ClassifyMemberKey(name) == MemberKeySyntax::kIdentifier) { Append(key.optional ? "?." : "."); Identifier(name); }
    else { Append(key.optional ? "?.[" : "["); Quoted(name); Append("]"); }
  }
  void Run(ExprId id) { Run(ExpressionOperand{id, {}}); }
  void BeginExpression(ExprId id) {
    if (!enum_expressions_.empty() && !enum_capture_) {
      const auto at = enum_expressions_.find({current_, id});
      if (at != enum_expressions_.end()) enum_capture_ = &at->second;
    }
    Result().expressions[id.value].begin = written_;
    Result().expression_extents[id.value] = GeneratedExtent::kSpan;
    Push(EndExpression{id});
  }
  bool BooleanChoice(ConditionalExpr node, ExpressionOperand operand, bool inverted) {
    const auto yes = BooleanLiteralValue(Tree(), node.consequent);
    const auto no = BooleanLiteralValue(Tree(), node.alternate);
    if (!yes || !no) return false;
    // The omitted literal branches retain ranges covering their normalized
    // expression. Constant selections still evaluate the original condition;
    // neither its getter/throw nor its GetValue may disappear.
    BeginExpression(node.consequent); BeginExpression(node.alternate);
    if (operand.observation == ExpressionObservation::kDiscarded) {
      operand.id = node.condition; operand.inferred_name = {}; Push(operand);
    } else if (*yes == *no) {
      Append("(");
      Push(std::string_view((*yes != inverted) ? ", true)" : ", false)"));
      Push(ExpressionOperand{node.condition, {}, {}, ExpressionObservation::kDiscarded});
    } else {
      operand.id = node.condition; operand.inferred_name = {};
      Push(BooleanOperand{operand, inverted != !*yes});
    }
    return true;
  }
  void Run(BooleanOperand operand) {
    const auto id = operand.expression.id;
    const auto& expression = Tree().expressions[id.value].expression;
    if(operand.inverted && operand.expression.observation!=ExpressionObservation::kDiscarded &&
        Initializers().replacements[id.value] &&
        Variables().readable_equalities[id.value] == EqualityProjection::kInequality) {
      // Preserve the snapshot's occurrence/position ownership, but carry NOT
      // polarity to the final printed inequality before emitting any tokens.
      BeginExpression(id);
      const auto next=Initializers().replacements[id.value];
      if(!next)throw Error::kUnsupportedContext;
      Push(ProjectElidedOperands{id,*next});
      operand.expression.id=*next;operand.expression.inferred_name={};
      operand.expression.value_result=true;Push(operand);return;
    }
    if (const auto* unary = std::get_if<UnaryExpr>(&expression);
        unary && unary->operation == TreeUnary::kNot) {
      BeginExpression(id);
      operand.expression.id = unary->operand;
      operand.inverted = !operand.inverted;
      Push(operand); return;
    }
    if (const auto* conditional = std::get_if<ConditionalExpr>(&expression);
        conditional && BooleanLiteralValue(Tree(), conditional->consequent) && BooleanLiteralValue(Tree(), conditional->alternate)) {
      BeginExpression(id);
      BooleanChoice(*conditional, operand.expression, operand.inverted);
      return;
    }
    if (const auto* binary = std::get_if<BinaryExpr>(&expression))
      if (const auto complement = TreeEqualityComplement(binary->operation)) {
        BeginExpression(id);
        const auto operation = operand.inverted && operand.expression.observation != ExpressionObservation::kDiscarded ?
            *complement : binary->operation;
        const BinaryExpr normalized{operation, binary->left, binary->right};
        const bool grouped = TreeOperandGrouping(TreeExpression{normalized}, operand.expression.context);
        if (grouped) {
          Append("("); Push(std::string_view(")"));
        }
        Expression(normalized, !grouped && operand.expression.statement_start,
            grouped ? InOperatorGrammar::kAllowed : operand.expression.context.in); return;
      }
    // NOT/Boolean choices compose as a polarity. ToBoolean has no user hook:
    // emit at most one NOT, or two for a positive exact Boolean value. A pure
    // truthiness observation may expose the child with its real parent grammar.
    if (operand.expression.observation != ExpressionObservation::kDiscarded &&
        (operand.inverted || operand.expression.observation == ExpressionObservation::kValue)) {
      if (TreeOperandGrouping(TreeExpression{UnaryExpr{TreeUnary::kNot, id}}, operand.expression.context)) {
        Append("("); Push(std::string_view(")"));
      }
      Append(operand.inverted ? "!" : "!!");
      Push(ExpressionOperand{id, {TreeUnary::kNot}, {}, ExpressionObservation::kTruthiness});
    } else Push(operand.expression);
  }
  void Run(PostfixSpine spine) {
    BeginExpression(spine.expression);
    const auto& expression = Tree().expressions[spine.expression.value].expression;
    if (const auto* member = std::get_if<MemberExpr>(&expression)) {
      if (spine.expression == spine.access) {
        if(spine.effects) {
          Push(std::string_view(")]"));
          if(const auto* name=std::get_if<NameId>(&member->key))Push(QuotedKey{*name});
          else Push(ExpressionOperand{std::get<ComputedKey>(member->key).expression,{ExpressionGrammar::kAssignmentValue}});
          Push(NullishEffects{*spine.effects});Push(std::string_view("?.[("));
          Push(ExpressionOperand{spine.base,{PostfixContext::kMemberBase},{},ExpressionObservation::kValue,false,spine.statement_start});
        } else Member(spine.base, member->key, PostfixContext::kMemberBase, true, spine.statement_start);
      }
      else {
      // Keep later members in this same native chain. Grouping between links
      // would end short-circuiting; making every link optional would hide the
      // original exception. Every node retains its own begin/end event.
        PrintMemberKey(member->key, false);
        Push(PostfixSpine{member->base, spine.access, spine.base, spine.effects, spine.guarded_prefix, spine.statement_start});
      }
    } else {
      const auto& call = std::get<CallExpr>(expression);
      // Keep each original argument occurrence and callee-before-arguments
      // order. Only the first guarded invocation is optional/indirect; later
      // value calls consume a call's value, while member calls keep Reference.
      Push(std::string_view(")"));
      CallArguments(call, spine.expression == spine.access ? spine.effects : std::nullopt,
          spine.expression == spine.access ? spine.guarded_prefix : std::nullopt);
      Push(std::string_view(spine.expression == spine.access ? "?.(" : "("));
      if (spine.expression == spine.access) OptionalValueCallee(spine.base, call.reference, spine.statement_start);
      else Push(PostfixSpine{call.callee, spine.access, spine.base, spine.effects, spine.guarded_prefix, spine.statement_start});
    }
  }
  void Run(StagedMemberReference staged) {
    BeginExpression(staged.expression);
    const auto& expression = Tree().expressions[staged.expression.value].expression;
    if (const auto* sequence = std::get_if<SequenceExpr>(&expression)) {
      Push(StagedMemberReference{sequence->right});
      Push(std::string_view(", "));
      Push(ExpressionOperand{sequence->left, {ExpressionGrammar::kAssignmentValue}, {}, ExpressionObservation::kDiscarded});
      return;
    }
    const auto& member = std::get<MemberExpr>(expression);
    PrintMemberKey(member.key, false);
    Push(std::string_view(")"));
    Push(ExpressionOperand{member.base, {ExpressionGrammar::kAssignmentValue}});
  }
  void OptionalValueCallee(ExprId base, CallReference reference, bool statement_start = false) {
    if (reference == CallReference::kGuardedMember &&
        std::holds_alternative<SequenceExpr>(Tree().expressions[base.value].expression)) {
      // Group the receiver with the prefix so member lookup still yields a
      // Reference. Grouping the member with the prefix would detach the call.
      Push(StagedMemberReference{base});
      Push(std::string_view("("));
      return;
    }
    if (StaticBody() && !static_scope_ && Initializers().replacements[base.value] &&
        std::holds_alternative<AssignmentExpr>(Tree().expressions[base.value].expression)) {
      // Native fields can retire the guard's private assignment. The original
      // assignment yielded a value even if its RHS was a property Reference.
      Push(std::string_view(")"));
      Push(ExpressionOperand{base, {ExpressionGrammar::kAssignmentValue}});
      Push(std::string_view("(0, "));
    } else Push(ExpressionOperand{base,{PostfixContext::kCallCallee},{},ExpressionObservation::kValue,false,statement_start});
  }
  void PrintCloseFrameIntrinsic(CloseFrameIntrinsic intrinsic) {
    switch (intrinsic) {
      case CloseFrameIntrinsic::kSharedFunction:
        // A fresh Sendable function inherits the pinned realm's immutable
        // constructor property without reading any public global name.
        Append("function() { \"use sendable\"; }.constructor");
        Result().arkts = true;
        break;
    }
  }
  void Run(FrameMarkerValue mark) {
    if (!mark.marked) { Append("false"); return; }
    const auto* selection = CloseSelection();
    if (!selection || !selection->live || !selection->live->captures_at_throw) { Append("true"); return; }
    // These private array entries capture cells without reading their value.
    // Calling the selected reader in the catch preserves the original timing.
    Append("[");
    bool first = true;
    for (const auto& read : selection->live->reads) {
      if (!first) Append(", ");
      first = false;
      const auto* cell = std::get_if<LiveFrameCell>(&read.alternate);
      if (cell && cell->capture_at_throw) {
        Append("() => "); Name(cell->symbol);
      } else Append("void 0");
    }
    Append("]");
  }
  void Run(ExpressionOperand operand) {
    const auto id = operand.id;
    if (printed_receiver_ && printed_receiver_->owner == current_ &&
        printed_receiver_->expression == id) {
      if (printed_receiver_->used) throw Error::kUnsupportedContext;
      printed_receiver_->used = true;
      // The original evaluation and its range belong to the prefix.
      if (printed_receiver_->binding) Name(*printed_receiver_->binding);
      else Append("this");
      return;
    }
    BeginExpression(id);
    if (operand.installation != MemberInstallation::kNone) {
      InstalledValue(id, operand.installation);
      return;
    }
    if (const auto* selection = CloseSelection()) {
      if (const auto& live = selection->live) {
        const auto it=std::ranges::lower_bound(live->reads,id,{},&LiveFrameRead::expression);
        if (it!=live->reads.end() && it->expression==id) {
          const auto index=static_cast<std::size_t>(it-live->reads.begin());
          Result().incomplete |= close_emissions_[current_].sites[index]++ != 0;
          // Only the selected native GetValue executes, here in the original
          // catch, after all earlier operands and cleanup callbacks.
          Append("("); Append(scope_->close_frames->Marker()); Append(" ? ");
          if (const auto* cell = std::get_if<LiveFrameCell>(&it->alternate)) {
            if (cell->capture_at_throw) {
              Append(scope_->close_frames->Marker()); Append("["); Numeric(index); Append("]()");
            } else Name(cell->symbol);
          }
          else PrintCloseFrameIntrinsic(std::get<CloseFrameIntrinsic>(it->alternate));
          Append(" : "); Push(std::string_view(")"));
          PrintOriginalExpression({id, {ExpressionGrammar::kAssignmentValue}});
          return;
        }
      }
      const auto read = std::ranges::lower_bound(selection->reads, id, {}, &CloseFrameRead::expression);
      if (read != selection->reads.end() && read->expression == id) {
        const auto site = static_cast<std::size_t>(read - selection->reads.begin());
        Append("("); Append(scope_->close_frames->Marker());
        Append(" ? ");
        if (const auto* value = std::get_if<CloseCreatorValue>(&read->value))
          Append(value->value == analysis::SpecialValue::kNull ? "null" : "void 0");
        else PrintCloseFrameIntrinsic(std::get<CloseFrameIntrinsic>(read->value));
        Append(" : ");
        Push(std::string_view(")"));
        PrintOriginalExpression({id, {ExpressionGrammar::kAssignmentValue}});
        Result().incomplete |= close_emissions_[current_].sites[site] != 0;
        close_emissions_[current_].sites[site] = 1;
        return;
      }
    }
    if (!Nullish().projections.empty() && Nullish().projections[id.value]) {
      if (!Nullish().expression_prefixes.empty() && Nullish().expression_prefixes[id.value]) {
        Append("(");
        Push(std::string_view(")"));
        Push(NullishValue{id, operand.observation});
        Push(*Nullish().expression_prefixes[id.value]);
        return;
      }
      const auto& projection=*Nullish().projections[id.value];
      // Optional syntax is a LeftHandSideExpression. A following postfix use
      // must still terminate the chain; binary/argument/value contexts do not.
      const auto syntax=std::visit([&](const auto& part)->TreeExpression {
        using T=std::decay_t<decltype(part)>;
        if constexpr(std::is_same_v<T,NullishFallbackSyntax>)
          return LogicalExpr{TreeLogical::kNullish,part.value,part.fallback};
        else if constexpr(std::is_same_v<T,OptionalMemberSyntax>)
          return Tree().expressions[part.member.value].expression;
        else if constexpr(std::is_same_v<T,OptionalContinuationSyntax>) return Tree().expressions[part.result.value].expression;
        else return Tree().expressions[part.call.value].expression;
      },projection);
      const bool boundary=operand.statement_start ||
          std::holds_alternative<PostfixContext>(operand.context.parent);
      const bool grouped = ReadableGrouping(syntax,{operand.context,false,false,true,false,boundary}).Parenthesized();
      if (grouped) {
        Append("("); Push(std::string_view(")"));
      }
      PrintNullish(projection, operand.observation, false,
          grouped ? InOperatorGrammar::kAllowed : operand.context.in);
      return;
    }
    PrintOriginalExpression(operand);
  }
  void Run(QuotedKey key) {Quoted(Tree().names[key.name.value]);}
  void Run(NullishEffects effects) {
    const auto& effect = Nullish().effects[effects.id.value];
    if (const auto* pair = std::get_if<NullishEffectSequence>(&effect)) {
      Push(NullishEffects{pair->second, effects.trailing_separator, effects.elided});
      Push(NullishEffects{pair->first, !effects.elided, effects.elided});
      return;
    }
    if (const auto* expression = std::get_if<ExprId>(&effect)) {
      if (effects.elided) throw Error::kUnsupportedContext;
      if (effects.trailing_separator) Push(std::string_view(", "));
      Push(ExpressionOperand{*expression, {ExpressionGrammar::kAssignmentValue}, {}, ExpressionObservation::kDiscarded});
      return;
    }
    const auto* owned = std::get_if<NullishExpressionEffect>(&effect);
    const auto statement = owned ? owned->statement : std::get<StmtId>(effect);
    // The binding planner can remove a statement and its only snapshot
    // definition after this guard was planned. Never replay the old read.
    if (Initializers().omitted[statement.value]) {
      if (!effects.trailing_separator && !effects.elided) Push(std::string_view("void 0"));
      Push(ElideStatement{statement});
      return;
    }
    if (effects.elided) throw Error::kUnsupportedContext;
    if (effects.trailing_separator) Push(std::string_view(", "));
    Push(LoopHeader{statement, {}, true, owned != nullptr});
  }
  void Run(NullishValue value) {
    if (const auto* statement = std::get_if<StmtId>(&value.root))
      PrintNullishStatementResult(*statement, value.observation, value.statement_start, value.in);
    else PrintNullish(Nullish().Projection(value.root), value.observation, value.statement_start, value.in);
  }
  void Run(NullishExpressionPrefix prefix) {
    BeginExpression(prefix.first);
    const auto& sequence = std::get<SequenceExpr>(Tree().expressions[prefix.first.value].expression);
    if (sequence.right != prefix.predicate) Push(NullishExpressionPrefix{sequence.right, prefix.predicate});
    Push(std::string_view(", "));
    Push(ExpressionOperand{sequence.left, {ExpressionGrammar::kAssignmentValue}, {}, ExpressionObservation::kDiscarded});
  }
  void Run(JoinedOptionalSpine spine) {
    if (!spine.invocation.member_count) {
      Push(ExpressionOperand{spine.invocation.base, {PostfixContext::kMemberBase}, {},
          ExpressionObservation::kValue, false, spine.statement_start});
      return;
    }
    const auto id = Nullish().joined_optional_members[
        spine.invocation.first_member + --spine.invocation.member_count];
    BeginExpression(id);
    PrintMemberKey(std::get<MemberExpr>(Tree().expressions[id.value].expression).key, true);
    Push(spine);
  }
  void PrintNullish(const NullishProjection& projection,ExpressionObservation observation,bool statement_start = false,
      InOperatorGrammar in = InOperatorGrammar::kAllowed, bool mark_activation = false) {
      std::visit([&](const auto& syntax) {
        using T = std::decay_t<decltype(syntax)>;
        if constexpr (std::is_same_v<T, OptionalMemberSyntax>) {
          Push(PostfixSpine{syntax.member, syntax.access, syntax.base, syntax.effects, syntax.guarded_prefix, statement_start});
        } else if constexpr (std::is_same_v<T, OptionalCallSyntax>) {
          if (const auto* joined = std::get_if<ExplicitReceiverCallExpr>(&Tree().expressions[syntax.call.value].expression)) {
            const auto invocation = Nullish().joined_optional_invocations[syntax.call.value];
            if (!invocation) throw Error::kUnsupportedContext;
            BeginExpression(syntax.call);
            Push(std::string_view(")"));
            Push(ArgumentCursor{joined->arguments, 0});
            Push(std::string_view("?.("));
            Push(JoinedOptionalSpine{*invocation, statement_start});
            return;
          }
          const auto& call = std::get<CallExpr>(Tree().expressions[syntax.call.value].expression);
          BeginExpression(syntax.call);
          Push(std::string_view(")"));
          CallArguments(call, syntax.prefix ? std::nullopt : syntax.effects,
              syntax.prefix ? std::nullopt : syntax.guarded_prefix, mark_activation);
          Push(std::string_view(syntax.prefix ? "(" : "?.("));
          if (syntax.prefix) {
            Push(PostfixSpine{*syntax.prefix, *syntax.access, syntax.base, syntax.effects, syntax.guarded_prefix, statement_start});
          } else OptionalValueCallee(syntax.base, call.reference, statement_start);
        } else if constexpr(std::is_same_v<T,OptionalContinuationSyntax>) {
          std::visit([&](auto root) {
            if constexpr(std::is_same_v<decltype(root),ExprId>)
              Push(ExpressionOperand{root, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, in}, {}, observation, false, statement_start});
            else Push(NullishValue{root, observation, statement_start, in});
          },syntax.continuation);
        } else {
          static_assert(std::is_same_v<T, NullishFallbackSyntax>);
          Expression(LogicalExpr{TreeLogical::kNullish, syntax.value, syntax.fallback}, observation, statement_start, in);
        }
      }, projection);
  }
  void PrintOriginalExpression(ExpressionOperand operand) {
    const auto id=operand.id;
    const auto& expression=Tree().expressions[id.value].expression;
    if(const auto transport=Initializers().transports[id.value]) {
      const auto& literal=Initializers().primitives[transport->replacement.value];
      if(TreeOperandGrouping(TreeExpression{literal},operand.context)){Append("(");Push(std::string_view(")"));}
      ContextLiteral(literal,operand);return;
    }
    if(const auto replacement=Initializers().replacements[id.value]) {
      // The planner owns elision. Transport the omitted operand's origin to
      // the projected span, regardless of side; no effect/value-use decision.
      Push(ProjectElidedOperands{id,*replacement});
      operand.id=*replacement;operand.value_result=true;Push(operand);return;
    }
    if (const auto* read = std::get_if<SymbolExpr>(&expression)) if (const auto value = Initializers().ReadLiteral(operand.id,read->symbol)) {
      const auto& literal = Initializers().primitives[value->value];
      if (TreeOperandGrouping(TreeExpression{literal},operand.context)) { Append("(");Push(std::string_view(")")); }
      ContextLiteral(literal,operand);return;
    }
    if(const auto* read=std::get_if<SymbolExpr>(&expression)) {
      const auto binding = Initializers().ReadBinding(operand.id,read->symbol);
      const auto storage = Initializers().Storage(binding);
      if (NativeReceiver(storage)) { Append("this"); return; }
      const bool protect = StatementIdentifierGrouping(Names().BindingName(Tree().names[Tree().symbols[storage.value].name.value]),
          {operand.context, operand.statement_start});
      if (protect) Append("(");
      MarkModuleRead(*read);
      ReadName(binding);
      if (protect) Append(")");
      return;
    }
    if (const auto* global = std::get_if<GlobalNameExpr>(&expression)) {
      if (StatementIdentifierGrouping(Tree().names[global->name.value], {operand.context, operand.statement_start})) {
        Append("("); Expression(*global); Append(")"); return;
      }
    }
    const auto* unary_parent = std::get_if<TreeUnary>(&operand.context.parent);
    const bool suppressed_name = (operand.value_result ||
        std::holds_alternative<PrivateFieldInferredName>(operand.inferred_name)) &&
        !std::holds_alternative<NoInferredName>(operand.inferred_name) &&
        (std::holds_alternative<FunctionExpr>(expression) || std::holds_alternative<ClassExpr>(expression));
    if (suppressed_name || (operand.value_result && unary_parent && *unary_parent == TreeUnary::kTypeof &&
        std::holds_alternative<GlobalNameExpr>(expression))) {
      Append("(0, "); Push(std::string_view(")"));
      operand.context = {}; operand.inferred_name = {};
    }
    if (const auto* unary = std::get_if<UnaryExpr>(&expression);
        unary && unary->operation == TreeUnary::kNot) {
      operand.id = unary->operand; operand.inferred_name = {};
      Push(BooleanOperand{operand, true}); return;
    }
    if (const auto* conditional = std::get_if<ConditionalExpr>(&expression);
        conditional && BooleanChoice(*conditional, operand, false)) return;
    // Group only after all value/name/Boolean projections above. Uncovered
    // contexts retain the node's old grouping. No reference wrapper is removed.
    const bool readable = std::holds_alternative<AwaitExpr>(expression) ||
        std::holds_alternative<SequenceExpr>(expression) ||
        std::holds_alternative<UpdateExpr>(expression) ||
        std::holds_alternative<MemberMutationExpr>(expression) ||
        std::holds_alternative<ConditionalExpr>(expression) ||
        std::holds_alternative<AssignmentExpr>(expression) ||
        std::holds_alternative<FunctionExpr>(expression) ||
        std::holds_alternative<EmptyObjectExpr>(expression) ||
        (std::get_if<ObjectExpr>(&expression) && std::get<ObjectExpr>(expression).kind == AggregateKind::kObject);
    const bool grouped = readable ? ReadableGrouping(expression, {operand.context, operand.statement_start}, ExpressionHeadFacts(expression)).Parenthesized() :
        TreeOperandGrouping(expression, operand.context);
    if (grouped && !std::holds_alternative<FunctionExpr>(expression)) { Append("("); Push(std::string_view(")")); }
    if (grouped) {
      operand.statement_start = false;
      operand.context.in = InOperatorGrammar::kAllowed;
    }
    std::visit([&](const auto& node) {
      if constexpr (std::is_same_v<std::decay_t<decltype(node)>, ClassExpr>) Expression(node, id, operand.inferred_name, operand);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, LogicalExpr> ||
          std::is_same_v<std::decay_t<decltype(node)>, ConditionalExpr> ||
          std::is_same_v<std::decay_t<decltype(node)>, SequenceExpr>)
        Expression(node, operand.observation, operand.statement_start, operand.context.in);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, ObjectExpr> ||
          std::is_same_v<std::decay_t<decltype(node)>, EmptyObjectExpr>) {
        Expression(node, false);
      }
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, MemberExpr>) {
        if (node.lookup == analysis::PropertyLookup::kSuper) { SuperMember(node); return; }
        const auto* context = std::get_if<PostfixContext>(&operand.context.parent);
        Member(node.base, node.key, context && *context == PostfixContext::kConstructor ?
            PostfixContext::kConstructor : PostfixContext::kMemberBase, false, operand.statement_start);
      }
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, FunctionExpr>) Expression(node, grouped);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, PrivateFieldExpr>) {
        const auto* context = std::get_if<PostfixContext>(&operand.context.parent);
        Expression(node, context && *context == PostfixContext::kConstructor ?
            PostfixContext::kConstructor : PostfixContext::kMemberBase, operand.statement_start, operand.context.in);
      }
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, AssignmentExpr>) {
        if (node.installation != MemberInstallation::kNone) InstallMember(node, operand.observation);
        else Expression(node, operand.statement_start, operand.context.in);
      }
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, BinaryExpr> ||
          std::is_same_v<std::decay_t<decltype(node)>, MemberMutationExpr>)
        Expression(node, operand.statement_start, operand.context.in);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, CallExpr>) Expression(node, operand.statement_start);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, ExplicitReceiverCallExpr> ||
                         std::is_same_v<std::decay_t<decltype(node)>, FieldDefinitionExpr>) Expression(node, id);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, GlobalNameExpr> ||
          std::is_same_v<std::decay_t<decltype(node)>, YieldExpr>) Expression(node, operand.context.in);
      else if constexpr (std::is_same_v<std::decay_t<decltype(node)>, TreeLiteral>) ContextLiteral(node,operand);
      else Expression(node);
    }, Tree().expressions[id.value].expression);
  }
  void Run(EndExpression end) {
    Result().expressions[end.id.value].end = written_;
    if (enum_capture_ && enum_capture_->owner == current_ && enum_capture_->value->expression == end.id)
      enum_capture_ = nullptr;
  }
  void Run(ProjectElidedOperands projection) {
    // Normalize origins of every omitted owned operand, independent of the
    // expression's grammar. Retained descendants keep their actual spans.
    // The committed replacement alone selects execution; printing adds none.
    VisitExpressionChildren(Tree(),Tree().expressions[projection.expression.value].expression,[&](ExprId child) {
      Push(ProjectedExpression{child,Result().expressions[projection.expression.value].begin,written_,GeneratedExtent::kSpan,projection.retained});
    });
  }
  void Run(ProjectedExpression projection) {
    if(projection.retained==projection.id)return;
    // Transport omitted origins to a normalized span or explicit boundary.
    // A moved subtree belongs to its retained destination. Keep identities
    // and extent tags; never fabricate a PC or execute the omitted subtree.
    Result().expressions[projection.id.value] = {projection.begin, projection.end};
    Result().expression_extents[projection.id.value] = projection.extent;
    const auto replacement = Initializers().replacements[projection.id.value];
    bool owned_replacement = false;
    VisitExpressionChildren(Tree(), Tree().expressions[projection.id.value].expression, [&](ExprId child) {
      owned_replacement |= replacement == child;
      // Its RHS was moved to a retained read. The omitted source wrapper must
      // not overwrite that destination span, including omitted parent sequences.
      if(const auto transport=Initializers().transports[projection.id.value];transport&&transport->value==child)return;
      Push(ProjectedExpression{child, projection.begin, projection.end, projection.extent, projection.retained});
    });
    // A forwarded RHS has left its original omitted statement. If its final
    // destination is itself omitted, retain its origin at this boundary too.
    // Direct RHS replacements are already owned children; do not visit twice.
    if (replacement && !owned_replacement)
      Push(ProjectedExpression{*replacement, projection.begin, projection.end, projection.extent, projection.retained});
  }
  void Run(Indent indent) {
    constexpr std::string_view kIndent = "  ";
    for (std::size_t i = 0; i < indent.depth; ++i) Append(kIndent);
  }
  void ProjectDeclarationOrigins(StmtId statement,std::optional<ExprId> retained) {
    VisitStatementExpressions(Tree().statements[statement.value].statement,[&](ExprId expression) {
      if(retained==expression)return;
      Push(ProjectedExpression{expression,written_,written_,GeneratedExtent::kBoundary,retained});
    });
  }
  void PrintCompletion(const DeclarationCompletion& completion,StmtId statement,bool declarator=false,bool header=false) {
    ProjectDeclarationOrigins(statement,completion.evaluation);
    if(declarator) {
      Name(completion.binding);
      if(completion.evaluation) {
        Append(" = (");Push(std::string_view(", void 0)"));
        Push(ExpressionOperand{*completion.evaluation,{}, {},ExpressionObservation::kDiscarded});
      }else if(completion.declaration==DeclarationKind::kConst)Append(" = void 0");
      return;
    }
    if(header) {
      if(completion.evaluation) {
        Append("(");Push(std::string_view(")"));
        Push(std::string_view(" = void 0"));Push(SymbolName{completion.binding});Push(std::string_view(", "));
        Push(ExpressionOperand{*completion.evaluation,{}, {},ExpressionObservation::kDiscarded});
      }else {Name(completion.binding);Append(" = void 0");}
      return;
    }
    Push(std::string_view(";"));
    if(completion.kind==DeclarationCompletionKind::kAssignUndefined || completion.declaration==DeclarationKind::kConst)
      Push(std::string_view(" = void 0"));
    Push(SymbolName{completion.binding});
    if(completion.kind==DeclarationCompletionKind::kInitialize)
      Push(std::string_view(completion.declaration==DeclarationKind::kConst?"const ":"let "));
    if(completion.evaluation) {
      Push(Indent{depth_});Push(std::string_view(";\n"));
      Push(ExpressionOperand{*completion.evaluation,{}, {},ExpressionObservation::kDiscarded});
    }
  }
  void PrintDeclarationValue(const DeclarationValue& value,StmtId statement) {
    ProjectDeclarationOrigins(statement,value.value);Push(std::string_view(";"));
    if(value.target) {
      Name(*value.target);Append(" = ");
      Push(ExpressionOperand{value.value,{ExpressionGrammar::kAssignmentValue},
          Tree().symbols[Initializers().Storage(*value.target).value].name});
    }else Push(value.value);
  }
  void StatementNode(const BlockStmt& node, Statement at) {
    const auto& row = Variables().readable.statements[at.id.value];
    if (row.branch == ReadableBranch::kFallthroughDispatch) {
      // The enclosing cases own all key statements. Retire only the
      // boundaries and the proven direct miss in this dispatch block.
      for (unsigned i = 0; i <= node.child_count; ++i) Boundary({at.id,i});
      for (unsigned i = 0; i < node.child_count; ++i) {
        const auto child = Tree().children[node.first_child+i];
        if (Initializers().omitted[child.value] ||
            std::holds_alternative<BreakStmt>(Tree().statements[child.value].statement))
          Push(ElideStatement{child});
      }
      Push(Statement{Variables().readable.continuation[at.id.value],at.depth});
      return;
    }
    if (row.branch == ReadableBranch::kFallthroughCases) {
      // Recovery proved that every entry before the inner region is
      // a binding boundary. Keep its physical position and source span.
      unsigned start = 0;
      Boundary({at.id, 0});
      while (start + 1 < node.child_count &&
             Initializers().omitted[Tree().children[node.first_child + start].value]) {
        OmitBindingStatement(Tree().children[node.first_child + start]);
        Boundary({at.id, ++start});
      }
      const auto first = Tree().children[node.first_child + start];
      if (!row.next_case || row.trailing_case) {
        Push(std::string_view("}")); Push(Indent{at.depth}); Push(std::string_view("\n"));
      }
      if (row.next_case) {
        if (row.trailing_case) Push(std::string_view(": {}"));
        if (row.default_test) {
          Push(std::string_view("default"));
          Push(Indent{at.depth + 1});
          Push(std::string_view(":\n"));
        }
        Push(Statement{Variables().readable.continuation[at.id.value], at.depth});
        Push(Indent{at.depth});
        Push(std::string_view("\n"));
      }
      Push(std::string_view("}")); Push(Indent{at.depth + 1});
      Push(BlockCursor{at.id, start + 1, at.depth + 2, BlockForm::kList});
      Push(std::string_view(": {\n"));
      Push(Statement{first, at.depth});
      return;
    }
    if (row.branch == ReadableBranch::kChoiceGate || row.branch == ReadableBranch::kChoiceElse) {
      // The outer cursor owns the suffix and closes the final brace.
      // Keep every inner source boundary, even for an empty local arm.
      Boundary({at.id,0});
      const bool effects = row.branch == ReadableBranch::kChoiceElse;
      if (effects) {
        Push(std::string_view("} else {"));
        Push(Indent{at.depth});
      }
      const auto head = Tree().children[node.first_child];
      const auto& plan = Variables().readable.statements;
      if (plan[head.value].branch == ReadableBranch::kDisjunct) {
        unsigned count = 1;
        while (count < node.child_count && plan[Tree().children[node.first_child+count-1].value].join_next)
          ++count;
        Append("if (!(");
        Push(BlockCursor{at.id,count,at.depth+1,BlockForm::kList});
        Push(std::string_view(")) {\n"));
        for (auto i=count; i>0; --i) {
          Push(Statement{Tree().children[node.first_child+i-1],at.depth});
          if (i>1) Push(BlockBoundary{at.id,i-1});
        }
      } else {
        Push(BlockCursor{at.id,1,at.depth+1,BlockForm::kList});
        if (effects) Push(std::string_view("\n"));
        Push(Statement{head,at.depth});
      }
      return;
    }
    if (row.branch == ReadableBranch::kInlineTransfer) {
      // JumpOnly proved that the scope is empty apart from a labelled
      // transfer and omitted expressions. Keep their source boundaries.
      const auto jump = Variables().readable.continuation[at.id.value];
      for (auto i = node.child_count; i; --i) {
        const auto child = Tree().children[node.first_child+i-1];
        if (child == jump) Push(Statement{child,at.depth});
        else Push(ElideStatement{child});
      }
      return;
    }
    if (row.branch == ReadableBranch::kGuardCase) {
      if (row.grouped_case) {
        Push(ElideStatement{Tree().children[node.first_child+node.child_count-1]});
        Push(ElideStatement{Tree().children[node.first_child+node.child_count-2]});
        if (node.child_count > 3) {
          Push(std::string_view("}")); Push(Indent{at.depth+1});
          for (unsigned i=node.child_count-2; i>1; --i)
            PushListItem(Tree().children[node.first_child+i-1],at.depth+2);
          Push(std::string_view(": {\n"));
        } else Push(std::string_view(":"));
        Push(Statement{Tree().children[node.first_child], at.depth, BlockForm::kBraced, true});
        return;
      }
      if (!row.next_case) {
        Push(std::string_view("}")); Push(Indent{at.depth}); Push(std::string_view("\n"));
      }
      Push(std::string_view("}")); Push(Indent{at.depth + 1});
      Push(BlockCursor{at.id, 1, at.depth + 2, BlockForm::kList});
      Push(std::string_view(": {\n"));
      Push(Statement{Tree().children[node.first_child], at.depth, BlockForm::kBraced, true});
      return;
    }
    if (Variables().readable.statements[at.id.value].branch == ReadableBranch::kGuardSuffix) {
      Append("if (");
      Push(std::string_view(") {"));
      Push(BlockCursor{at.id, 0, at.depth, BlockForm::kElseIf});
      return;
    }
    if (StaticBody() && !static_sequences_.empty() && static_sequences_[at.id.value]) {
      Push(BlockCursor{at.id, 0, at.depth}); return;
    }
    if (at.block == BlockForm::kElseIf) {
      for (std::uint32_t i = 0; i < node.child_count; ++i) {
        const auto item = Tree().children[node.first_child+i];
        const auto style = Variables().readable.statements[item.value].branch;
        if (RequiresElseBlock(style)) {
          at.block = BlockForm::kBraced;
          break;
        }
      }
    }
    if(at.block!=BlockForm::kBraced){Push(BlockCursor{at.id,0,at.depth,at.block});return;}
    if (node.label && !Variables().readable.statements[at.id.value].omit_label) {
#ifdef ABCD_TRACE_EXIT_RECOVERY
      const auto& evidence = Variables().readable.exit_evidence.at(node.label->value);
      using Guard = ReadableStatements::ExitEvidence::Guard;
      const char* reason = "inactive";
      switch (evidence.guard) {
        case Guard::kInactive: break;
        case Guard::kProtected: reason = "protected"; break;
        case Guard::kLayout: reason = "layout"; break;
        case Guard::kNoTail: reason = "no_tail"; break;
        case Guard::kIncomplete: reason = "incomplete"; break;
        case Guard::kComplete: reason = "complete"; break;
      }
      std::fprintf(stderr, "abcd.exit method=%u owner=%u stmt=%u label=%u offset=%zu "
          "guard=%s required=%u staged=%u group=%lld joint=%u remaining=%lld "
          "guard_list=%s guard_site=%lld fallthrough=%s fallthrough_site=%lld\n",
          Tree().method.value, Tree().owner.value, at.id.value, node.label->value, written_,
          reason, evidence.required, evidence.staged,
          evidence.group ? static_cast<long long>(evidence.group->value) : -1LL,
          evidence.joint, evidence.remaining,
          evidence.guard_list.reason.data(),
          evidence.guard_list.witness ? static_cast<long long>(evidence.guard_list.witness->value) : -1LL,
          evidence.fallthrough.reason.data(),
          evidence.fallthrough.witness ? static_cast<long long>(evidence.fallthrough.witness->value) : -1LL);
#endif
      Label(*node.label); Append(": ");
    }
    if (node.label && at.list_item && Variables().readable.statements[at.id.value].omit_label &&
        node.child_count && Variables().readable.statements[Tree().children[node.first_child].value].branch ==
            ReadableBranch::kGuardSuffix) {
      Push(BlockCursor{at.id, 0, at.depth, BlockForm::kElseIf});
      return;
    }
    if (!ProgramBody() || at.id != Tree().body) Append("{\n");
    const auto search = Variables().readable.statements[at.id.value].branch;
    if (search == ReadableBranch::kMatchScope || search == ReadableBranch::kSelectionScope) {
      Run(Indent{at.depth + 1});
      Append("let "); MatchName();
      Append(search == ReadableBranch::kMatchScope ? " = false;\n" : ";\n");
    }
    if(at.id==Tree().body && Tree().concurrent) {
      // OH7 binder Scope::Find records requests when crossing the function
      // scope. Parameter initializers are outside it and still observe any
      // enclosing concurrent body. Enter this proof with the directive.
      const auto& directive = *Tree().concurrent;
      if (concurrent_proofs_.size() == concurrent_proofs_.capacity()) {
        const auto capacity = concurrent_proofs_.capacity(), next = capacity ? capacity * 2 : 1;
        if (next <= capacity) throw Error::kResourceLimit;
        concurrent_proofs_.reserve(next);
      }
      concurrent_proofs_.push_back(CheckConcurrentUses([&]() {
        return std::make_unique<ConcurrentReferenceProof>(directive.Method(),
            ModuleOwnerId{directive.Record().value}, directive.Requests(), directive.Bindings());
      }));
      Run(Indent{at.depth+1});Append("\"use concurrent\";\n");
    }
    if(at.id==Tree().body && Tree().sendable) {
      Run(Indent{at.depth+1});Append("\"use sendable\";\n");
    }
    if (at.id == Tree().body && scope_ && scope_->family_destination == FamilySourceDestination::kCommonJs &&
        std::ranges::any_of(Tree().expressions, [](const auto& item) {
          const auto* cls = std::get_if<ClassExpr>(&item.expression);
          return cls && cls->key_timing == ClassKeyTiming::kSaved;
        })) {
      if (ProgramBody() || StaticBody() || Tree().sendable || Tree().concurrent || Tree().generator_invocation_end ||
          Tree().identity.contract != SourceContract::kLanguageSourceV10) throw Error::kUnsupportedContext;
      Run(Indent{at.depth + 1}); Append("let "); GeneratorMethodName("classKeys"); Append(";\n");
      if (class_key_cache_.size() <= current_) class_key_cache_.resize(current_ + 1);
      class_key_cache_[current_] = true;
    }
    if (at.id == Tree().body && CloseSelection()) {
      Run(Indent{at.depth + 1});
      Append("let "); Append(scope_->close_frames->Marker()); Append(" = false");
      if (CloseSelection()->live && CloseSelection()->live->captures_at_throw) {
        Append(", "); Append(scope_->close_frames->Pending()); Append(" = false");
      }
      if (!CloseSelection()->returns.empty() || !Initializers().frame_resets_return.empty() ||
          !Initializers().frame_transfers_return.empty()) {
        Append(", "); Append(scope_->close_frames->Payload());
      }
      Append(";\n");
      close_emissions_[current_].declared = true;
      Result().arkts |= !CloseSelection()->returns.empty();
    }
    if (const auto* selection = CloseSelection(); selection && selection->live &&
        selection->live->captures_at_throw) {
      const auto& plan = Initializers();
      const auto offset = selection->live->reads.size() + plan.frame_markers.size() +
          plan.frame_resets_before.size() + plan.frame_resets_return.size() + plan.frame_transfers_before.size() +
          plan.frame_transfers_return.size() + plan.frame_resets_after.size();
      if (MarkedFrameSite(at.id, plan.frame_capture_handlers, offset)) {
        const auto& names = *scope_->close_frames;
        Run(Indent{at.depth + 1});
        Append("if ("); Append(names.Pending()); Append(") ");
        Append(names.Marker()); Append(" = "); Append(names.Pending()); Append(";\n");
        Run(Indent{at.depth + 1});
        Append(names.Pending()); Append(" = false;\n");
      }
    }
    if (PreserveNativeSlots()) {
      const auto& slots = Tree().native_capture_slots[at.id.value];
      if (!slots.empty()) {
        Result().arkts = true;
        const auto inner = at.depth + (at.id != Tree().body || !ProgramBody());
        if (at.id != Tree().body) { Run(Indent{inner}); Append("for (;;) {\n"); }
        Run(Indent{inner + (at.id != Tree().body)});
        // es2abc assigns captured slots during binding, before dead-code
        // elimination. The arrow never executes and reads no uninitialized cell.
        Append("if (false) { void (() => [");
        for (std::size_t i = 0; i < slots.size(); ++i) {
          if (i) Append(", ");
          Name(slots[i]);
        }
        Append("]); }\n");
        if (at.id != Tree().body) ++at.depth;
      }
    }
    Push(BlockCursor{at.id, 0, at.depth, at.block, at.predicate_cases});
  }
  bool FunctionDeclaration(SymbolId symbol, ExprId value) {
    const auto* function = std::get_if<FunctionExpr>(&Tree().expressions[value.value].expression);
    if (!function) return false;
    const auto& original = Tree().names[Tree().symbols[symbol.value].name.value];
    const auto name = Names().DeclarationName(original);
    if (!name) return false;
    BeginExpression(value);
    Expression(*function, false, *name);
    return true;
  }
  void StatementNode(const DeclarationStmt& node, Statement at) {
    if (CallableEntryBody() && StoreSlot(node.symbol)) {
      if (!node.initializer || node.form == DeclarationForm::kSendableFunction) throw Error::kUnsupportedContext;
      WriteThrough(node.symbol);
      Name(node.symbol);
      Append(" = ");
      Push(std::string_view(";"));
      Push(ExpressionOperand{*node.initializer, {ExpressionGrammar::kAssignmentValue}, Tree().symbols[node.symbol.value].name});
      return;
    }
    if (node.form == DeclarationForm::kSendableFunction) {
      if (!ProgramBody() || !node.initializer || Tree().symbols[node.symbol.value].scope != Tree().body_scope)
        throw Error::kUnsupportedContext;
      const auto* function = std::get_if<FunctionExpr>(&Tree().expressions[node.initializer->value].expression);
      if (!function) throw Error::kUnsupportedContext;
      const auto& name = Tree().names[Tree().symbols[node.symbol.value].name.value];
      if (Names().BindingName(name) != name) throw Error::kUnsupportedContext;
      BeginExpression(*node.initializer);
      Expression(*function, false, name, true);
      return;
    }
    if (Tree().symbols[node.symbol.value].temporary == TemporaryReason::kEnvironmentCarry &&
        !(scope_ && IsModuleFamilyDestination(scope_->family_destination)))
      Result().javascript_only = true;
    if(const auto target=Initializers().undefined_stores[at.id.value]) {
      Name(*target);Append(" = void 0;");return;
    }
    if (ProgramBody() && default_export_ && at.id == default_export_->declaration) {
      Append("export default ");
      const auto& value = Tree().expressions[node.initializer->value].expression;
      const bool creation = std::holds_alternative<ClassExpr>(value);
      // Keep AssignmentExpression grammar. A bare function declaration would
      // initialize its export during linking; a named class declaration would
      // add an outer lexical binding. Parentheses preserve default naming and
      // original creation time without either extra binding or hoisting. The
      // common function-expression printer already supplies its own grouping.
      if (creation) Append("(");
      Push(std::string_view(creation ? ");" : ";"));
      Push(ExpressionOperand{*node.initializer, {}, DefaultInferredName{}});
      return;
    }
    const auto& binding = Tree().symbols[node.symbol.value];
    if (node.initializer && binding.declaration == DeclarationKind::kLet) {
      if (FunctionDeclaration(node.symbol, *node.initializer)) return;
      const auto* created = std::get_if<ClassExpr>(&Tree().expressions[node.initializer->value].expression);
      if (created && created->definition && Tree().names[binding.name.value] == created->definition->name) {
        const auto name = Names().Lookup(*created->definition);
        if (name.named) {
          // ECMA-262 class declarations keep the writable outer let binding
          // and creation/TDZ timing. Their added immutable self scope is safe
          // only after the common lexical plan; const destinations stay const.
          // Preserve the original initializer ID and descendant source maps.
          BeginExpression(*node.initializer);
          ClassCreation(*created, *node.initializer, ClassPrintForm::kDeclaration);
          return;
        }
      }
    }
    switch (Tree().symbols[node.symbol.value].declaration) {
      case DeclarationKind::kLet: Append("let "); break;
      case DeclarationKind::kConst: Append("const "); break;
      case DeclarationKind::kParameter: case DeclarationKind::kCatchParameter:
        throw Error::kUnsupportedContext;
    }
    Name(node.symbol); Push(std::string_view(";"));
    if (node.initializer) { Append(" = "); Push(ExpressionOperand{*node.initializer, {ExpressionGrammar::kAssignmentValue}, Tree().symbols[node.symbol.value].name}); }
  }
  void ObjectRestKeySelectorName() {
    const auto name = Names().object_rest_key_selector;
    if (!name) throw Error::kUnsupportedContext;
    Append(kObjectRestKeySelector);
    Numeric(*name);
  }
  void Run(ObjectRestCursor at) {
    if(at.index==at.pattern->fields.size()) { Append("...");Name(at.pattern->target);return; }
    const auto& field=at.pattern->fields[at.index];const auto& member=std::get<MemberExpr>(Tree().expressions[field.expression.value].expression);
    Push(ObjectRestCursor{at.pattern, at.index + 1});
    Push(std::string_view(", "));
    if (field.cell_store) BeginExpression(field.cell_store->assignment);
    BeginExpression(field.expression);
    if (const auto& fallback = field.fallback) {
      const auto& value = Tree().expressions[fallback->fallback.value].expression;
      // An original conditional arm does not name an anonymous function.
      // The comma expression retains that behavior at a naming initializer.
      const bool anonymous = std::holds_alternative<FunctionExpr>(value) ||
          std::holds_alternative<ClassExpr>(value);
      if (anonymous) Push(std::string_view(")"));
      Push(ExpressionOperand{fallback->fallback, {ExpressionGrammar::kAssignmentValue}});
      Push(std::string_view(anonymous ? " = (0, " : " = "));
    }
    Push(SymbolName{field.cell_store ? field.cell_store->target : field.target});
    Push(std::string_view(": "));
    if(const auto* key=std::get_if<NameId>(&member.key))Key(Tree().names[key->value]);
    else {
      const auto excluded_key = Tree().arguments[at.pattern->keys.first + at.index];
      if (field.split_key) {
        // The pinned Ark frontend evaluates the key first for the raw rest
        // exclusion and again for the Get. Select the already saved operands
        // in that order, without evaluating either producer a second time.
        Append("[("); ObjectRestKeySelectorName(); Append(" = !");
        ObjectRestKeySelectorName(); Append(") ? ");
        Push(std::string_view("]"));
        Push(ExpressionOperand{std::get<ComputedKey>(member.key).expression,
            {ExpressionGrammar::kAssignmentValue}});
        Push(std::string_view(" : "));
        Push(ExpressionOperand{excluded_key, {ExpressionGrammar::kAssignmentValue}});
        return;
      }
      // The pinned frontend otherwise excludes an identifier's spelling. A
      // certified private String snapshot is inert to read twice: the value
      // sequence forces the computed-key lowering without repeating its producer.
      const bool snapshot=std::holds_alternative<SymbolExpr>(Tree().expressions[excluded_key.value].expression);
      Push(std::string_view(snapshot?")]":"]"));Push(ExpressionOperand{excluded_key,{ExpressionGrammar::kAssignmentValue}});Push(std::string_view(snapshot?"[(0, ":"["));}
  }
  void PrintObjectRest(StmtId statement, const ObjectRestSurface& pattern) {
    const auto& rest = std::get<ObjectRestExpr>(Tree().expressions[pattern.expression.value].expression);
    if (pattern.uses_ark_keys) {
      Append("{\n"); Run(Indent{depth_ + 1});
      Append("let "); ObjectRestKeySelectorName(); Append(" = false;\n");
      Run(Indent{depth_ + 1});
      Push(std::string_view("}")); Push(Indent{depth_}); Push(std::string_view("\n"));
    }
    Append("("); Push(std::string_view(");"));
    if (const auto* node = std::get_if<ExpressionStmt>(&Tree().statements[statement.value].statement)) {
      const auto* store = pattern.at_first_read && pattern.fields.front().cell_store
          ? &*pattern.fields.front().cell_store : nullptr;
      if (!store || node->expression != store->assignment) BeginExpression(node->expression);
    }
    BeginExpression(pattern.expression); Append("{");
    for (std::uint32_t k = 0; k < rest.keys.count; ++k) {
      Push(ProjectedExpression{Tree().arguments[rest.keys.first+k],written_,written_,GeneratedExtent::kBoundary,{}});
    }
    Push(ExpressionOperand{rest.source,{ExpressionGrammar::kAssignmentValue}});
    Push(std::string_view("} = ")); Push(ObjectRestCursor{&pattern,0});
  }
  void DiscardedPatternElement(std::uint32_t index) {
    const auto group = Names().discarded_pattern_group;
    if (!group) throw Error::kUnsupportedContext;
    Append(kDiscardedPatternElement); Numeric(*group); Append("_"); Numeric(index);
  }
  void ArrayRestName(const ArrayPatternSurface& pattern, std::string_view role) {
    DiscardedPatternElement(pattern.first_target);
    Append("_rest");
    Append(role);
  }
  void ArrayRestTarget(const ArrayPatternSurface& pattern, const ArrayPatternTarget& target,
      std::uint32_t index) {
    if (pattern.stage_rest_declarations && target.declaration) {
      ArrayRestName(pattern, "Value");
      Numeric(index);
    } else {
      Name(*target.symbol);
    }
  }
  void Run(ArrayPatternFallback fallback) {
    Append(" = ");
    Expression(*fallback.value);
  }
  void Run(ArrayPatternCursor at) {
    if (at.index == at.pattern->target_count) return;
    const auto index = at.pattern->first_target + at.index;
    const auto& targets = Variables().array_patterns.targets;
    const auto& target = targets[index];
    Push(ArrayPatternCursor{at.pattern, at.index + 1});
    if (target.kind == ArrayTargetKind::kClose) {
      Append("]");
      if (target.initializer) {
        Append(" = ");
        Push(ExpressionOperand{*target.initializer, {ExpressionGrammar::kAssignmentValue}});
      }
      return;
    }
    if (target.kind == ArrayTargetKind::kCloseObject) { Append("}"); return; }
    if (at.index && targets[index - 1].kind != ArrayTargetKind::kOpen &&
        targets[index - 1].kind != ArrayTargetKind::kOpenObject) Append(", ");
    if (target.kind == ArrayTargetKind::kOpen) { Append("["); return; }
    if (target.kind == ArrayTargetKind::kOpenObject) { Append("{"); return; }
    if (target.property) { Key(Tree().names[target.property->value]); Append(": "); }
    if (target.fallback) Push(ArrayPatternFallback{&*target.fallback});
    if (target.initializer) {
      Push(ExpressionOperand{*target.initializer, {ExpressionGrammar::kAssignmentValue}});
      Push(std::string_view(" = "));
    }
    if (const auto& carried = target.carried) {
      // The private Reference is prepared before the step. Its setter
      // makes the checked wrapper and publishes it at the original write,
      // before a later step or IteratorClose can invoke user code.
      static_assert(kSourceResourceFailures == ResourceFailureScope::kExcluded);
      Append("({set value("); DiscardedPatternElement(index); Append(") { ");
      Push(std::string_view("; }}).value"));
      BeginExpression(carried->write);
      Name(carried->storage); Append(" = ");
      BeginExpression(carried->wrapper);
      Append("["); DiscardedPatternElement(index); Append("]");
    } else if (target.store_count) {
      static_assert(kSourceResourceFailures == ResourceFailureScope::kExcluded);
      Append("({set value("); DiscardedPatternElement(index); Append(") { ");
      const auto& origin = Variables().array_patterns.members[target.statement.value];
      if (const auto* write = std::get_if<ExprId>(&origin); write && !target.initializer) BeginExpression(*write);
      Name(*target.symbol); Append(" = "); DiscardedPatternElement(index);
      Push(std::string_view("; }}).value"));
      const auto stores = std::span(Variables().array_patterns.stores)
          .subspan(target.first_store, target.store_count);
      for (auto store = stores.rbegin(); store != stores.rend(); ++store) {
        Push(ExpressionOperand{store->assignment, {ExpressionGrammar::kExpression}, {},
                               ExpressionObservation::kDiscarded, false, true});
        Push(std::string_view("; "));
      }
    } else if (target.symbol) {
      const auto& origin = Variables().array_patterns.members[target.statement.value];
      if (const auto* write = std::get_if<ExprId>(&origin); write && !target.initializer) BeginExpression(*write);
      Name(*target.symbol);
    } else if (target.member_assignment) {
      BeginExpression(*target.member_assignment);
      const auto& assignment = std::get<AssignmentExpr>(Tree().expressions[target.member_assignment->value].expression);
      const auto& member = std::get<MemberTarget>(assignment.target);
      const auto base = target.base ? target.base->value : member.base;
      Member(base, target.key ? MemberKey{ComputedKey{target.key->value}} : member.key);
    } else DiscardedPatternElement(index);
  }
  void Run(ArrayRestCursor at) {
    const auto& pattern = *at.pattern;
    const auto targets = std::span(Variables().array_patterns.targets).subspan(pattern.first_target, pattern.target_count);
    const auto prefix = targets.first(targets.size() - 1);
    const auto line = [&](std::size_t indent) { Append("\n"); Run(Indent{depth_ + indent}); };
    Append(") {");
    if (!prefix.empty()) {
      line(2);
      Append("switch ("); ArrayRestName(pattern, "Prefix"); Append(") {");
      for (std::uint32_t i = 0; i < prefix.size(); ++i) {
        line(3);
        Append("case "); Numeric(i); Append(":");
        if (prefix[i].symbol) {
          line(4);
          ArrayRestTarget(pattern, prefix[i], i);
          Append(" = "); ArrayRestName(pattern, "Item");
          if (prefix[i].fallback) {
            Append(" === void 0 ? "); Expression(*prefix[i].fallback);
            Append(" : "); ArrayRestName(pattern, "Item");
          }
          Append(";");
        }
        line(4);
        ArrayRestName(pattern, "Prefix"); Append(" += 1;");
        line(4);
        Append("continue;");
      }
      line(2);
      Append("}");
    }
    // Ark's rest loop performs a strict indexed Set, including inherited
    // setters. Native rest syntax defines an own property on other runtimes.
    line(2);
    ArrayRestName(pattern, "Array"); Append("["); ArrayRestName(pattern, "Index"); Append("] = ");
    ArrayRestName(pattern, "Item"); Append(";");
    line(2);
    ArrayRestName(pattern, "Index"); Append(" += 1;");
    line(1);
    Append("}");
    for (std::uint32_t i = 0; i < prefix.size(); ++i) {
      if (!prefix[i].symbol) continue;
      line(1);
      Append("if ("); ArrayRestName(pattern, "Prefix"); Append(" <= "); Numeric(i); Append(") ");
      ArrayRestTarget(pattern, prefix[i], i); Append(" = ");
      if (prefix[i].fallback) Expression(*prefix[i].fallback);
      else Append("void 0");
      Append(";");
    }
    if (targets.back().symbol) {
      line(1);
      ArrayRestTarget(pattern, targets.back(), pattern.target_count - 1);
      Append(" = "); ArrayRestName(pattern, "Array"); Append(";");
    }
    line(0);
    Append("}");
    if (pattern.stage_rest_declarations) {
      for (std::uint32_t i = 0; i < targets.size(); ++i) {
        const auto& target = targets[i];
        if (!target.declaration) continue;
        line(0);
        Append(*target.declaration == DeclarationKind::kConst ? "const " : "let ");
        Name(*target.symbol); Append(" = ");
        ArrayRestTarget(pattern, target, i); Append(";");
      }
    }
  }
  const AssignmentExpr& SelectionStore(StmtId statement) const {
    const auto expression = std::get<ExpressionStmt>(Tree().statements[statement.value].statement).expression;
    return std::get<AssignmentExpr>(Tree().expressions[expression.value].expression);
  }
  void StatementNode(ExpressionStmt node, Statement at) {
    if (ProgramBody() && !accessor_calls_.empty() && accessor_calls_[at.id.value]) {
      if (accessor_calls_[at.id.value] != node.expression || !pending_accessor_calls_) throw Error::kUnsupportedContext;
      accessor_calls_[at.id.value].reset();
      --pending_accessor_calls_;
      return;
    }
    if (Variables().readable.statements[at.id.value].branch == ReadableBranch::kSelectionStore) {
      const auto& store = SelectionStore(at.id);
      Push(std::string_view(";"));
      BeginExpression(node.expression);
      Name(std::get<SymbolTarget>(store.target).symbol);
      Append(" = "); MatchName(); Append(" ?? ");
      Push(ExpressionOperand{store.value, {ExpressionGrammar::kAssignmentValue}});
      return;
    }
    if (const auto* created = std::get_if<ClassExpr>(&Tree().expressions[node.expression.value].expression);
        created && created->definition && created->definition->sendable_module_declaration) {
      BeginExpression(node.expression);
      ClassCreation(*created, node.expression, ClassPrintForm::kDeclaration);
      return;
    }
    const auto& initializer = Initializers().statements[at.id.value];
    const auto source = initializer ? initializer->assignment : node.expression;
    if (const auto* assignment = std::get_if<AssignmentExpr>(&Tree().expressions[source.value].expression)) {
      if (const auto* created = std::get_if<ClassExpr>(&Tree().expressions[assignment->value.value].expression);
          created && created->definition && created->definition->sendable_module_declaration) {
        const auto* target = std::get_if<SymbolTarget>(&assignment->target);
        if (!target) throw Error::kUnsupportedContext;
        BeginDeclarationExpression(node.expression, source);
        // The private write follows successful creation. Use the declaration
        // plan when it fused the write with initialization of that local.
        Push(ClassSnapshotWrite{initializer ? initializer->symbol : target->symbol, created->definition->name,
            initializer ? std::optional{initializer->declaration} : std::nullopt, at.depth});
        BeginExpression(assignment->value);
        ClassCreation(*created, assignment->value, ClassPrintForm::kDeclaration);
        return;
      }
    }
    if(!Variables().array_patterns.statements.empty()&&Variables().array_patterns.statements[at.id.value]) {
      const auto& patterns=Variables().array_patterns;
      const auto& pattern=patterns.patterns[*patterns.statements[at.id.value]];
      if (pattern.initialize_private_targets) {
        Append("let ");
        bool first = true;
        for (const auto& target : std::span(patterns.targets).subspan(pattern.first_target, pattern.target_count)) {
          if (!target.declaration) continue;
          if (!first) Append(", ");
          Name(*target.symbol);
          first = false;
        }
        Append("; ");
      }
      if (pattern.strict_rest) {
        BeginExpression(node.expression);
        if (const auto* assignment = std::get_if<AssignmentExpr>(&Tree().expressions[node.expression.value].expression))
          BeginExpression(assignment->value);
        if (pattern.stage_rest_declarations) {
          const auto targets = std::span(patterns.targets).subspan(pattern.first_target, pattern.target_count);
          Append("let ");
          bool first = true;
          for (std::uint32_t i = 0; i < targets.size(); ++i) {
            if (!targets[i].declaration) continue;
            if (!first) Append(", ");
            ArrayRestTarget(pattern, targets[i], i);
            first = false;
          }
          Append("; ");
        }
        Append("{\n");
        Run(Indent{depth_ + 1});
        Append("const "); ArrayRestName(pattern, "Array"); Append(" = [];\n");
        Run(Indent{depth_ + 1});
        Append("let "); ArrayRestName(pattern, "Index"); Append(" = 0;\n");
        if (pattern.target_count > 1) {
          Run(Indent{depth_ + 1});
          Append("let "); ArrayRestName(pattern, "Prefix"); Append(" = 0;\n");
        }
        Run(Indent{depth_ + 1});
        Append("for (const "); ArrayRestName(pattern, "Item"); Append(" of ");
        Push(ArrayRestCursor{&pattern});
        Push(ExpressionOperand{pattern.iterable, {ExpressionGrammar::kAssignmentValue}});
        return;
      }
      const bool local_discards = pattern.discard_count && !pattern.declaration;
      if (local_discards) {
        // Real assignment targets still refer to their outer bindings. Each
        // additional target is a private, initialized writable local.
        Append("{ let ");
        bool first = true;
        for (std::uint32_t k = 0; k < pattern.target_count; ++k) {
          const auto index = pattern.first_target + k;
          if (patterns.targets[index].kind != ArrayTargetKind::kElement ||
              patterns.targets[index].symbol || patterns.targets[index].member_assignment ||
              patterns.targets[index].carried) continue;
          if (!first) Append(", ");
          DiscardedPatternElement(index);
          first = false;
        }
        Append("; ");
      }
      // Folded step/close statements keep their origins at the following
      // boundary; this acquisition owns the native pattern text.
      BeginExpression(node.expression);
      if(const auto* assignment=std::get_if<AssignmentExpr>(&Tree().expressions[node.expression.value].expression))
        BeginExpression(assignment->value);
      if(pattern.declaration) Append(*pattern.declaration==DeclarationKind::kConst?"const ":"let ");
      Append("[");
      Push(std::string_view(local_discards ? "; }" : ";"));
      Push(ExpressionOperand{pattern.iterable,{ExpressionGrammar::kAssignmentValue}});
      Push(std::string_view("] = "));
      Push(ArrayPatternCursor{&pattern, 0});
      return;
    }
    if (initializer) {
      const auto& assignment = std::get<AssignmentExpr>(Tree().expressions[initializer->assignment.value].expression);
      BeginDeclarationExpression(node.expression, initializer->assignment);
      if (FunctionDeclaration(initializer->symbol, assignment.value)) return;
      Append(initializer->declaration == DeclarationKind::kConst ? "const " : "let ");
      Name(initializer->symbol); Append(" = ");
      if (StaticBody() && !receiver_aliases_.empty() && static_groups_[at.id.value]) {
        auto& receiver = receiver_aliases_[initializer->symbol.value];
        if (receiver && receiver->assignment == initializer->assignment) receiver->ready = true;
      }
      Push(std::string_view(";"));
      Push(ExpressionOperand{assignment.value, {ExpressionGrammar::kAssignmentValue},
          Tree().symbols[Initializers().Storage(initializer->symbol).value].name});
      return;
    }
    if (Variables().readable.statements[at.id.value].branch == ReadableBranch::kReturnStored) {
      const auto& store = std::get<AssignmentExpr>(Tree().expressions[node.expression.value].expression);
      Push(std::string_view(";"));
      Push(SymbolName{std::get<SymbolTarget>(store.target).symbol});
      Push(std::string_view("return "));
      Push(Indent{at.depth});
      Push(std::string_view("\n"));
    }
    Push(std::string_view(";")); Push(ExpressionOperand{node.expression, {ExpressionGrammar::kExpression}, {}, ExpressionObservation::kDiscarded, false, true});
  }
  void BeginDeclarationExpression(ExprId original, ExprId retained) {
    // The declaration pass owns the retained assignment identity. Follow only
    // its committed projections to transport origins; never reselect a store
    // from the original syntax (nested dead stores exercise this boundary).
    while (original != retained) {
      BeginExpression(original);
      const auto replacement = Initializers().replacements[original.value];
      if (!replacement) throw Error::kUnsupportedContext;
      Push(ProjectElidedOperands{original,*replacement});
      original = *replacement;
    }
    BeginExpression(retained);
  }
  // `statement_start`: this chain is the first token of an ExpressionStatement.
  // An assignment target or sequence wrapper places the statement head earlier.
  void PrintNullishStatementResult(StmtId id,ExpressionObservation observation,bool statement_start = false,
      InOperatorGrammar in = InOperatorGrammar::kAllowed) {
    if(const auto value=Nullish().statement_continuations[id.value]) {
      statement_start = false;
      in = InOperatorGrammar::kAllowed;
      Append("(");Push(std::string_view(")"));
      Push(ExpressionOperand{*value,{ExpressionGrammar::kAssignmentValue},{},observation});
      Push(std::string_view(", "));
      observation=ExpressionObservation::kDiscarded;
    }
    const auto& completions = Nullish().guarded_call_completions;
    const bool activation = !completions.empty() && completions[id.value] && completions[id.value]->needs_activation;
    PrintNullish(*Nullish().statement_projections[id.value],observation,statement_start,in,activation);
  }
  void PrintNullishStatementValue(StmtId id,bool statement_start = false) {
    const auto assignment=Nullish().statement_assignments[id.value];
    // Schedule copies outside the store so they read the optional result.
    // ComposeOptional excludes tails from nested postfix continuations.
    const auto tail = !Nullish().statement_tail_effects.empty()
        ? Nullish().statement_tail_effects[id.value] : std::nullopt;
    if (tail) {
      Append("(");
      Push(std::string_view(")"));
      Push(NullishEffects{*tail,false});
      Push(std::string_view(", "));
      statement_start = false;
    }
    bool writes = false;
    if (assignment) {
      BeginExpression(*assignment);
      const auto& store=std::get<AssignmentExpr>(Tree().expressions[assignment->value].expression);
      const auto target = std::get<SymbolTarget>(store.target).symbol;
      const auto& scopes = Initializers().scope_uses;
      // Each arm of the optional program writes the same binding. A
      // representative store alone cannot prove that all arms lost the write.
      // The committed binding projection can retire the entire storage.
      writes = scopes.empty() || !scopes[Initializers().Storage(target).value].retired;
      if (writes) { Name(target); Append(" = "); }
    }
    PrintNullishStatementResult(id, writes ? ExpressionObservation::kValue : ExpressionObservation::kDiscarded,
        statement_start && !writes);
  }
  void DispatchCase(IfStmt node, Statement at, const ReadableStatement& row) {
    if (row.case_in_alternate) std::swap(node.consequent, *node.alternate);
    const bool first = row.branch == ReadableBranch::kDispatch;
    if (!row.next_case) {
      Push(std::string_view("}")); Push(Indent{at.depth}); Push(std::string_view("\n"));
    }
    if (node.alternate) {
      if (row.next_case) {
        Push(Statement{*node.alternate, at.depth, BlockForm::kElseIf});
      } else {
        Push(Statement{*node.alternate, at.depth + 1});
        Push(std::string_view("default: ")); Push(Indent{at.depth + 1});
      }
      Push(std::string_view("\n"));
    }
    if (row.grouped_case) {
      Push(ElideStatement{node.consequent});
      Push(std::string_view(":"));
    } else if (row.flat_case) {
      Push(std::string_view("break;"));
      Push(Indent{at.depth + 2});
      Push(Statement{node.consequent, at.depth + 2, BlockForm::kList});
      Push(std::string_view(":\n"));
    } else {
      if (row.stop_case) {
        Push(std::string_view("break;")); Push(Indent{at.depth + 2}); Push(std::string_view("\n"));
      }
      Push(Statement{node.consequent, at.depth + 1});
      if (row.default_test) {
        Push(std::string_view("default: ")); Push(Indent{at.depth + 1});
        Push(std::string_view(": break;\n"));
      } else Push(std::string_view(": "));
    }
    Push(DispatchLabel{node.condition, at.depth, first, at.list_item, row.selector_on_right});
    if (!first && at.list_item) Append("  ");
    else if (!first) Run(Indent{at.depth + 1});
  }
  void Run(DispatchLabel label) {
    const auto& test = Tree().expressions[label.test.value].expression;
    BeginExpression(label.test);
    if (const auto* either = std::get_if<LogicalExpr>(&test)) {
      Push(DispatchLabel{either->right, label.depth, false, false, Variables().readable.SelectorOnRight(either->right)});
      Push(Indent{label.depth + 1});
      Push(std::string_view(":\n"));
      Push(DispatchLabel{either->left, label.depth, label.first, label.list_item,
                         Variables().readable.SelectorOnRight(either->left), label.terminal_default});
      return;
    }
    const auto* negation = std::get_if<UnaryExpr>(&test);
    if (negation) BeginExpression(negation->operand);
    auto cmp = std::get<BinaryExpr>(negation ? Tree().expressions[negation->operand.value].expression : test);
    if (label.selector_on_right) std::swap(cmp.left,cmp.right);
    Push(ExpressionOperand{cmp.right, {ExpressionGrammar::kExpression}, {}});
    Push(std::string_view("case "));
    if (label.first) {
      Push(Indent{label.depth + 1});
      // A terminal default can precede all keys. A final case falling
      // through the switch must never execute the unmatched path.
      if (label.terminal_default &&
          std::holds_alternative<BlockStmt>(Tree().statements[label.terminal_default->value].statement)) {
        Push(std::string_view("\n"));
        Push(Statement{*label.terminal_default, label.depth + 1});
        Push(std::string_view("default: "));
        Push(Indent{label.depth + 1});
      } else if (label.terminal_default) {
        Push(std::string_view("}\n"));
        Push(Indent{label.depth + 1});
        Push(std::string_view("\n"));
        Push(Statement{*label.terminal_default, label.depth + 2});
        Push(Indent{label.depth + 2});
        Push(std::string_view("default: {\n"));
        Push(Indent{label.depth + 1});
      }
      Push(std::string_view(") {\n"));
      // Splitting an embedded write requires a statement list and an
      // ordinary local read of exactly the storage just written.
      const auto* store = std::get_if<AssignmentExpr>(&Tree().expressions[cmp.left.value].expression);
      const auto* target = store ? std::get_if<SymbolTarget>(&store->target) : nullptr;
      if (label.list_item && target && !StoreSlot(target->symbol) &&
          Tree().symbols[target->symbol.value].kind == BindingKind::kCompilerTemporary &&
          Initializers().Storage(target->symbol) == target->symbol) {
        Push(SymbolName{target->symbol});
        Push(std::string_view("switch ("));
        Push(Indent{label.depth});
        Push(std::string_view(";\n"));
        Push(ExpressionOperand{cmp.left, {ExpressionGrammar::kExpression}, {},
                               ExpressionObservation::kValue, false, true});
      } else {
        Push(ExpressionOperand{cmp.left, {ExpressionGrammar::kExpression}, {}});
        Append("switch (");
      }
    } else {
      Result().expressions[cmp.left.value] = {written_, written_};
      Result().expression_extents[cmp.left.value] = GeneratedExtent::kBoundary;
    }
  }
  void StatementNode(const IfStmt& node, Statement at) {
    if(!Nullish().statement_projections.empty() && Nullish().statement_projections[at.id.value]) {
      const auto& completions = Nullish().guarded_call_completions;
      if (!completions.empty() && completions[at.id.value]) {
        const auto completion = *completions[at.id.value];
        if (!completion.needs_activation) {
          Push(NullishEffects{completion.skipped, false, true});
          Push(NullishEffects{completion.taken, false, true});
          Push(std::string_view(";"));
          PrintNullishStatementValue(at.id, true);
          return;
        }
        Append("{\n");
        Run(Indent{at.depth + 1});
        Append("let "); GuardedCallActivationName(); Append(" = false;\n");
        Run(Indent{at.depth + 1});
        Push(std::string_view("}")); Push(Indent{at.depth});
        Push(PrintGuardedCompletion{completion, at.depth + 1});
        PrintNullishStatementValue(at.id, true);
        return;
      }
      if (Nullish().statement_forms[at.id.value] == NullishStatementForm::kConditionalStore) {
        const auto& syntax = std::get<NullishFallbackSyntax>(*Nullish().statement_projections[at.id.value]);
        Push(std::string_view(";"));
        BeginExpression(*Nullish().statement_assignments[at.id.value]);
        Push(ExpressionOperand{syntax.fallback, {ExpressionGrammar::kAssignmentValue, OperandSide::kRight}});
        Push(std::string_view(" ?" "?= "));
        BeginExpression(syntax.value);
        Name(std::get<SymbolExpr>(Tree().expressions[syntax.value.value].expression).symbol);
        return;
      }
      const bool program=Nullish().statement_forms[at.id.value]==NullishStatementForm::kProgram;
      if(program) {
        Append("{\n");Run(Indent{at.depth+1});Push(std::string_view("}"));Push(Indent{at.depth});
        if(const auto transfer=Nullish().statement_transfers[at.id.value]) {
          if (Variables().readable.statements[transfer->value].omit_break) {
            Push(ElideStatement{*transfer});
          } else {
            Push(std::string_view("\n"));Push(Statement{*transfer,at.depth+1});Push(Indent{at.depth+1});
          }
        }
      }
      Push(std::string_view(program ? ";\n" : ";"));
      PrintNullishStatementValue(at.id, true);
      return;
    }
    // The usual list cursor already has the position. Synthetic routes
    // (notably a guard inside the target block) have a different owner.
    // Validate its identity before using the hint for a suffix.
    const auto after_item = [&](StmtId parent, StmtId item) {
      const auto& list = std::get<BlockStmt>(Tree().statements[parent.value].statement);
      const auto children = std::span(Tree().children).subspan(list.first_child,list.child_count);
      if (at.after && at.after <= children.size() && children[at.after-1] == item) return at.after;
      const auto found = std::ranges::find(children,item);
      if (found == children.end()) throw Error::kUnsupportedContext;
      return static_cast<std::uint32_t>(found-children.begin()+1);
    };
    const auto& row = Variables().readable.statements[at.id.value];
    auto rewrite = row.branch;
    const bool joined = IsJoinedBranch(rewrite);
    if ((joined || rewrite == ReadableBranch::kJoinedDecision || rewrite == ReadableBranch::kMoved) &&
        node.alternate) {
      const auto empty = [&](StmtId arm) {
        const auto& list = std::get<BlockStmt>(Tree().statements[arm.value].statement);
        return list.child_count == 1 &&
            Variables().readable.statements[Tree().children[list.first_child].value].omit_break &&
            (Tree().native_capture_slots.empty() || Tree().native_capture_slots[arm.value].empty());
      };
      if (empty(*node.alternate)) rewrite = ReadableBranch::kDropElse;
      else if (empty(node.consequent)) rewrite = ReadableBranch::kInvert;
    }
    if (rewrite == ReadableBranch::kFallthroughHead) {
      // Elide only the wrapper and a miss jumping past the switch. The nested
      // tests retain their own spans at their respective case labels.
      const auto& arm = std::get<BlockStmt>(Tree().statements[node.consequent.value].statement);
      OmitBindingStatement(node.consequent);
      for (unsigned i = 0; i <= arm.child_count; ++i) Boundary({node.consequent, i});
      for (unsigned i = 0; i < arm.child_count; ++i) {
        const auto child = Tree().children[arm.first_child + i];
        if (Initializers().omitted[child.value] ||
            std::holds_alternative<BreakStmt>(Tree().statements[child.value].statement))
          Push(ElideStatement{child});
      }
      DispatchLabel dispatch{node.condition, at.depth, true, false, row.selector_on_right};
      if (row.default_test) dispatch.terminal_default = Variables().readable.continuation[at.id.value];
      Push(dispatch);
      return;
    }
    if (rewrite == ReadableBranch::kCaseKey || rewrite == ReadableBranch::kFallthroughKey) {
      if (rewrite == ReadableBranch::kFallthroughKey) {
        if (node.alternate && Variables().readable.statements[node.alternate->value].branch !=
                                  ReadableBranch::kFallthroughDefault)
          Push(ElideStatement{*node.alternate});
        if (row.grouped_case) {
          Push(Statement{Variables().readable.continuation[at.id.value], at.depth});
          Push(Indent{at.depth});
          Push(std::string_view(":\n"));
        }
      }
      if (row.join_previous) Append("  ");
      Push(ElideStatement{node.consequent});
      DispatchLabel dispatch{node.condition,at.depth,!row.join_previous,
                             rewrite == ReadableBranch::kCaseKey,row.selector_on_right};
      if (rewrite == ReadableBranch::kFallthroughKey && row.default_test)
        dispatch.terminal_default = Variables().readable.continuation[node.consequent.value];
      Push(dispatch);
      return;
    }
    if (rewrite == ReadableBranch::kCaseTail) {
      const auto parent = Variables().readable.continuation[at.id.value];
      const auto start = after_item(parent,at.id);
      Append("  ");
      Push(std::string_view("}")); Push(Indent{at.depth}); Push(std::string_view("\n"));
      Push(Statement{node.consequent,at.depth+1});
      Push(std::string_view("default: ")); Push(Indent{at.depth+1});
      Push(std::string_view("}\n")); Push(Indent{at.depth+1});
      Push(std::string_view("break;\n")); Push(Indent{at.depth+2});
      Push(BlockCursor{parent,start,at.depth+2,BlockForm::kSuffix});
      Push(std::string_view(": {\n"));
      Push(DispatchLabel{node.condition,at.depth,false,true,row.selector_on_right});
      return;
    }
    if (rewrite == ReadableBranch::kTransferCase) {
      // The miss continuation is still emitted exactly once. Only the
      // case headers span the transparent relocated blocks.
      const auto next = *node.alternate;
      const auto form = Variables().braces.statements[next.value];
      const bool list = form == BraceReason::kStatementList || form == BraceReason::kElseIf ||
          Variables().readable.statements[next.value].branch == ReadableBranch::kFlat;
      Push(Statement{next,at.depth,list ? BlockForm::kList : BlockForm::kBraced});
      if (!list) Push(Indent{at.depth});
      Push(std::string_view("\n"));
      if (!row.next_case) {
        Push(std::string_view("}")); Push(Indent{at.depth}); Push(std::string_view("\n"));
      }
      if (row.grouped_case) {
        Push(ElideStatement{node.consequent});
        Push(std::string_view(":"));
      } else {
        Push(Statement{node.consequent,at.depth+1});
        Push(std::string_view(": "));
      }
      if (row.join_previous) Append("  ");
      Push(DispatchLabel{node.condition,at.depth,!row.join_previous,at.list_item,row.selector_on_right});
      return;
    }
    if (rewrite == ReadableBranch::kDispatch || rewrite == ReadableBranch::kCase) {
      DispatchCase(node, at, row);
      return;
    }
    const auto& resets = Initializers().frame_predicate_resets;
    const auto* selection = CloseSelection();
    const bool reset = selection && selection->live && !resets.empty() &&
        MarkedFrameSite(at.id, resets, close_emissions_[current_].sites.size() - resets.size());
    const auto predicate = [&](bool invert) {
      ExpressionOperand condition{node.condition, {ExpressionGrammar::kExpression}, {},
          ExpressionObservation::kTruthiness};
      if (reset) {
        // ToBoolean has no user effects. The original predicate executes
        // once and either successful outcome clears the selector.
        const auto marker = FrameWriteMarker();
        Push(std::string_view(" = false, false)")); Push(marker);
        Push(std::string_view(" = false, true) : (")); Push(marker); Push(std::string_view(" ? ("));
        condition.context = {ExpressionGrammar::kConditionalTest};
      }
      if (invert) Push(BooleanOperand{condition, true});
      else Push(condition);
    };
    if (!node.alternate && (joined || (rewrite == ReadableBranch::kMoved && row.join_previous))) {
      const auto next = Variables().readable.continuation[node.consequent.value];
      Append(row.join_previous ? "(" : row.join_next ? "if ((" : "if (");
      if (row.join_next) {
        Push(Statement{next, at.depth});
        Push(std::string_view(") && "));
      } else {
        Push(std::string_view("}"));
        Push(Indent{at.depth});
        Push(std::string_view("\n"));
        Push(Statement{next, at.depth + 1, BlockForm::kBraced, true});
        Push(Indent{at.depth + 1});
        Push(std::string_view(row.join_previous ? ")) {\n" : ") {\n"));
      }
      predicate(true);
      Push(ElideStatement{node.consequent});
      return;
    }
    if ((row.join_next || row.join_previous) &&
        (rewrite == ReadableBranch::kInvert || rewrite == ReadableBranch::kDropElse)) {
      const bool invert = rewrite == ReadableBranch::kInvert;
      const auto kept = invert ? *node.alternate : node.consequent;
      Append(row.join_previous ? "(" : "if ((");
      Push(Statement{kept, at.depth, row.join_next ? BlockForm::kList : BlockForm::kBraced});
      Push(std::string_view(row.join_next ? ") && " : ")) "));
      predicate(invert);
      Push(ElideStatement{invert ? node.consequent : *node.alternate});
      return;
    }
    if (rewrite == ReadableBranch::kGuardTransfer) {
      const auto parent = Variables().readable.continuation[at.id.value];
      const auto& arm = std::get<BlockStmt>(Tree().statements[node.consequent.value].statement);
      const auto jump = Tree().children[arm.first_child];
      const auto target = std::get<BreakStmt>(Tree().statements[jump.value].statement).target;
      const auto start = after_item(parent,target);
      Append("if (");
      Push(ElideStatement{node.consequent});
      Push(std::string_view("}"));
      Push(Indent{at.depth});
      Push(BlockCursor{parent,start,at.depth+1,BlockForm::kSuffix});
      Push(std::string_view(") {\n"));
      predicate(false);
      return;
    }
    if (rewrite == ReadableBranch::kNextIteration || rewrite == ReadableBranch::kLeaveSwitch ||
        (rewrite == ReadableBranch::kFallthroughReturn && !ProgramBody() && !StaticBody())) {
      const auto arm = row.exit_in_alternate ? *node.alternate : node.consequent;
      const auto form = Variables().braces.statements[arm.value];
      const bool list = form == BraceReason::kStatementList || form == BraceReason::kElseIf ||
          Variables().readable.statements[arm.value].branch == ReadableBranch::kFlat;
      // A statement list already terminates its last line. Only a
      // retained lexical block needs a newline after its closing brace.
      if (!list && at.list_item) Push(std::string_view("\n"));
      Push(Statement{arm, at.depth, list ? BlockForm::kList : BlockForm::kBraced});
      if (!list) Push(Indent{at.depth});
      if (node.alternate)
        Push(ElideStatement{row.exit_in_alternate ? node.consequent : *node.alternate});
      Push(std::string_view(rewrite == ReadableBranch::kLeaveSwitch ? ") { break; }\n" :
          rewrite == ReadableBranch::kNextIteration ?
          ") { continue; }\n" : ") { return; }\n"));
      Append("if (");
      predicate(!row.exit_in_alternate);
      return;
    }
    if (rewrite == ReadableBranch::kGuardTail || rewrite == ReadableBranch::kGuardReturn ||
        rewrite == ReadableBranch::kEndThen ||
        rewrite == ReadableBranch::kEndElse) {
      const bool lift = rewrite == ReadableBranch::kGuardReturn;
      const bool inverse = rewrite != ReadableBranch::kEndThen;
      const auto next = inverse ? node.consequent : *node.alternate;
      const auto form = Variables().braces.statements[next.value];
      const bool list = form == BraceReason::kStatementList || form == BraceReason::kElseIf ||
          Variables().readable.statements[next.value].branch == ReadableBranch::kFlat;
      Push(Statement{next, at.depth, list ? BlockForm::kList : BlockForm::kBraced});
      if (!list) Push(Indent{at.depth});
      Push(std::string_view("\n"));
      if (rewrite == ReadableBranch::kGuardTail) {
        const auto parent = Variables().readable.continuation[at.id.value];
        const auto start = after_item(parent,at.id);
        Push(std::string_view("}"));
        Push(Indent{at.depth});
        Push(BlockCursor{parent,start,at.depth+1,BlockForm::kSuffix});
        Push(std::string_view(") {\n"));
      } else if (lift) {
        Push(std::string_view(" }"));
        Push(Statement{Variables().readable.continuation[at.id.value], at.depth});
        Push(std::string_view(") { "));
      } else {
        Push(Statement{inverse ? *node.alternate : node.consequent, at.depth});
        Push(std::string_view(") "));
      }
      Append("if (");
      predicate(inverse);
      return;
    }
    if (rewrite == ReadableBranch::kFlipChain || rewrite == ReadableBranch::kRelocatedElseIf) {
      const bool inverse = rewrite == ReadableBranch::kFlipChain || row.exit_in_alternate;
      Append("if (");
      const auto form = rewrite == ReadableBranch::kFlipChain ? BlockForm::kElseIf : BlockForm::kDecisionArm;
      Push(Statement{inverse ? node.consequent : *node.alternate, at.depth, form});
      Push(std::string_view(" else "));
      Push(Statement{inverse ? *node.alternate : node.consequent, at.depth});
      Push(std::string_view(") "));
      predicate(inverse);
      return;
    }
    if (rewrite == ReadableBranch::kMatchTest || rewrite == ReadableBranch::kMatchNext ||
        rewrite == ReadableBranch::kMatchThen) {
      if (row.join_previous) Append(" || (");
      else {
        MatchName();
        Append(row.join_next ? " = !!((" : " = !!(");
      }
      Push(ElideStatement{node.consequent});
      Push(std::string_view(row.join_next ? ")" : row.join_previous ? "));" : ");"));
      predicate(false);
      return;
    }
    const bool terminal = rewrite == ReadableBranch::kTerminalTerm ||
        rewrite == ReadableBranch::kTerminalLeaf;
    if (terminal || rewrite == ReadableBranch::kDisjunct || rewrite == ReadableBranch::kNegatedDisjunct ||
        rewrite == ReadableBranch::kPredicateTerm || rewrite == ReadableBranch::kGuardGroup) {
      const bool group = rewrite == ReadableBranch::kGuardGroup;
      const bool nested = group || rewrite == ReadableBranch::kPredicateTerm ||
          rewrite == ReadableBranch::kTerminalTerm;
      if (terminal) {
        Append(row.join_previous ? " || (" : "if ((");
        if (!row.join_next) {
          Push(std::string_view("}"));
          Push(Indent{at.depth});
          Push(std::string_view("\n"));
          Push(Statement{Variables().readable.continuation[at.id.value], at.depth + 1,
                         BlockForm::kBraced, true});
          Push(Indent{at.depth + 1});
          Push(std::string_view(") {\n"));
        }
      } else if (group) Append(row.join_previous ? "(" : "if (!((");
      else Append(row.join_previous ? " || (" : "(");
      if (node.alternate)
        Push(ElideStatement{row.exit_in_alternate ? node.consequent : *node.alternate});
      const auto arm = row.exit_in_alternate ? *node.alternate : node.consequent;
      if (nested) {
        Push(std::string_view(group ? "))) {" : ")"));
        Push(Statement{arm,at.depth,BlockForm::kElseIf});
        Push(std::string_view(") && ("));
      } else {
        Push(ElideStatement{arm});
        Push(std::string_view(")"));
      }
      predicate(row.exit_in_alternate || rewrite == ReadableBranch::kNegatedDisjunct);
      return;
    }
    if (rewrite == ReadableBranch::kSharedCondition) {
      Append(row.join_previous ? " || (" : "if ((");
      if (row.join_next) {
        Push(ElideStatement{node.consequent});
        Push(std::string_view(")"));
      } else {
        Push(Statement{node.consequent,at.depth});
        Push(std::string_view(")) "));
      }
      predicate(false);
      return;
    }
    if (rewrite == ReadableBranch::kGuardSuffix && (row.join_previous || row.join_next)) {
      Append(row.join_previous ? " && (" : "if ((");
      Push(ElideStatement{node.consequent});
      if (node.alternate) Push(ElideStatement{*node.alternate});
      Push(std::string_view(row.join_next ? ")" : ")) {"));
      predicate(!row.exit_in_alternate);
      return;
    }
    if (rewrite == ReadableBranch::kNegatedChain && !row.join_next) {
      Append("(");
      Push(ElideStatement{node.consequent});
      if (node.alternate) Push(ElideStatement{*node.alternate});
      Push(std::string_view("))) {"));
      predicate(row.exit_in_alternate);
      return;
    }
    if (row.join_previous || row.join_next) {
      if (rewrite == ReadableBranch::kElseSuffix || rewrite == ReadableBranch::kElseLink)
        Push(std::string_view(rewrite == ReadableBranch::kElseLink ? " else " : " else {"));
      Append(row.join_previous ? "(" : rewrite == ReadableBranch::kNegatedChain ? "if (!((" : "if ((");
      if (node.alternate)
        Push(ElideStatement{row.exit_in_alternate ? node.consequent : *node.alternate});
      const auto arm = row.exit_in_alternate ? *node.alternate : node.consequent;
      Push(Statement{arm, at.depth, row.join_next ? BlockForm::kElseIf : BlockForm::kBraced});
      Push(std::string_view(row.join_next ? ") && " : ")) "));
      predicate(row.exit_in_alternate);
      return;
    }
    Append("if (");
    if (rewrite == ReadableBranch::kChoiceTest || rewrite == ReadableBranch::kChoiceInverse) {
      Push(ElideStatement{node.consequent});
      if (node.alternate) Push(ElideStatement{*node.alternate});
      Push(std::string_view(") {"));
      predicate(rewrite == ReadableBranch::kChoiceInverse);
      return;
    }
    if (rewrite == ReadableBranch::kElseSuffix || rewrite == ReadableBranch::kElseLink) {
      Push(std::string_view(rewrite == ReadableBranch::kElseLink ? " else " : " else {"));
      if (node.alternate)
        Push(ElideStatement{row.exit_in_alternate ? node.consequent : *node.alternate});
      Push(Statement{row.exit_in_alternate ? *node.alternate : node.consequent,at.depth});
      Push(std::string_view(") "));
      predicate(row.exit_in_alternate);
      return;
    }
    if (rewrite == ReadableBranch::kGuardSuffix) {
      Push(ElideStatement{node.consequent});
      if (node.alternate) Push(ElideStatement{*node.alternate});
      Push(std::string_view(") {"));
      predicate(!row.exit_in_alternate);
      return;
    }
    if(rewrite==ReadableBranch::kInvert) {
      Push(Statement{*node.alternate,at.depth});Push(std::string_view(") "));
      predicate(true);
      Push(ElideStatement{node.consequent});return;
    }
    if(rewrite==ReadableBranch::kDropElse)Push(ElideStatement{*node.alternate});
    if (node.alternate && rewrite!=ReadableBranch::kDropElse) {
      Push(Statement{*node.alternate, at.depth, Variables().braces.statements[node.alternate->value]==BraceReason::kElseIf ? BlockForm::kElseIf : BlockForm::kBraced}); Push(std::string_view(" else "));
    }
    Push(Statement{node.consequent, at.depth}); Push(std::string_view(") "));
    predicate(false);
  }
  void Run(PrintGuardedCompletion at) {
    Append(";\n");
    Run(Indent{at.depth});
    Append("if ("); GuardedCallActivationName(); Append(") {\n");
    Run(Indent{at.depth + 1}); Append("(");
    Push(std::string_view("}\n")); Push(Indent{at.depth});
    Push(std::string_view(");\n")); Push(NullishEffects{at.completion.skipped, false});
    Push(std::string_view("(")); Push(Indent{at.depth + 1});
    Push(std::string_view("} else {\n")); Push(Indent{at.depth});
    Push(std::string_view(");\n")); Push(NullishEffects{at.completion.taken, false});
  }
  void StatementNode(const SwitchStmt& node, Statement at) {
    if (node.label && !Variables().readable.statements[at.id.value].omit_label) {
      Label(*node.label);
      Append(": ");
    }
    if (node.predicate_cases) {
      Append("switch (true) ");
      Push(Statement{node.body, at.depth, BlockForm::kBraced, false, true});
      return;
    }
    const auto& body =
        std::get<BlockStmt>(Tree().statements[node.body.value].statement);
    std::optional<ExprId> discriminant;
    for (std::uint32_t i = 0; i < body.child_count; ++i) {
      const auto& clause = std::get<SwitchCaseStmt>(
          Tree()
              .statements[Tree().children[body.first_child + i].value]
              .statement);
      if (clause.condition) {
        discriminant = SwitchComparison(Tree(), clause).left;
        break;
      }
    }
    if (!discriminant) throw Error::kUnsupportedContext;
    if(const auto value=Variables().readable.SwitchValue(at.id))discriminant=value;
    Append("switch (");
    Push(Statement{node.body, at.depth});
    Push(std::string_view(") "));
    Push(ExpressionOperand{*discriminant, {ExpressionGrammar::kExpression}});
  }
  bool EmptyCaseEdge(std::optional<ExprId> edge, bool result) {
    if (!edge) return true;
    auto id = *edge;
    for (;;) {
      if ((!Nullish().projections.empty() && Nullish().projections[id.value]) ||
          Initializers().transports[id.value])
        return false;
      const auto replacement = Initializers().replacements[id.value];
      if (!replacement) return BooleanLiteralValue(Tree(), id) == result;
      const auto* sequence =
          std::get_if<SequenceExpr>(&Tree().expressions[id.value].expression);
      // Only follow removals of earlier operands in this owned edge program.
      if (!sequence || sequence->right != replacement) return false;
      id = *replacement;
    }
  }
  void StatementNode(const SwitchCaseStmt& node, Statement at) {
    Push(Statement{node.body, at.depth});
    if (!node.condition) {
      Append("default: ");
      return;
    }
    if (at.predicate_cases) {
      Append("case ");
      Push(std::string_view(": "));
      if (!EmptyCaseEdge(node.matched, true) || !EmptyCaseEdge(node.missed, false)) {
        if (node.missed)
          Push(ExpressionOperand{*node.missed, {ExpressionGrammar::kAssignmentValue}});
        else
          Push(std::string_view("false"));
        Push(std::string_view(" : "));
        if (node.matched)
          Push(ExpressionOperand{*node.matched, {ExpressionGrammar::kAssignmentValue}});
        else
          Push(std::string_view("true"));
        Push(std::string_view(" ? "));
        Push(ExpressionOperand{*node.condition, {ExpressionGrammar::kConditionalTest}});
      } else {
        Push(ExpressionOperand{*node.condition, {ExpressionGrammar::kExpression}});
        for (const auto edge : {node.matched, node.missed})
          if (edge) Push(ProjectedExpression{*edge, written_, written_, GeneratedExtent::kBoundary});
      }
      return;
    }
    const auto& comparison = SwitchComparison(Tree(), node);
    // The comparison is the canonical case predicate. Its cached left read is
    // printed once in the switch header; the strict-equality witness stays
    // owned.
    BeginExpression(*node.condition);
    if (const auto* unary = std::get_if<UnaryExpr>(
            &Tree().expressions[node.condition->value].expression))
      BeginExpression(unary->operand);
    if (Result().expressions[comparison.left.value].begin ==
        Result().expressions[comparison.left.value].end)
      Push(ProjectedExpression{comparison.left, written_, written_,
                               GeneratedExtent::kBoundary});
    Push(std::string_view(": "));
    Push(ExpressionOperand{comparison.right, {ExpressionGrammar::kExpression}});
    Append("case ");
  }
  std::string_view FrameWriteMarker() const {
    const auto* selection = CloseSelection();
    return selection->live && selection->live->captures_at_throw ?
        scope_->close_frames->Pending() : scope_->close_frames->Marker();
  }
  bool MarkedFrameSite(StmtId id, std::span<const StmtId> sites, std::size_t offset) {
    if (sites.empty()) return false;
    const auto found = std::ranges::lower_bound(sites, id);
    if (found == sites.end() || *found != id) return false;
    auto& count = close_emissions_[current_].sites[offset + static_cast<std::size_t>(found - sites.begin())];
    Result().incomplete |= count++ != 0;
    return true;
  }
  void StatementNode(ReturnStmt node, Statement at) {
    if (StaticBody()) return;
    if (Tree().ark_async_generator_return && !Original()) Result().arkts = true;
    if (const auto* selection = CloseSelection()) {
      const auto exit = std::ranges::lower_bound(selection->returns, at.id);
      const bool retained_close = exit != selection->returns.end() && *exit == at.id;
      const auto& markers = Initializers();
      const auto return_offset = selection->live ? selection->live->reads.size() +
          markers.frame_markers.size() + markers.frame_resets_before.size() : 0;
      const bool clear = selection->live && MarkedFrameSite(at.id, markers.frame_resets_return, return_offset);
      const bool transfer = selection->live && MarkedFrameSite(at.id, markers.frame_transfers_return,
          return_offset + markers.frame_resets_return.size() + markers.frame_transfers_before.size());
      if (retained_close || clear || transfer) {
        if ((clear && (retained_close || transfer)) || node.implicit_receiver || node.without_await || ProgramBody())
          throw Error::kUnsupportedContext;
        // Evaluate the original payload exactly once. A throwing key, getter or
        // conversion takes the ordinary catch with the old marker.
        const auto& plan = *scope_->close_frames;
        // The comma expression also keeps an anonymous function/class payload
        // from inheriting the synthetic assignment target's name.
        Append("return ("); Append(plan.Payload()); Append(" = (0, ");
        Push(std::string_view(");")); Push(plan.Payload());
        Push(std::string_view(", ")); Push(FrameMarkerValue{!clear});
        Push(std::string_view(" = ")); Push(retained_close ? plan.Marker() : FrameWriteMarker()); Push(std::string_view("), "));
        if (node.value) Push(ExpressionOperand{*node.value, {ExpressionGrammar::kAssignmentValue}});
        else Push(std::string_view("void 0"));
        if (retained_close) {
          const auto site = selection->reads.size() + (exit - selection->returns.begin());
          Result().incomplete |= close_emissions_[current_].sites[site] != 0;
          close_emissions_[current_].sites[site] = 1;
        }
        return;
      }
    }
    if (node.implicit_receiver) {
      if (Tree().callable != CallableKind::kDerivedConstructor || !node.value || !Original() ||
          Initializers().transports[node.value->value] || Initializers().replacements[node.value->value])
        throw Error::kUnsupportedContext;
      Append("return");
      Result().expressions[node.value->value] = {written_, written_};
      Result().expression_extents[node.value->value] = GeneratedExtent::kBoundary;
      Append(";");
      return;
    }
    if (Tree().callable == CallableKind::kDerivedConstructor && node.value &&
        std::holds_alternative<SuperCallExpr>(Tree().expressions[node.value->value].expression)) {
      const auto tail = TailReturn(Tree());
      if (tail && tail->statement == at.id) {
        // SuperCall binds and returns the same receiver, after initializing
        // the derived fields. Fallthrough preserves that result and leaves
        // super() in the statement position required by the Ark frontend.
        Push(std::string_view(";"));
        Push(ExpressionOperand{*node.value, {ExpressionGrammar::kExpression}});
        return;
      }
    }
    if (!ProgramBody()) if (const auto value = ElidedUndefinedReturn(Tree(), at.id)) {
      Append("return");
      Result().expressions[value->value] = {written_, written_};
      Result().expression_extents[value->value] = GeneratedExtent::kBoundary;
      Append(";");
      return;
    }
    if (node.without_await) throw Error::kUnsupportedContext;
    if (!ProgramBody() || CallableEntryBody()) Append("return");
    else if (script_body_ && !node.value) Append("void 0");
    Push(std::string_view(";"));
    if (node.value) {
      if (ProgramBody() && !CallableEntryBody()) {
        // A discarded entry completion is an expression statement. Parentheses
        // keep object literals and other leading tokens out of statement grammar.
        Append("("); Push(std::string_view(")"));
      } else Append(" ");
      Push(ExpressionOperand{*node.value, {ExpressionGrammar::kExpression}});
    }
  }
  void StatementNode(ThrowStmt node, Statement) {
    Append("throw "); Push(std::string_view(";")); Push(ExpressionOperand{node.value, {ExpressionGrammar::kExpression}});
  }
  void StatementNode(const TryStmt& node, Statement at) {
    Append("try ");
    if (node.finalizer) {
      Push(Statement{*node.finalizer, at.depth}); Push(std::string_view(" finally "));
    }
    if (node.handler) {
      Push(Statement{node.handler->body, at.depth}); Push(std::string_view(") "));
      Push(SymbolName{node.handler->parameter}); Push(std::string_view(" catch ("));
    }
    const auto& plan = Variables().readable;
    if (plan.statements[at.id.value].branch == ReadableBranch::kTrySuccess) {
      // Retain any binding scope so it cannot shadow either operand
      // of the newly enclosed success assignment.
      Append("{\n");
      Push(std::string_view("}"));
      Push(Indent{at.depth});
      PushListItem(plan.continuation[at.id.value],at.depth+1);
      if (plan.statements[node.body.value].branch == ReadableBranch::kFlat) {
        Push(Statement{node.body,at.depth+1,BlockForm::kList});
      } else {
        Push(std::string_view("\n"));
        Push(Statement{node.body,at.depth+1});
        Push(Indent{at.depth+1});
      }
      return;
    }
    Push(Statement{node.body, at.depth});
  }
  void StatementNode(ForInStmt node, Statement at) {
    if (node.label) { Label(*node.label); Append(": "); }
    Append("for (");
    if (node.binding == ForInBinding::kPerIterationLet) Append("let ");
    Name(node.key); Append(" in ");
    Push(Statement{node.body, at.depth}); Push(std::string_view(") "));
    Push(ExpressionOperand{node.object, {ExpressionGrammar::kExpression}});
  }
  void StatementNode(ForOfStmt node, Statement at) {
    if (node.binding != ForOfBinding::kAssignment) throw Error::kUnsupportedContext;
    if (node.lowering == ForOfLowering::kArkInlineClose) {
      // Synchronous for-of is valid JavaScript. A generator resumed with
      // return can observe different close timing from the inline guard.
      // Record that approximation without clearing any other ArkTS needs.
      if (scope_ && scope_->family_destination == FamilySourceDestination::kCommonJs &&
          Tree().identity.contract == SourceContract::kLanguageSourceV10 &&
          Tree().callable == CallableKind::kGenerator && node.mode == analysis::IteratorMode::kSync) {
        Append("/* APPROXIMATE: generator return may close the iterator at a different time. */ ");
        Result().approximate = true;
      } else Result().arkts = true;
    }
    if (node.label && !Variables().readable.statements[at.id.value].omit_label) { Label(*node.label); Append(": "); }
    Append(node.mode == analysis::IteratorMode::kAsync ? "for await (" : "for (");
    // ECMA-262 ForInOfStatement forbids the unparenthesized identifier async
    // as the LHS of synchronous for-of. This is a spelling/grammar boundary.
    const auto target = Initializers().Storage(node.target);
    const bool grouped = Tree().names[Tree().symbols[target.value].name.value] == u"async";
    if (grouped) Append("(");
    Name(node.target);
    if (grouped) Append(")");
    Append(" of ");
    Push(Statement{node.body, at.depth});
    Push(std::string_view(") "));
    Push(ExpressionOperand{node.iterable, {ExpressionGrammar::kAssignmentValue}});
  }
  void StatementNode(LoopStmt node, Statement at) {
    if (const auto& syntax = Loops().conditions[at.id.value]) {
      const auto& transition = Loops().transitions[at.id.value];
      const auto& initializer = Loops().initializers[at.id.value];
      const bool native_for = transition || initializer;
      const auto declarations = Initializers().loop_declarations[at.id.value];
      if (!declarations) {
        if (node.label) { Label(*node.label); Append(": "); }
        Append(native_for ? "for (" : "while (");
      }
      Push(LoopBody{node.body, *syntax, at.depth}); Push(std::string_view(") "));
      // Preserve the update slot: continue must reach every update after
      // any pending finally. Count only roots surviving projection.
      constexpr auto kInlineLoopRoots = 3U;
      const auto& plan = Initializers();
      const bool long_entry = initializer && plan.entry_counts[initializer->end] -
          plan.entry_counts[declarations.value_or(initializer->first)] > kInlineLoopRoots;
      bool long_update = false;
      if (transition) {
        const auto base = std::get<BlockStmt>(Tree().statements[transition->block.value].statement).first_child;
        long_update = plan.child_counts[base + transition->end] -
            plan.child_counts[base + transition->first] > kInlineLoopRoots;
      }
      const bool multiline = long_entry || long_update;
      const auto separator = [&] {
        if (multiline) Push(Indent{depth_});
        Push(std::string_view(multiline ? ";\n" : "; "));
      };
      if (multiline) {
        Push(Indent{depth_});
        Push(std::string_view("\n"));
        ++depth_;
      }
      if (native_for) {
        if (transition) {
          Push(LoopTransitionEnd{transition->block, transition->end});
          Push(LoopHeaderCursor{transition->block, transition->first, transition->end, {}, true, true, long_update});
        }
        separator();
      }
      Push(LoopHeaderCursor{syntax->header, 0, syntax->header_count, syntax->body, false, true});
      if (native_for) {
        separator();
        if (initializer) {
          if (declarations) {
            Push(LoopDeclarationCursor{*declarations, initializer->end, false, long_entry}); Push(std::string_view("let "));
            if (multiline) { Push(Indent{depth_}); Push(std::string_view("\n")); }
            Push(LoopKeyword{node.label});
            if (Initializers().entry_counts[initializer->first] != Initializers().entry_counts[*declarations]) {
              // Prefix effects execute once, before the new lexical loop scope.
              // Keeping them outside the RHS also preserves NamedEvaluation.
              Push(LoopInitializerCursor{initializer->first, *declarations, false, at.depth});
            }
          } else Push(LoopInitializerCursor{initializer->first, initializer->end, false, {}, long_entry});
        }
      }
      if (multiline && !declarations) { Push(Indent{depth_}); Push(std::string_view("\n")); }
    } else {
      if (node.label) { Label(*node.label); Append(": "); }
      Append("while (true) "); Push(Statement{node.body, at.depth});
    }
  }
  const LoopSyntax& Loops() const { return Variables().loops; }
  void Run(ElideStatement at) {
    // The prepared plan owns omission. Traverse all owned source origins once
    // at the current boundary; emission performs no new semantic decisions.
    if (!ParameterSpelling().retained.empty() && ParameterSpelling().retained[at.id.value])
      at.retained = ParameterSpelling().retained[at.id.value];
    OmitBindingStatement(at.id, at.retained);
    const auto& node = Tree().statements[at.id.value].statement;
    if (const auto* block = std::get_if<BlockStmt>(&node))
      for (std::uint32_t i = 0; i <= block->child_count; ++i) { Boundary({at.id, i}); }
    // A discarded pattern default can move a call out of a conditional
    // statement. Its original expression is owned by the nested arm.
    const auto nested = std::holds_alternative<IfStmt>(node) || std::holds_alternative<BlockStmt>(node);
    StatementChildren(Tree(), at.id, [&](StmtId child) {
      Push(ElideStatement{child, nested ? at.retained : std::nullopt});
    });
  }
  void Run(LoopHeader at) {
    if (at.retained == at.id) { Append("true"); return; }
    Result().statements[at.id.value].begin = written_; Push(EndStatement{at.id});
    const auto& node = Tree().statements[at.id.value].statement;
    if(!Nullish().statement_projections.empty() && Nullish().statement_projections[at.id.value]) {
      // Loop headers consume the same committed statement projection as the
      // body printer. Replaying the old guards would evaluate an activated
      // continuation prefix twice. A normal projection's completion is true.
      if(Nullish().statement_forms[at.id.value]!=NullishStatementForm::kExpression)throw Error::kUnsupportedContext;
      if(at.top){if(!at.discarded)Push(std::string_view(", true"));}
      else {Append("(");Push(std::string_view(at.discarded ? ")" : ", true)"));}
      PrintNullishStatementValue(at.id);return;
    }
    if(const auto value=Initializers().statement_values[at.id.value]) {
      StatementChildren(Tree(),at.id,[&](StmtId child){Push(ElideStatement{child});});
      ProjectDeclarationOrigins(at.id,value);
      if(at.top) {
        if(!at.discarded) Push(std::string_view(", true"));
        Push(ExpressionOperand{*value,{ExpressionGrammar::kAssignmentValue}, {},ExpressionObservation::kDiscarded});return;
      }
      Append("(");Push(std::string_view(at.discarded?")":", true)"));
      Push(ExpressionOperand{*value,{}, {},ExpressionObservation::kDiscarded});return;
    }
    if(const auto& completion=Initializers().declaration_completions[at.id.value]) {
      PrintCompletion(*completion,at.id,false,true);return;
    }
    if(const auto& value=Initializers().declaration_values[at.id.value]) {
      ProjectDeclarationOrigins(at.id,value->value);
      if(at.top) { if(!at.discarded) Push(std::string_view(", true")); }
      else { Append("(");Push(std::string_view(at.discarded ? ")" : ", true)")); }
      if(value->target) {
        Name(*value->target);Append(" = ");
        Push(ExpressionOperand{value->value,{ExpressionGrammar::kAssignmentValue},
            Tree().symbols[Initializers().Storage(*value->target).value].name});
      }else Push(ExpressionOperand{value->value,{ExpressionGrammar::kAssignmentValue}, {},ExpressionObservation::kDiscarded});
      return;
    }
    if (const auto* effect = std::get_if<ExpressionStmt>(&node)) {
      if (at.top || at.in == InOperatorGrammar::kDisallowed) {
        if (!at.discarded) Push(std::string_view(", true"));
      }
      else { Append("("); Push(std::string_view(at.discarded ? ")" : ", true)")); }
      Push(ExpressionOperand{effect->expression, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft, at.in},
          {}, ExpressionObservation::kDiscarded, false, at.in == InOperatorGrammar::kDisallowed});
    } else if (std::holds_alternative<BreakStmt>(node) || std::holds_alternative<ContinueStmt>(node)) Append("false");
    else if (const auto* block = std::get_if<BlockStmt>(&node)) {
      if (!at.top) { Append("("); Push(std::string_view(")")); }
      auto count = block->child_count;
      if (Loops().Header(at.id).local_gate) {
        Push(BlockBoundary{at.id,count});
        Push(ElideStatement{Tree().children[block->first_child + --count]});
      }
      Push(LoopHeaderCursor{at.id, 0, count, at.retained, at.discarded, at.top});
    } else {
      const auto& branch = std::get<IfStmt>(node);
      const auto literal = [&](std::optional<StmtId> arm) -> std::optional<bool> {
        if (!arm || arm == at.retained) return true;
        return Loops().Header(*arm).Literal();
      };
      const auto yes = literal(branch.consequent), no = literal(branch.alternate);
      if (yes && no) {
        if (branch.consequent != at.retained) Push(ElideStatement{branch.consequent});
        if (branch.alternate && branch.alternate != at.retained) Push(ElideStatement{*branch.alternate});
        if (*yes != *no) {
          if (!at.top) { Append("("); Push(std::string_view(")")); }
          const bool invert = *yes == Loops().Header(at.id).invert_completion;
          Push(BooleanOperand{{branch.condition, {ExpressionGrammar::kExpression}, {}, ExpressionObservation::kTruthiness}, invert});
        }
        else {
          Append("("); Push(std::string_view(*yes ? ", true)" : ", false)"));
          Push(ExpressionOperand{branch.condition, {ExpressionGrammar::kAssignmentValue}, {}, ExpressionObservation::kDiscarded});
        }
      } else {
        Append("("); Push(std::string_view(")"));
        if (branch.alternate) Push(LoopHeader{*branch.alternate, at.retained});
        else Push(std::string_view("true"));
        Push(std::string_view(" : ")); Push(LoopHeader{branch.consequent, at.retained});
        Push(std::string_view(") ? ")); Append("(");
        Push(ExpressionOperand{branch.condition, {ExpressionGrammar::kExpression}, {}, ExpressionObservation::kTruthiness});
      }
    }
  }
  void Run(LoopHeaderCursor at) {
    Boundary({at.block, at.index});
    const auto& block = std::get<BlockStmt>(Tree().statements[at.block.value].statement);
    const auto& counts = Initializers().child_counts;
    if (at.index == at.count) {
      if (counts[block.first_child] == counts[block.first_child + at.count]) Append("true");
      return;
    }
    const auto child = Tree().children[block.first_child + at.index];
    if (Initializers().omitted[child.value]) {
      Push(LoopHeaderCursor{at.block, at.index + 1, at.count, at.retained, at.discarded, at.top, at.multiline});
      Push(ElideStatement{child});return;
    }
    const bool exits = Loops().Header(child).exits;
    const bool follows = counts[block.first_child + at.index + 1] != counts[block.first_child + at.count];
    if (follows) {
      if (exits) Push(std::string_view(")"));
      Push(LoopHeaderCursor{at.block, at.index + 1, at.count, at.retained, at.discarded, at.top, at.multiline});
      if (at.multiline && !exits) Push(Indent{depth_});
      Push(std::string_view(exits ? " && (" : at.multiline ? ",\n" : ", "));
    } else {
      // Walk remaining elided roots as well: they emit no separator, but their
      // source identities still need omission events at the predicate boundary.
      Push(LoopHeaderCursor{at.block, at.index + 1, at.count, at.retained, at.discarded, at.top, at.multiline});
    }
    if (const auto* effect = std::get_if<ExpressionStmt>(&Tree().statements[child.value].statement); effect && follows) {
      Result().statements[child.value].begin = written_; Push(EndStatement{child});
      Push(ExpressionOperand{effect->expression, {ExpressionGrammar::kAssignmentValue}, {}, ExpressionObservation::kDiscarded});
    } else Push(LoopHeader{child, at.retained, at.discarded && !follows, at.top && !follows});
  }
  void Run(LoopTransitionEnd at) {
    const auto& block = std::get<BlockStmt>(Tree().statements[at.block.value].statement);
    for (auto i = at.first; i <= block.child_count; ++i) {
      Boundary({at.block, i});
      if (i < block.child_count) Push(ElideStatement{Tree().children[block.first_child + i]});
    }
  }
  void Run(BlockBoundary at) { Boundary(at); }
  void OmitBindingStatement(StmtId id, std::optional<ExprId> retained = {}) {
    if (!retained) retained = Initializers().forwarded_values[id.value];
    Result().statements[id.value] = {written_,written_};
    Result().statement_extents[id.value] = GeneratedExtent::kBoundary;
    VisitStatementExpressions(Tree().statements[id.value].statement,[&](ExprId expression) {
      // Mark every omitted owned occurrence, excluding exactly the moved
      // RHS. Skipping the whole original tree would lose wrapper origins;
      // projecting the RHS would overwrite its retained destination span.
      if (retained == expression) return;
      Result().expressions[expression.value] = {written_,written_};
      Result().expression_extents[expression.value] = GeneratedExtent::kBoundary;
      Push(ProjectedExpression{expression,written_,written_,GeneratedExtent::kBoundary,retained});
    });
  }
  void Run(LoopInitializerCursor at) {
    if (at.index == at.end) return;
    const auto& root = Loops().initializer_roots[at.index];
    Boundary(root.boundary);
    const BlockBoundary after{root.boundary.block, root.boundary.index + 1};
    const bool omitted = Initializers().omitted[root.statement.value];
    Push(LoopInitializerCursor{at.index + 1, at.end, at.emitted || !omitted, at.prefix_depth, at.multiline});
    if (at.prefix_depth && !omitted) {
      Push(Indent{*at.prefix_depth});
      Push(std::string_view("\n"));
      Push(after);
      Push(Statement{root.statement, *at.prefix_depth, BlockForm::kBraced, true});
      return;
    }
    Push(after);
    if (omitted) { Push(ElideStatement{root.statement});return; }
    if (at.emitted) {
      Append(at.multiline ? ",\n" : ", ");
      if (at.multiline) Run(Indent{depth_});
    }
    Push(LoopHeader{root.statement, {}, true, false, InOperatorGrammar::kDisallowed});
  }
  void Run(LoopKeyword at) {
    if (at.label) { Label(*at.label); Append(": "); }
    Append("for (");
  }
  void Run(LoopDeclarationCursor at) {
    if (at.index == at.end) return;
    const auto& root = Loops().initializer_roots[at.index]; Boundary(root.boundary);
    const BlockBoundary after{root.boundary.block, root.boundary.index + 1};
    const bool omitted = Initializers().omitted[root.statement.value];
    Push(LoopDeclarationCursor{at.index + 1,at.end,at.emitted || !omitted, at.multiline});Push(after);
    if (omitted) { Push(ElideStatement{root.statement});return; }
    if (at.emitted) {
      Append(at.multiline ? ",\n" : ", ");
      if (at.multiline) Run(Indent{depth_});
    }
    Result().statements[root.statement.value].begin = written_;
    const auto& binding = *Initializers().statements[root.statement.value];
    if(const auto& completion=Initializers().declaration_completions[root.statement.value]) {
      Push(EndStatement{root.statement});PrintCompletion(*completion,root.statement,true);return;
    }
    const auto& assignment = std::get<AssignmentExpr>(Tree().expressions[binding.assignment.value].expression);
    Push(EndStatement{root.statement});
    BeginDeclarationExpression(std::get<ExpressionStmt>(Tree().statements[root.statement.value].statement).expression,
        binding.assignment);
    Name(binding.symbol); Append(" = ");
    // A regular for declaration uses AssignmentExpression[~In]. Its eager
    // operands keep that grammar until a delimiter or group resets it.
    Push(ExpressionOperand{assignment.value, {ExpressionGrammar::kAssignmentValue, OperandSide::kLeft,
        InOperatorGrammar::kDisallowed}, Tree().symbols[Initializers().Storage(binding.symbol).value].name});
  }
  void Run(LoopBody at) {
    // The projected prefix and tail share a body. Keep statement extents
    // and both boundary anchors for each transparent source wrapper.
    while (at.block != at.syntax.header) {
      const auto& wrapper = std::get<BlockStmt>(Tree().statements[at.block.value].statement);
      if (wrapper.child_count != 1 || wrapper.label) throw Error::kUnsupportedContext;
      Result().statements[at.block.value].begin = written_;
      Boundary({at.block, 0});
      Push(EndStatement{at.block});
      Push(BlockBoundary{at.block, 1});
      at.block = Tree().children[wrapper.first_child];
    }
    Result().statements[at.block.value].begin = written_; Push(EndStatement{at.block});
    Append("{\n"); Push(BlockCursor{at.block, at.syntax.header_count, at.depth});
    if (at.syntax.body) PushListItem(*at.syntax.body, at.depth + 1);
  }
  void Label(LabelId label) {
    const auto target = Tree().labels[label.value];
    Append(std::holds_alternative<BlockStmt>(Tree().statements[target.value].statement) ? "exit" : "loop");
    Numeric(label.value);
  }
  void Transfer(std::string_view token, std::optional<LabelId> label) {
    Append(token);
    if (label) { Append(" "); Label(*label); }
    Append(";");
  }
  void StatementNode(BreakStmt node, Statement at) {
    const auto& row = Variables().readable.statements[at.id.value];
    if (row.branch == ReadableBranch::kSelectLiteral) {
      const auto& store = SelectionStore(Variables().readable.continuation[at.id.value]);
      MatchName(); Append(" = ");
      Push(std::string_view("break;"));
      Push(Indent{at.depth});
      Push(std::string_view(";\n"));
      Push(ExpressionOperand{store.value, {ExpressionGrammar::kAssignmentValue}});
    } else if (row.branch == ReadableBranch::kTerminalAtExit) {
      Push(Statement{Variables().readable.continuation[at.id.value], at.depth, BlockForm::kBraced, true});
    } else if (row.branch == ReadableBranch::kForwardExit) {
      const auto target = Variables().readable.continuation[at.id.value];
      Transfer("break", std::get<BlockStmt>(Tree().statements[target.value].statement).label);
    } else if (row.branch == ReadableBranch::kSkipJoin) {
      MatchName(); Append(" = true;");
    } else if (row.branch == ReadableBranch::kMatchBreak) {
      MatchName(); Append(" = true;\n");
      Run(Indent{at.depth}); Append("break;");
    } else if (row.branch == ReadableBranch::kReturnLocal || row.branch == ReadableBranch::kThrowLocal) {
      CopiedCompletion(Variables().readable.continuation[at.id.value]);
    } else if (row.branch == ReadableBranch::kActionContinue) {
      ActionContinue(at.id,at.depth);
    } else if (row.branch == ReadableBranch::kContinue) Append("continue;");
    else if (row.branch == ReadableBranch::kReturn) Append("return;");
    else if (row.branch == ReadableBranch::kReturnTrue) Append("return true;");
    else if (row.branch == ReadableBranch::kReturnFalse) Append("return false;");
    else if (row.branch == ReadableBranch::kReturnNull) Append("return null;");
    else Transfer("break", row.plain_break || row.branch == ReadableBranch::kLoopExit ||
        row.branch == ReadableBranch::kSwitchExit || row.branch == ReadableBranch::kBreakAtJoin
        ? std::nullopt : node.label);
  }
  void StatementNode(ContinueStmt node, Statement at) {
    if (Variables().readable.statements[at.id.value].plain_break) Transfer("break", std::nullopt);
    else Transfer("continue", node.label);
  }
  void StatementNode(DebuggerStmt, Statement) { Append("debugger;"); }
  void StatementNode(UnrecoveredStmt node, Statement) {
    const auto& issue = Tree().recovery_issues[node.issue.value];
    Append("/* UNRECOVERED: ");
    switch (issue.reason) {
      case RecoveryReason::kUnsupportedOperation: Append("unsupported operation"); break;
      case RecoveryReason::kUnsupportedControl: Append("unsupported control flow"); break;
      case RecoveryReason::kUnavailableValue: Append("unavailable value"); break;
      case RecoveryReason::kUnresolvedBinding: Append("unresolved binding"); break;
      case RecoveryReason::kIncompleteChild: Append("incomplete child function"); break;
    }
    if (issue.begin) {
      Append("; PC "); Numeric(issue.begin->value);
      if (issue.end) { Append(".."); Numeric(issue.end->value); }
    }
    Append(" */");
    if (node.exit_placeholder)
      Push(ProjectedExpression{*node.exit_placeholder, written_, written_, GeneratedExtent::kBoundary});
  }
  void WriteEnum(const EnumDeclaration& inferred, std::size_t depth) {
    if (inferred.computed) {
      // Reuse the already emitted token stream. No second expression walk
      // or execution. A missing span or multiline token cannot be copied
      // verbatim into a line comment.
      for (const auto& entry : inferred.entries) {
        const auto* computed = std::get_if<EnumDeclaration::Computed>(&entry.value);
        if (!computed) continue;
        const auto& text = computed->spelling;
        if (text.empty() || text.find_first_of("\r\n") != std::string::npos ||
            text.find("\xe2\x80\xa8") != std::string::npos || text.find("\xe2\x80\xa9") != std::string::npos) return;
      }
      Append("\n"); Run(Indent{depth});
    }
    Append("// Inferred TypeScript enum\n");
    Run(Indent{depth}); Append("// enum "); Identifier(inferred.name); Append(" {\n");
    for (const auto& entry : inferred.entries) {
      Run(Indent{depth}); Append("//   "); Identifier(entry.name); Append(" = ");
      if (const auto* number = std::get_if<double>(&entry.value)) Numeric(*number);
      else if (const auto* text = std::get_if<std::u16string_view>(&entry.value)) Quoted(*text);
      else Append(std::get<EnumDeclaration::Computed>(entry.value).spelling);
      Append(",\n");
    }
    Run(Indent{depth}); Append("// }");
    Append("\n"); Run(Indent{depth});
  }
  void Run(Statement at) {
    if (!enums_.empty() && ProgramBody()) {
      const auto found = enums_.find(at.id);
      if (found != enums_.end() && !found->second.computed) WriteEnum(found->second, at.depth);
    }
    depth_ = at.depth;
    if (const auto* selection=CloseSelection(); selection && selection->live) {
      const auto& plan = Initializers();
      const auto& markers = plan.frame_markers;
      const auto before_offset = selection->live->reads.size() + markers.size();
      const bool reset = MarkedFrameSite(at.id, plan.frame_resets_before, before_offset);
      const bool transfer = MarkedFrameSite(at.id, plan.frame_transfers_before,
          before_offset + plan.frame_resets_before.size() + plan.frame_resets_return.size());
      const bool reset_after = MarkedFrameSite(at.id, plan.frame_resets_after,
          before_offset + plan.frame_resets_before.size() + plan.frame_resets_return.size() +
          plan.frame_transfers_before.size() + plan.frame_transfers_return.size());
      if (reset || transfer || reset_after) {
        if (!at.list_item) {
          Append("{\n"); Run(Indent{at.depth + 1});
          Push(std::string_view("}")); Push(Indent{at.depth}); Push(std::string_view("\n"));
          ++at.depth; depth_ = at.depth; at.list_item = true;
        }
        if (reset_after) {
          Push(std::string_view(" = false;")); Push(FrameWriteMarker());
          Push(Indent{at.depth}); Push(std::string_view("\n"));
        }
        if (reset || transfer) {
          Append(FrameWriteMarker()); Append(" = "); Run(FrameMarkerValue{transfer}); Append(";\n");
          Run(Indent{at.depth});
        }
      }
      const auto it=std::ranges::lower_bound(markers,at.id);
      if (it!=markers.end() && *it==at.id) {
        // A statement list accepts the writes without adding a new lexical
        // block around the declaration. A projected boundary must be emitted
        // exactly once; an elided or grammar-only occurrence cannot authorize it.
        if (!at.list_item) { Result().incomplete=true; }
        else {
          const auto index=selection->live->reads.size()+static_cast<std::size_t>(it-markers.begin());
          Result().incomplete |= close_emissions_[current_].sites[index]++ != 0;
          Append(FrameWriteMarker()); Append(" = "); Run(FrameMarkerValue{true}); Append(";\n"); Run(Indent{at.depth});
          Push(std::string_view(" = false;")); Push(FrameWriteMarker());
          Push(Indent{at.depth}); Push(std::string_view("\n"));
        }
      }
    }
    Result().statements[at.id.value].begin = written_;
    Push(EndStatement{at.id});
    if (family_ && family_->members[current_].dynamic) {
      const auto& leaf = *family_->members[current_].dynamic;
      if (at.id != Tree().body || !leaf.Covers(Tree())) throw Error::kUnsupportedContext;
      std::vector<std::string> symbols;
      for (const auto& symbol : Tree().symbols) {
        auto name = Names().BindingName(Tree().names[symbol.name.value]);
        if (!ClassBindingIdentifier(name)) throw Error::kUnsupportedContext;
        auto& text = symbols.emplace_back();
        WriteIdentifier(name, [&](std::string_view bytes) { text.append(bytes); });
      }
      std::string constructor;
      if (Tree().callable == CallableKind::kDerivedConstructor) {
        const auto found = Names().constructor_names.find(&Tree());
        if (!ClassRoot() || found == Names().constructor_names.end() ||
            !ClassBindingIdentifier(found->second)) throw Error::kUnsupportedContext;
        WriteIdentifier(found->second, [&](std::string_view bytes) { constructor.append(bytes); });
      }
      const auto rendered = leaf.Render(Tree(), symbols, constructor);
      if (!rendered) throw Error::kUnsupportedContext;
      Result().approximate = true;
      Result().javascript_only = true;
      Append(*rendered);
      return;
    }
    const auto& receivers = Variables().readable.receivers;
    if (!StaticBody() && !ProgramBody() && !receivers.empty()) {
      const auto it = std::ranges::lower_bound(receivers, at.id, {}, &ReceiverInitializer::statement);
      if (it != receivers.end() && it->statement == at.id) {
        if (!at.list_item) throw Error::kUnsupportedContext;
        Push(PrintReceiverContinuation{at, it->assignment, it->binding});
        Push(Indent{at.depth});
        Push(std::string_view(";\n"));
        BeginExpression(it->assignment);
        Append("const "); Name(it->binding); Append(" = ");
        const auto& store = std::get<AssignmentExpr>(Tree().expressions[it->assignment.value].expression);
        Push(ExpressionOperand{store.value, {ExpressionGrammar::kAssignmentValue},
                               Tree().symbols[it->binding.value].name});
        return;
      }
    }
    const auto& prefixes = Initializers().derived_super_prefixes;
    const auto prefix = std::ranges::lower_bound(prefixes, at.id, {}, &DerivedSuperPrefix::statement);
    if (at.list_item && prefix != prefixes.end() && prefix->statement == at.id) {
      Push(PrintReceiverContinuation{at, prefix->call});
      Push(Indent{at.depth});
      Push(std::string_view(";\n"));
      Push(ExpressionOperand{prefix->call, {ExpressionGrammar::kExpression}});
      return;
    }
    PrintStatementBody(at);
  }
  void Run(PrintReceiverContinuation at) {
    Push(EndReceiverContinuation{printed_receiver_});
    printed_receiver_ = PrintedReceiver{current_, at.expression, at.binding};
    PrintStatementBody(at.statement);
  }
  void Run(EndReceiverContinuation at) {
    if (!printed_receiver_ || !printed_receiver_->used) throw Error::kUnsupportedContext;
    printed_receiver_ = at.previous;
  }
  void PrintStatementBody(Statement at) {
    if(const auto value=Initializers().statement_values[at.id.value]) {
      StatementChildren(Tree(),at.id,[&](StmtId child){Push(ElideStatement{child});});
      ProjectDeclarationOrigins(at.id,value);Push(std::string_view(";"));
      Push(ExpressionOperand{*value,{}, {},ExpressionObservation::kDiscarded});
    }else if(const auto& completion=Initializers().declaration_completions[at.id.value])PrintCompletion(*completion,at.id);
    else if(const auto& value=Initializers().declaration_values[at.id.value])PrintDeclarationValue(*value,at.id);
    else if (!Variables().object_rests.empty() && Variables().object_rests[at.id.value])
      PrintObjectRest(at.id, Original()->object_rests[*Variables().object_rests[at.id.value]]);
    else std::visit([&](const auto& node) { StatementNode(node, at); }, Tree().statements[at.id.value].statement);
  }
  void CopiedCompletion(StmtId source) {
    if (const auto* raised = std::get_if<ThrowStmt>(&Tree().statements[source.value].statement)) {
      Append("throw ");
      ReadName(std::get<SymbolExpr>(Tree().expressions[raised->value.value].expression).symbol);
      Append(";");
      return;
    }
    const auto& ret = std::get<ReturnStmt>(Tree().statements[source.value].statement);
    Append("return");
    if (ret.value && !ElidedUndefinedReturn(Tree(), source)) {
      Append(" ");
      const auto& expr = Tree().expressions[ret.value->value].expression;
      if (const auto* read = std::get_if<SymbolExpr>(&expr)) ReadName(read->symbol);
      else {
        const auto& literal = std::get<TreeLiteral>(expr);
        if (const auto* boolean = std::get_if<BooleanLiteral>(&literal)) Literal(*boolean);
        else Literal(std::get<NullLiteral>(literal));
      }
    }
    Append(";");
  }
  void ActionContinue(StmtId owner, std::size_t depth) {
    Push(std::string_view("continue;"));
    Push(Indent{depth});
    Push(std::string_view("\n"));
    Push(Statement{Variables().readable.continuation[owner.value], depth, BlockForm::kBraced, true});
  }
  void Run(EndMovedSuffix end) {
    const auto& plan = Variables().readable;
    const auto completion = plan.statements[end.parent.value].branch;
    if (completion == ReadableBranch::kDetachedActionContinue) {
      ActionContinue(end.parent,end.depth);
      return;
    }
    if (completion == ReadableBranch::kDetachedContinue) { Append("continue;"); return; }
    if (completion == ReadableBranch::kDetachedBreak) { Append("break;"); return; }
    if (completion == ReadableBranch::kDetachedReturn || completion == ReadableBranch::kDetachedThrow) {
      CopiedCompletion(plan.continuation[end.parent.value]);
      return;
    }
    const auto target = completion == ReadableBranch::kDetachedForward
        ? plan.continuation[end.parent.value] : end.parent;
    Transfer("break",std::get<BlockStmt>(Tree().statements[target.value].statement).label);
  }
  void Run(EndStatement end) {
    Result().statements[end.id.value].end = written_;
    if (!enums_.empty() && ProgramBody()) {
      const auto found = enums_.find(end.id);
      if (found != enums_.end() && found->second.computed) WriteEnum(found->second, depth_);
    }
  }
  std::optional<abc::CodeOffset> WorkingPc(TreeOriginId id) const {
    const auto& origin = Tree().origins[id.value];
    if (const auto* site = std::get_if<OriginalSite>(&origin)) return site->pc;
    if (const auto* site = std::get_if<ElidedOrigin>(&origin)) return site->pc;
    return {};
  }
  void PlanInstanceBoundary() {
    if (!ClassRoot() || !class_root_->InstanceInitializer() || !retain_family_positions_ ||
        Tree().callable != CallableKind::kBaseConstructor || Tree().ImplicitConstructor())
      throw Error::kUnsupportedContext;
    const auto call = *Tree().delayed_instance_call;
    for (const auto& anchor : Tree().anchors) {
      if (WorkingPc(anchor.origin) != call) continue;
      const auto* position = std::get_if<BlockBoundary>(&anchor.position);
      if (!position || position->block != Tree().body) throw Error::kUnsupportedContext;
      instance_boundary_ = position->index;
      return;
    }
    // A pure nop may have been removed before the anchor census.
    const auto& body = std::get<BlockStmt>(Tree().statements[Tree().body.value].statement);
    for (std::uint32_t i = 0; i < body.child_count; ++i) {
      const auto id = Tree().children[body.first_child + i];
      if (WorkingPc(Tree().statements[id.value].origin) > call) {
        instance_boundary_ = i;
        return;
      }
    }
    throw Error::kUnsupportedContext;
  }
  void VerifyInstanceBoundary() {
    // Binding recovery may inline a prefix into a later expression.
    // Reject such a projection even if the raw block cut was legal.
    if (!instance_invocation_) throw Error::kUnsupportedContext;
    const auto call = *Tree().delayed_instance_call;
    for (std::size_t i = 0; i < Tree().expressions.size(); ++i) {
      const auto span = Result().expressions[i];
      if (span.begin == span.end) continue;
      const auto pc = WorkingPc(Tree().expressions[i].origin);
      if (!pc) continue;
      if ((*pc < call && span.end > instance_invocation_->begin) ||
          (*pc > call && span.begin < instance_invocation_->end))
        throw Error::kUnsupportedContext;
    }
  }
  void Run(BlockCursor at) {
    const auto private_scope = ScriptPrivateBlock(at);
    if (!generator_method_body_ && generator_invocation_cut_ && ClassRoot() && at.id == Tree().body &&
        at.index == generator_invocation_cut_) return;
    const auto& block = std::get<BlockStmt>(Tree().statements[at.id.value].statement);
    const auto& formals = Variables().generator_formal_properties;
    if (at.id == Tree().body && !formals.empty() && at.index < Variables().generator_prefix) {
      const auto statement = Tree().children[block.first_child + at.index];
      const auto field = std::ranges::lower_bound(formals, at.index, [&](auto a, auto b) {
        return a < b;
      }, &GeneratorFormalProperty::root_index);
      if (Initializers().omitted[statement.value] || (field != formals.end() && field->root_index == at.index)) {
        Push(BlockCursor{at.id, at.index + 1, at.depth, at.form, at.predicate_cases});
        return;
      }
    }
    if (instance_boundary_ == at.index && ClassRoot() && at.id == Tree().body) {
      if (instance_invocation_ || at.form != BlockForm::kBraced) throw Error::kUnsupportedContext;
      const auto begin = written_;
      Run(Indent{at.depth + 1}); Append("this.#initializeFields();\n");
      instance_invocation_ = GeneratedRange{begin, written_};
    }
    const auto tail = Loops().tail_starts[at.id.value];
    const auto end = Variables().readable.statements[at.id.value].Detached() &&
        at.form != BlockForm::kSuffix && at.form != BlockForm::kDecisionSuffix
        ? 1U : tail.value_or(block.child_count);
    const bool elements = StaticBody() && !static_sequences_.empty() && static_sequences_[at.id.value];
    const bool root = elements || (ProgramBody() && at.id == Tree().body) || at.form!=BlockForm::kBraced;
    if (at.index) {
      const auto previous = Tree().children[block.first_child + at.index - 1];
      const auto& prior = Variables().readable.statements[previous.value];
      const auto style = prior.branch;
      // The flat search list owns the miss arm. Its enclosing cursor
      // switches to the hit arm after all omitted transfer spans close.
      if (style == ReadableBranch::kSearchMiss) {
        Run(Indent{at.depth-1}); Append("if (!"); MatchName(); Append(") {\n");
      } else if (style == ReadableBranch::kSearchElse) {
        Run(Indent{at.depth}); Append("} else {\n");
      }
      if (style == ReadableBranch::kPropagateMatch || style == ReadableBranch::kPropagateSelection) {
        const auto level = !root || private_scope ? at.depth + 1 : at.depth;
        Run(Indent{level}); Append("if ("); MatchName();
        if (style == ReadableBranch::kPropagateSelection) Append(" !== void 0");
        Append(") {\n");
        Run(Indent{level+1}); Append("break;\n");
        Run(Indent{level}); Append("}\n");
      }
      if (style == ReadableBranch::kMatchNext && !prior.join_next) {
        Run(Indent{at.depth}); Append("}\n");
      }
      if (style == ReadableBranch::kMatchBody || style == ReadableBranch::kMatchTest ||
          (style == ReadableBranch::kMatchNext && !prior.join_next) || style == ReadableBranch::kMatchLoop) {
        Run(Indent{at.depth});
        Append(style == ReadableBranch::kMatchBody ? "if (" : "if (!");
        MatchName(); Append(") {\n");
      }
    }
    const auto moved = [&](std::uint32_t index) {
      return Loops().initializer_owners[Tree().children[block.first_child + index].value].has_value();
    };
    const bool relocated = at.index < end && moved(at.index);
    if ((!tail || at.index < end) && !relocated && !(at.index && moved(at.index - 1))) Boundary({at.id, at.index});
    if (at.index == end && !elements && at.id != Tree().body && at.form == BlockForm::kBraced &&
        PreserveNativeSlots() && !Tree().native_capture_slots[at.id.value].empty()) {
      --at.depth;
      Run(Indent{at.depth + 2}); Append("break;\n");
      Run(Indent{at.depth + 1}); Append("}\n");
    }
    if (at.index == end) {
      if (at.id == Tree().body && Tree().concurrent && !root) WriteConcurrentRequestWitnesses(at.depth + 1);
      if (!root) { Run(Indent{at.depth}); Append("}"); }
      return;
    }
    const auto item = Tree().children[block.first_child + at.index];
    const auto item_style = Variables().readable.statements[item.value].branch;
    const bool guard = (item_style == ReadableBranch::kGuardSuffix &&
        !Variables().readable.statements[item.value].join_next) ||
        item_style == ReadableBranch::kMatchTest || item_style == ReadableBranch::kMatchBody ||
        item_style == ReadableBranch::kMatchLoop || item_style == ReadableBranch::kSearchElse ||
        item_style == ReadableBranch::kSearchMiss || item_style == ReadableBranch::kElseSuffix ||
        ((item_style == ReadableBranch::kNegatedChain || item_style == ReadableBranch::kGuardGroup) &&
         !Variables().readable.statements[item.value].join_previous) ||
        item_style == ReadableBranch::kChoiceGate || item_style == ReadableBranch::kChoiceElse;
    const bool inline_guard = guard && at.form == BlockForm::kElseIf;
    if (guard && !inline_guard && item_style != ReadableBranch::kSearchMiss) {
      // A flat list has no enclosing brace. Its suffix already ends in a
      // newline, and the next sibling needs one after the guard as well.
      if (at.form == BlockForm::kList) {
        Push(std::string_view("}\n"));
        Push(Indent{at.depth});
      } else {
        Push(std::string_view("}"));
        Push(Indent{at.depth});
        Push(std::string_view("\n"));
      }
    }
    if (inline_guard) {
      Push(BlockCursor{at.id, at.index + 1, at.depth, BlockForm::kBraced, at.predicate_cases});
      Push(std::string_view("\n"));
    } else Push(BlockCursor{at.id, item_style == ReadableBranch::kGuardTail ||
                            item_style == ReadableBranch::kExitTail || item_style == ReadableBranch::kCaseTail ? end : at.index + 1,
                            at.depth + guard, at.form, at.predicate_cases});
    if (relocated || Variables().readable.statements[item.value].branch == ReadableBranch::kMoved) return;
    if (!(script_body_ && ProgramBody()) && at.id == Tree().body && at.index + 1 == block.child_count) {
      if (const auto completion = PrintedTail()) {
        // Keep the actual tail event at this byte boundary. Modules end here;
        // native callables still emit their closing block/function syntax.
        // Retain the original return and literal/receiver operand identities.
        Result().statements[completion->statement.value] = {written_, written_};
        Result().statement_extents[completion->statement.value] = GeneratedExtent::kBoundary;
        if (completion->value) {
          Result().expressions[completion->value->value] = {written_, written_};
          Result().expression_extents[completion->value->value] = GeneratedExtent::kBoundary;
        }
        return;
      }
    }
    const auto child = Tree().children[block.first_child + at.index];
    if (!ParameterSpelling().omitted.empty() && ParameterSpelling().omitted[child.value]) {
      Push(ElideStatement{child});
      return;
    }
    if (!receiver_omissions_.empty() && current_ == family_->root.value) {
      const auto symbol = receiver_omissions_[child.value];
      if (symbol && NativeReceiver(*symbol)) { Push(ElideStatement{child}); return; }
    }
    // A continuation program can own later siblings as well as descendants.
    // Its retained expression/transfer ranges must not be erased a second time.
    if (script_body_ && ProgramBody() && at.id == Tree().body) {
      switch (script_private_.At(child)) {
        case ScriptPrivateBlocks::Placement::kOriginal: break;
        case ScriptPrivateBlocks::Placement::kRelocated: return;
        case ScriptPrivateBlocks::Placement::kInitializer:
          PrintScriptInitializer(child, *script_private_.blocks[script_block_].initializer, at.depth);
          return;
      }
    }
    if(Nullish().Omission(child))return;
    if (const auto read = DiscardedInvocationRead(Tree(), child)) {
      Result().statements[child.value] = {written_, written_};
      Result().statement_extents[child.value] = GeneratedExtent::kBoundary;
      Result().expressions[read->value] = {written_, written_};
      Result().expression_extents[read->value] = GeneratedExtent::kBoundary;
      return;
    }
    const auto& pattern_members = Variables().array_patterns.members;
    if (!pattern_members.empty()) {
      const auto& member = pattern_members[child.value];
      if (!std::holds_alternative<std::monostate>(member)) {
        // An inline default export owns its statement. A pattern can
        // subsume only declarations exported separately by the record.
        if (ProgramBody() && default_export_ && default_export_->declaration == child)
          throw Error::kUnsupportedContext;
        const auto* retained = std::get_if<ExprId>(&member);
        Push(ElideStatement{child, retained ? std::optional{*retained} : std::nullopt});
        return;
      }
    }
    if (!Variables().object_rest_elisions.empty()) {
      if (const auto expression = Variables().object_rest_elisions[child.value]) {
        const auto retained = Result().expression_extents[expression->value] == GeneratedExtent::kSpan
            ? expression : std::nullopt;
        Push(ElideStatement{child, retained});
        return;
      }
    }
    if (Variables().readable.statements[child.value].branch == ReadableBranch::kSelectedStore) {
      // Its literal already has a live span at the corresponding break.
      Push(ElideStatement{child,SelectionStore(child).value});
      return;
    }
    if ((!StaticBody() && !ProgramBody() &&
         std::ranges::binary_search(Variables().readable.receiver_declarations, child)) ||
        Initializers().omitted[child.value] || Variables().readable.statements[child.value].omit_snapshot ||
        Variables().readable.statements[child.value].branch == ReadableBranch::kDeadReturn ||
        Variables().readable.statements[child.value].branch == ReadableBranch::kSharedStore ||
        Variables().readable.statements[child.value].branch == ReadableBranch::kSharedCompletion ||
        Variables().readable.statements[child.value].branch == ReadableBranch::kConsumedSelector ||
        Variables().readable.statements[child.value].omit_break ||
        Variables().readable.statements[child.value].omit_continue || Variables().readable.statements[child.value].guard == ReadableGuard::kRemove) {
      Push(ElideStatement{child}); return;
    }
    if (StaticBody() && !static_declarations_.empty() && static_declarations_[child.value]) return;
    if (elements) {
      if (instance_fields_ && !receiver_aliases_.empty()) {
        const auto& initializer = Initializers().statements[child.value];
        if (initializer) {
          auto& receiver = receiver_aliases_[initializer->symbol.value];
          if (receiver && receiver->assignment == initializer->assignment) {
            // The original one-time initialized receiver is provided by the
            // native instance field. Its arrow children borrow that same this.
            receiver->ready = true;
            Push(ElideStatement{child}); return;
          }
        } else if (const auto* declaration = std::get_if<DeclarationStmt>(&Tree().statements[child.value].statement);
            declaration && !declaration->initializer && !Initializers().undefined_stores[child.value] &&
            !Initializers().declaration_completions[child.value] && !Initializers().declaration_values[child.value] &&
            receiver_aliases_[declaration->symbol.value]) {
          Push(ElideStatement{child}); return;
        }
      }
      const auto* value = std::get_if<ExpressionStmt>(&Tree().statements[child.value].statement);
      const bool field = value && std::holds_alternative<FieldDefinitionExpr>(Tree().expressions[value->expression.value].expression);
      if (static_sequences_[child.value]) { Push(Statement{child, at.depth}); return; }
      const auto scope = field && !static_field_preludes_.empty() && static_field_preludes_[child.value] == child
          ? std::optional{child} : static_groups_[child.value];
      const bool open_static = scope && static_scope_ != scope;
      if (!field || value->expression != static_prelude_field_) StaticScope(scope, at.depth);
      const bool closes_prelude = field && value->expression == static_prelude_field_;
      const auto depth = at.depth + (!field || closes_prelude);
      Push(std::string_view("\n"));
      Push(Statement{child, depth});
      Push(Indent{depth});
      if(open_static&&!static_declaration_heads_.empty()) {
        for(auto declaration=static_declaration_heads_[static_scope_->value];declaration;declaration=static_declaration_next_[declaration->value]) {
          Push(std::string_view("\n"));Push(Statement{*declaration,at.depth+1});Push(Indent{at.depth+1});
        }
      }
      return;
    }
    if (at.form == BlockForm::kDecisionArm) {
      Result().statements[child.value].begin = written_;
      Push(EndStatement{child});
      Push(BlockCursor{Variables().readable.continuation[child.value],1,at.depth,BlockForm::kDecisionSuffix});
      return;
    }
    if (at.form == BlockForm::kElseIf || at.form == BlockForm::kDecisionSuffix) {
      if (Variables().readable.statements[at.id.value].branch == ReadableBranch::kCaseList &&
          at.index + 1 < end && Variables().readable.statements[child.value].next_case &&
          !std::get<IfStmt>(Tree().statements[child.value].statement).alternate)
        Push(std::string_view("\n"));
      Push(Statement{child,at.depth});return;
    }
    const auto depth = !root || private_scope ? at.depth + 1 : at.depth;
    // The structural plan owns adjacency. Linked tests share one line
    // at the arm boundary and only the final miss opens a suffix block.
    const bool link = item_style == ReadableBranch::kElseLink;
    const bool linked = (link || item_style == ReadableBranch::kElseSuffix) && at.index &&
        Variables().readable.statements[
        Tree().children[block.first_child + at.index - 1].value].branch == ReadableBranch::kElseLink;
    if (link || linked) {
      if (!link) Push(std::string_view("\n"));
      Push(Statement{child, depth, BlockForm::kBraced, true, at.predicate_cases});
      if (!linked) Push(Indent{depth});
      return;
    }
    PushListItem(child, depth, at.predicate_cases, at.index+1);
  }
  void PushListItem(StmtId child, std::size_t depth, bool predicate_cases = false,
                    std::uint32_t after = 0) {
    const auto& row = Variables().readable.statements[child.value];
    if ((row.branch == ReadableBranch::kGuardSuffix || row.branch == ReadableBranch::kSharedCondition ||
         row.branch == ReadableBranch::kTerminalTerm || row.branch == ReadableBranch::kTerminalLeaf ||
         row.branch == ReadableBranch::kMatchNext ||
         row.branch == ReadableBranch::kMatchTest || row.branch == ReadableBranch::kMatchThen) &&
        (row.join_previous || row.join_next)) {
      if (!row.join_next) Push(std::string_view("\n"));
      Push(Statement{child, depth});
      if (!row.join_previous) Push(Indent{depth});
      return;
    }
    if (row.join_previous &&
        (row.branch == ReadableBranch::kInvert || row.branch == ReadableBranch::kDropElse)) {
      Push(Statement{child, depth});
      return;
    }
    const bool joined = IsJoinedBranch(row.branch);
    if (joined || row.branch == ReadableBranch::kRelocate || row.branch == ReadableBranch::kRelocateJoin) {
      const auto parent = Variables().readable.continuation[child.value];
      if (!joined) {
        Result().statements[child.value].begin = written_;
        Push(EndStatement{child});
      }
      if (row.branch == ReadableBranch::kRelocateJoin || row.branch == ReadableBranch::kJoinedArmsExit) {
        Push(std::string_view("\n"));
        Push(EndMovedSuffix{parent,depth});
        Push(Indent{depth});
      }
      if (row.branch == ReadableBranch::kJoinedTerminal) {
        Push(std::string_view("\n"));
        Push(Statement{parent, depth, BlockForm::kBraced, true});
        Push(Indent{depth});
      } else {
        Push(BlockCursor{parent, 1, depth, BlockForm::kSuffix});
      }
      if (joined) {
        Push(std::string_view("\n"));
        Push(Statement{child, depth, BlockForm::kBraced, true, predicate_cases});
        Push(Indent{depth});
      }
      return;
    }
    if (row.branch != ReadableBranch::kFallthroughCases &&
        row.branch != ReadableBranch::kGuardCase && row.branch != ReadableBranch::kChoiceGate &&
        row.branch != ReadableBranch::kChoiceElse && (row.branch == ReadableBranch::kFlat ||
        row.branch == ReadableBranch::kSearchElse || row.branch == ReadableBranch::kExitTail ||
        (row.Detached() && row.omit_label) ||
        Variables().braces.statements[child.value] == BraceReason::kStatementList)) {
      Push(Statement{child,depth,BlockForm::kList});return;
    }
    if (row.branch == ReadableBranch::kNextIteration || row.branch == ReadableBranch::kLeaveSwitch ||
        (row.branch == ReadableBranch::kFallthroughReturn && !ProgramBody() && !StaticBody())) {
      Push(Statement{child, depth, BlockForm::kBraced, true, predicate_cases});
      Push(Indent{depth});
      return;
    }
    // Retain both assignment spans and the original [[Set]] order.
    const auto line = enum_lines_.find({current_, child});
    const bool pair = line != enum_lines_.end();
    Push(std::string_view(pair && line->second == EnumLine::kForward ? " " : "\n"));
    Push(Statement{child, depth, BlockForm::kBraced, true, predicate_cases, after});
    if (!pair || line->second != EnumLine::kReverse) Push(Indent{depth});
  }
  void StaticScope(std::optional<StmtId> scope,std::size_t depth) {
    if(scope==static_scope_)return;
    if (static_prelude_field_) throw Error::kUnsupportedContext;
    if(static_scope_){Run(Indent{depth});Append("}\n");}
    static_scope_=scope;
    if (!scope) return;
    Run(Indent{depth});
    const auto field = static_field_preludes_.empty() ? std::nullopt : static_field_preludes_[scope->value];
    if (field) {
      const auto& statement = std::get<ExpressionStmt>(Tree().statements[field->value].statement);
      static_prelude_field_ = statement.expression;
      WriteStaticFieldHead(std::get<FieldDefinitionExpr>(Tree().expressions[statement.expression.value].expression));
      Append(" = (() => {\n");
    } else {
      // Residual instance statements cannot execute at class evaluation time.
      if (instance_fields_) throw Error::kUnsupportedContext;
      Append("static {\n");
    }
  }
  void PlanStaticElements() {
    try {
      auto plan=PlanStaticElementSequences(Tree(),Initializers());
      static_sequences_=std::move(plan.sequences);static_groups_=std::move(plan.blocks);
      static_field_preludes_=std::move(plan.field_preludes);
      static_declarations_=std::move(plan.declaration_groups);static_declaration_heads_=std::move(plan.declaration_heads);
      static_declaration_next_=std::move(plan.declaration_next);
    } catch (TreeStructureError error) {
      if (error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
      if (error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kUnsupportedContext;
    }
    if (!static_sequences_.empty()) static_block_ = false;
  }
  // Only unconditional stores in the function body can establish a receiver
  // for the rest of the body. An earlier observation or escaping closure can
  // see the empty cell. Nested families must also pass VerifyReceiverCaptures.
  void PlanCapturedReceivers() {
    // A raw generator resumes in a separate function* with its own this.
    // Keep the capture and its arrow reads tied to the wrapper receiver.
    if (Tree().generator_invocation_end && !IsGeneratorCallable(Tree().callable)) return;
    const auto& tree = Tree();
    const auto* original = Original();
    if (tree.closure_captures.empty() || family_->members.size() < 2 ||
        family_->order.size() != family_->members.size() || !original || !original->cells ||
        !tree.recovery_issues.empty() || tree.conditional_binding_join) return;
    const auto* block = std::get_if<BlockStmt>(&tree.statements[tree.body.value].statement);
    if (!block) return;
    if (std::ranges::none_of(tree.expressions, [&](const auto& node) {
          const auto* receiver = std::get_if<ThisExpr>(&node.expression);
          return receiver && receiver->owner == tree.owner;
        })) return;
    std::vector<std::optional<StmtId>> empty(tree.symbols.size());
    std::vector<bool> observed(tree.symbols.size());
    std::vector<ExprId> pending;
    bool initialized = tree.callable != CallableKind::kDerivedConstructor;
    for (std::uint32_t i = 0; i < block->child_count; ++i) {
      const auto id = tree.children[block->first_child + i];
      if (Initializers().omitted[id.value]) continue;
      const auto& statement = tree.statements[id.value].statement;
      if (const auto* expr = std::get_if<ExpressionStmt>(&statement)) {
        const auto& init = Initializers().statements[id.value];
        if (init && init->assignment == expr->expression) {
          const auto& assignment = std::get<AssignmentExpr>(tree.expressions[expr->expression.value].expression);
          const auto* value = std::get_if<TreeLiteral>(&tree.expressions[assignment.value.value].expression);
          if (value && std::holds_alternative<UndefinedLiteral>(*value))
            empty[init->symbol.value] = id;
        }
        // Never remove a potentially throwing uninitialized this read.
        if (std::holds_alternative<SuperCallExpr>(tree.expressions[expr->expression.value].expression))
          initialized = true;
        const auto symbol = ReceiverAssignment(expr->expression);
        if (initialized && symbol && !observed[symbol->value] &&
            (empty[symbol->value] || (init && init->symbol == *symbol && init->assignment == expr->expression))) {
          if (receiver_aliases_.empty()) {
            receiver_aliases_.resize(tree.symbols.size());
            receiver_omissions_.resize(tree.statements.size());
          }
          auto& receiver = receiver_aliases_[symbol->value];
          receiver = ReceiverAlias{expr->expression};
          receiver_omissions_[id.value] = *symbol;
          if (const auto earlier = empty[symbol->value]) {
            receiver->initialization = Initializers().statements[earlier->value]->assignment;
            receiver_omissions_[earlier->value] = *symbol;
          }
        }
      }
      VisitStatementExpressions(statement, [&](ExprId e) { pending.push_back(e); });
      bool barrier = false;
      StatementChildren(tree, id, [&](StmtId) { barrier = true; });
      while (!pending.empty()) {
        const auto e = pending.back();
        pending.pop_back();
        const auto& node = tree.expressions[e.value].expression;
        if (const auto* read = std::get_if<SymbolExpr>(&node)) observed[read->symbol.value] = true;
        if (std::holds_alternative<FunctionExpr>(node) || std::holds_alternative<ClassExpr>(node)) barrier = true;
        VisitExpressionChildren(tree, node, [&](ExprId child) { pending.push_back(child); });
      }
      if (barrier) break;
    }
    if (receiver_aliases_.empty()) return;
    // Coalesced mutable storage can represent other bindings outside the
    // receiver's lifetime. Keep the name for the entire group in that case.
    for (std::uint32_t i = 0; i < tree.symbols.size(); ++i) {
      const auto storage = Initializers().Storage(SymbolId{i});
      if (storage.value != i) receiver_aliases_[storage.value].reset();
    }
    VerifyReceiverCaptures();
    for (auto& receiver : receiver_aliases_) if (receiver) receiver->ready = true;
  }
  std::optional<TailCompletion> PrintedTail() const {
    if (!receiver_omissions_.empty() && current_ == family_->root.value &&
        (Tree().callable == CallableKind::kDerivedConstructor || Tree().callable == CallableKind::kBaseConstructor)) {
      const auto tail = TailReturn(Tree());
      if (tail && tail->value) {
        const auto* read = std::get_if<SymbolExpr>(&Tree().expressions[tail->value->value].expression);
        if (read && NativeReceiver(read->symbol) && !Initializers().ReadLiteral(*tail->value, read->symbol) &&
            Initializers().ReadBinding(*tail->value, read->symbol) == read->symbol &&
            !Initializers().replacements[tail->value->value] &&
            !Initializers().transports[tail->value->value]) return tail;
      }
    }
    return ImplicitTailCompletion(Tree());
  }
  void PlanStaticReceivers() {
    const auto& owner = Tree();
    const auto* original = Original();
    if (owner.closure_captures.empty() || family_->members.size() < 2 ||
        family_->order.size() != family_->members.size() ||
        !original || !original->cells) return;
    // The static element sequence proves that these stores execute once, in
    // order. A declaration or the implicit field receiver may carry the
    // initializer's own this. Original cell stores exclude alternate writes.
    for (std::size_t s = 0; s < owner.statements.size(); ++s) {
      const auto& declaration = Initializers().statements[s];
      if (Initializers().omitted[s] ||
          (!static_declarations_.empty() && static_declarations_[s])) continue;
      std::optional<ExprId> assigned;
      if (declaration && static_groups_[s]) assigned = declaration->assignment;
      else if (const auto* stmt = std::get_if<ExpressionStmt>(&owner.statements[s].statement))
        if (const auto* field = std::get_if<FieldDefinitionExpr>(&owner.expressions[stmt->expression.value].expression))
          assigned = field->receiver;
      if (!assigned) continue;
      const auto symbol = ReceiverAssignment(*assigned);
      if (!symbol) continue;
      if (receiver_aliases_.empty()) receiver_aliases_.resize(owner.symbols.size());
      receiver_aliases_[symbol->value] = ReceiverAlias{*assigned};
    }
    VerifyReceiverCaptures();
  }
  void VerifyReceiverCaptures() {
    if (receiver_aliases_.empty()) return;
    const auto root = family_->root.value;
    const auto& owner = Tree();
    const auto* original = Original();
    for (const auto& reference : original->cells->references) {
      if (!reference || reference->kind != CellAccessKind::kStore) continue;
      const auto id = original->cells->bindings[reference->cell.value].binding;
      auto& receiver = receiver_aliases_[id.value];
      if (!receiver) continue;
      if (receiver->initialization == reference->expression) continue;
      if (receiver->assignment != reference->expression || receiver->stored) receiver.reset();
      else receiver->stored = true;
    }
    for (auto& receiver : receiver_aliases_) {
      if (receiver && !receiver->stored) receiver.reset();
    }
    for (const auto& expression : owner.expressions) {
      if (const auto* klass = std::get_if<ClassExpr>(&expression.expression))
        BlockReceiverClassCaptures(*klass->definition, {});
    }
    receiver_links_.resize(family_->members.size());
    for (const auto child : family_->order) {
      if (child.value == root) continue;
      current_ = child.value;
      const auto parent = family_->parents[current_]->function.value;
      const auto& outer = family_->members[parent].tree;
      auto& links = receiver_links_[current_];
      for (const auto& capture : Tree().captures) {
        if (capture.target.owner != outer.owner) continue;
        const auto parent_symbol = capture.target.symbol;
        const auto& parent_links = receiver_links_[parent];
        const auto source = parent == root
            ? (receiver_aliases_[parent_symbol.value] ? std::optional{parent_symbol} : std::nullopt)
            : (parent_links.empty() ? std::nullopt : parent_links[parent_symbol.value]);
        if (!source || !receiver_aliases_[source->value]) continue;
        if (!IsArrowCallable(Tree().callable) || Tree().invocation != InvocationForm::kDeclared ||
            Initializers().Storage(capture.symbol) != capture.symbol) {
          receiver_aliases_[source->value].reset();
          continue;
        }
        if (links.empty()) links.resize(Tree().symbols.size());
        links[capture.symbol.value] = source;
      }
      if (links.empty()) continue;
      const auto* input = Original();
      if (!input || !input->cells) {
        for (const auto& source : links) {
          if (source) receiver_aliases_[source->value].reset();
        }
        continue;
      }
      for (const auto& reference : input->cells->references) {
        if (!reference || reference->kind != CellAccessKind::kStore) continue;
        const auto id = input->cells->bindings[reference->cell.value].binding;
        if (const auto source = links[id.value]) receiver_aliases_[source->value].reset();
      }
      for (const auto& expression : Tree().expressions) {
        if (const auto* klass = std::get_if<ClassExpr>(&expression.expression))
          BlockReceiverClassCaptures(*klass->definition, links);
      }
    }
    current_ = root;
  }
  std::optional<SymbolId> ReceiverAssignment(ExprId expression) const {
    const auto* assignment = std::get_if<AssignmentExpr>(&Tree().expressions[expression.value].expression);
    if (!assignment || Initializers().replacements[expression.value] ||
        Initializers().transports[expression.value] || Initializers().replacements[assignment->value.value] ||
        Initializers().transports[assignment->value.value]) return {};
    const auto* target = std::get_if<SymbolTarget>(&assignment->target);
    const auto* receiver = std::get_if<ThisExpr>(&Tree().expressions[assignment->value.value].expression);
    return target && receiver && receiver->owner == Tree().owner && Initializers().Storage(target->symbol) == target->symbol
        ? std::optional{target->symbol} : std::nullopt;
  }
  void BlockReceiverClassCaptures(const ClassTree& definition,
                                       std::span<const std::optional<SymbolId>> links) {
    // Nested classes publish under a different receiver and syntax owner.
    // Reject only the actual outer aliases that cross that boundary.
    const auto target = [&](CapturedSymbol capture) {
      if (capture.owner != Tree().owner) return;
      if (capture.symbol.value >= Tree().symbols.size()) throw Error::kUnsupportedContext;
      const auto source = links.empty() ? std::optional{capture.symbol} : links[capture.symbol.value];
      if (source) receiver_aliases_[source->value].reset();
    };
    const auto captures = [&](const FunctionTree& tree) {
      for (const auto& capture : tree.captures) target(capture.target);
    };
    const auto family = [&](const std::optional<PreparedFamily>& prepared) {
      if (prepared) captures(prepared->Family().members[prepared->Family().root.value].tree);
    };
    family(definition.constructor);
    for (const auto& member : definition.members) family(member);
    for (const auto& site : definition.definitions) {
      for (const auto& member : site.bodies) family(member);
    }
    if (definition.class_self) for (const auto& capture : definition.class_self->outer) target(capture);
    else if (definition.initializer) captures(definition.initializer->Tree());
    if (definition.instance_fields) captures(definition.instance_fields->Tree());
  }
  void PrepareAnchors() {
    PrepareVariables();
    PrepareLocations();
  }
  void PrepareVariables() {
    if(enclosing_names_) {
      // This synchronous borrow is scoped by exact tree object identity. The
      // outer name analysis owns the immutable plans until emission finishes;
      // destination/global/capture checks still run independently above.
      const auto found=enclosing_names_->Lookup(Tree());
      if(!found.plan||found.plan->original!=Original())throw Error::kUnsupportedContext;
      Member().borrowed = found.plan;
    }else {
      if (family_ && family_variables_.empty()) family_variables_.resize(family_->members.size());
      Site(TreePrintSite::kVariableProjection);
      auto planned = PrepareSourceVariables(Tree(),Original());
      if (const auto* error = std::get_if<TreeStructureError>(&planned)) {
        if (auto* trace = TreePrintTrace::Active()) trace->failure.cause = *error;
        if (*error == TreeStructureError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == TreeStructureError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kUnsupportedContext;
      }
      auto& variables = family_ ? family_variables_[current_] : variables_;
      variables = std::get<SourceVariables>(std::move(planned));
    }
  }
  void PreparePositionTables() {
    Site(TreePrintSite::kPositionTable);
    Result().parameters.resize(Tree().parameters.size());
    Result().expressions.resize(Tree().expressions.size());
    Result().properties.resize(Tree().properties.size());
    Result().statements.resize(Tree().statements.size());
    Result().expression_extents.resize(Tree().expressions.size());
    Result().property_extents.resize(Tree().properties.size());
    Result().statement_extents.resize(Tree().statements.size());
    Result().anchors.resize(Tree().anchors.size());
  }
  // The standalone result is unused in streaming family mode. One set
  // of empty buffers may pass between siblings. A nested child may retire
  // before its parent, so never swap a spare back into a retired result.
  template<class Transfer>
  void PositionStorage(Transfer transfer) {
    auto& current = Result();
    transfer(current.parameters, result_.parameters);
    transfer(current.expressions, result_.expressions);
    transfer(current.properties, result_.properties);
    transfer(current.statements, result_.statements);
    transfer(current.expression_extents, result_.expression_extents);
    transfer(current.property_extents, result_.property_extents);
    transfer(current.statement_extents, result_.statement_extents);
    transfer(current.anchors, result_.anchors);
    transfer(Located(), direct_.locations);
  }
  void RetirePositions() {
    PositionStorage([]<class T, class A>(std::vector<T, A>& rows, std::vector<T, A>& spare) {
      rows.clear();
      if (rows.capacity() > spare.capacity()) spare.swap(rows);
      std::vector<T, A>{rows.get_allocator()}.swap(rows);
    });
  }
  void PrepareLocations() {
    Site(TreePrintSite::kPositionTable);
    auto& rows = Located();
    const auto& anchors = Tree().anchors;
    for (std::size_t i = 0; i < anchors.size(); ++i) {
      if (const auto* position = std::get_if<BlockBoundary>(&anchors[i].position)) {
        if (rows.empty()) rows.reserve(anchors.size() - i);
        rows.push_back({*position, {static_cast<std::uint32_t>(i)}});
      }
    }
    std::sort(rows.begin(), rows.end(), [&](const auto& left, const auto& right) {
      return Less(left.boundary, right.boundary);
    });
  }
  static bool Less(BlockBoundary left, BlockBoundary right) {
    return left.block != right.block ? left.block < right.block : left.index < right.index;
  }
  const SourceVariables& Variables() const {
    if (enclosing_names_) return *Member().borrowed;
    return family_ ? family_variables_[current_] : variables_;
  }
  const NullishSyntax& Nullish() const { return Variables().nullish; }
  const BindingInitializers& Initializers() const { return Variables().bindings; }
  void FinalizeNullishRanges() {
    const auto& syntax = Nullish();
    const auto finalize = [&](const auto& omitted, auto& ranges, auto& extents) {
      for (std::size_t i = 0; i < omitted.size(); ++i) {
        if (!omitted[i]) continue;
        const auto base = syntax.Base(Tree(), *omitted[i]);
        const auto boundary = Result().expressions[base.value].end;
        ranges[i] = {boundary, boundary};
        extents[i] = GeneratedExtent::kBoundary;
      }
    };
    finalize(syntax.omitted_by, Result().expressions, Result().expression_extents);
    finalize(syntax.omitted_properties_by, Result().properties, Result().property_extents);
    const auto statements=[&](const auto& omitted,auto& ranges,auto& extents,bool statement_nodes=false) {
      for(std::size_t i=0;i<omitted.size();++i) {
        if(!omitted[i]) continue;
        if(statement_nodes && syntax.statement_transfers[omitted[i]->value]==StmtId{static_cast<std::uint32_t>(i)})continue;
        const auto base=syntax.Base(Tree(),NullishRoot{*omitted[i]});
        const auto boundary=Result().expressions[base.value].end;ranges[i]={boundary,boundary};extents[i]=GeneratedExtent::kBoundary;
      }
    };
    statements(syntax.statement_expressions_by,Result().expressions,Result().expression_extents);
    statements(syntax.statement_properties_by,Result().properties,Result().property_extents);
    statements(syntax.statement_omitted_by,Result().statements,Result().statement_extents,true);
    if(!syntax.statement_omitted_by.empty()) for(std::size_t i=0;i<Tree().anchors.size();++i) {
      if(const auto* boundary=std::get_if<BlockBoundary>(&Tree().anchors[i].position))
        if(const auto root=syntax.statement_omitted_by[boundary->block.value])
          Result().anchors[i]=Result().expressions[syntax.Base(Tree(),NullishRoot{*root}).value].end;
    }
  }
  void Boundary(BlockBoundary position) {
    // Binary lookup per structural boundary, not a scan of every method anchor.
    auto found = std::lower_bound(Located().begin(), Located().end(), position,
        [&](const auto& item, auto key) { return Less(item.boundary, key); });
    while (found != Located().end() && !Less(position, found->boundary)) {
      if(auto* trace=TreePrintTrace::Active()){trace->failure.anchor=found->id;Origin(Tree().anchors[found->id.value].origin);}
      Result().anchors[found->id.value] = written_; ++found;
    }
  }
  const VerifiedFunction* function_ = nullptr;
  const FunctionTree* tree_ = nullptr;
  const OriginalFlow* original_ = nullptr;
  const ConstructedFamily* family_ = nullptr;
  const FamilyEnclosure* reader_enclosure_ = nullptr;
  enum class EnumLine { kForward, kReverse };
  std::map<std::pair<std::size_t, StmtId>, EnumLine> enum_lines_;
  std::map<StmtId, EnumDeclaration> enums_;
  struct EnumCapture {
    std::size_t owner;
    std::u16string_view name;
    EnumDeclaration::Computed* value;
  };
  std::map<std::pair<std::size_t, ExprId>, EnumCapture> enum_expressions_;
  EnumCapture* enum_capture_ = nullptr;
  ParameterProjection constructor_, concurrent_parameters_;
  std::optional<std::size_t> concurrent_owner_;
  const ParameterProjection& ParameterSpelling() const {
    static const ParameterProjection empty;
    if (ClassRoot()) return constructor_;
    return current_ == concurrent_owner_ ? concurrent_parameters_ : empty;
  }
  const ClassTreeContext* class_root_ = nullptr;
  const ClassKeyWriter* class_key_ = nullptr;
  std::ostream* output_;

  const GlobalScope* scope_;
  std::span<const std::uint16_t> private_fields_;
  const PrivateFieldPrintScope* private_scope_ = nullptr;
  ConcurrentReferenceProof* inherited_concurrent_ = nullptr;
  std::optional<PrintedReceiver> printed_receiver_;
  struct CloseEmission {
    std::vector<std::uint8_t> sites;
    bool declared = false;
  };
  // Queued expression and statement tasks restore current_ at every nesting
  // boundary. Outer and nested function receipts therefore remain independent.
  std::vector<CloseEmission> close_emissions_;
  bool has_external_binding_ = false;
  PrintedFunction result_;
  PrintedFamilyDraft draft_;
  std::size_t current_ = 0;
  std::vector<std::size_t> accessor_positions_;
  std::vector<std::optional<ExprId>> accessor_calls_;
  std::size_t pending_accessor_calls_ = 0;
  std::vector<bool> class_key_cache_;
  std::span<const ExprId> cached_class_keys_;
  std::size_t cached_class_index_ = 0;
  std::size_t depth_ = 0;
  std::size_t written_ = 0;
  bool generator_method_body_ = false;
  bool generator_method_receiver_ = false;
  bool generator_method_arguments_ = false;
  std::size_t generator_method_exit_ = 0;
  std::uint32_t generator_invocation_cut_ = 0;
  std::size_t generator_invocation_end_ = 0;
  // Reentrant class key emission can grow the outer stack while a child
  // arena is active. PhaseArena keeps that allocation out of the child.
  PhaseArena scratch_;
  std::pmr::vector<OwnedAction> actions_{&scratch_};
  ScriptPrivateBlocks script_private_;
  std::size_t script_block_ = 0, script_move_ = 0;
  bool script_body_ = false;
  bool retain_family_positions_ = true;
  bool module_body_ = false;
  bool callable_entry_ = false;
  std::vector<std::vector<std::optional<std::size_t>>> store_slots_;
  std::optional<ModuleDefaultExport> default_export_;
  bool static_fields_ = false;
  const analysis::IndexedSendableLiteral* static_field_types_ = nullptr;
  const ClassNames* static_type_names_ = nullptr;
  std::size_t next_static_field_ = 0;
  bool static_block_ = false;
  std::vector<std::uint8_t> static_sequences_;
  std::vector<std::optional<StmtId>> static_groups_,static_bindings_;
  struct ReceiverAlias {
    ExprId assignment;
    std::optional<ExprId> initialization = {};
    bool stored = false, ready = false;
  };
  std::vector<std::optional<SymbolId>> receiver_omissions_;
  std::vector<std::optional<ReceiverAlias>> receiver_aliases_;
  std::vector<std::vector<std::optional<SymbolId>>> receiver_links_;
  std::optional<StmtId> static_scope_;
  std::vector<std::optional<StmtId>> static_field_preludes_;
  std::optional<ExprId> static_prelude_field_;
  std::vector<std::optional<StmtId>> static_declarations_,static_declaration_heads_,static_declaration_next_;
  bool instance_fields_ = false;
  bool delayed_fields_ = false;
  std::optional<std::uint32_t> instance_boundary_;
  std::optional<GeneratedRange> instance_invocation_;
  bool initializer_captures_ = false;
  PrintMember direct_{scratch_};
  std::pmr::vector<PrintMember> members_{&scratch_};
  std::pmr::vector<OwnerTree> owners_{&scratch_};
  ClassNames class_names_;
  const ClassNames* enclosing_names_=nullptr;
  SourceVariables variables_;
  std::vector<SourceVariables> family_variables_;
};
}  // namespace

void AppendPrivateFieldFragment(std::string& output, std::span<const PrivateFieldDeclaration> fields) {
  if (fields.empty()) return;
  const auto begin = output.size();
  const auto append = [&](std::string_view text) {
    output.append(text);
  };
  try {
    append(". Recovered instance field declarations (synthesized private names):\n");
    for (const auto& field : fields) {
      append("  #field");
      WriteNumericText(field.ordinal, append);
      const auto* special = std::get_if<analysis::SpecialValue>(&field.value);
      if (!special || *special != analysis::SpecialValue::kUndefined) {
        append(" = ");
        std::visit([&](const auto& value) {
          using T = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<T, analysis::IntegerLiteral>) {
            WriteIntegerLiteral(value.value, append);
          } else if constexpr (std::is_same_v<T, analysis::Float64Bits>) {
            WriteNumberLiteral(value.value, append);
          } else if constexpr (std::is_same_v<T, PrivateFieldString>) {
            std::ostringstream quoted;
            if (!value.text || std::holds_alternative<EmitError>(WriteStringLiteral(*value.text, quoted)))
              throw Error::kWrite;
            // This fragment lives inside a block comment. Escape the slash
            // without changing the value when copied into a class body.
            auto text = quoted.view();
            for (auto end = text.find("*/"); end != std::string_view::npos; end = text.find("*/")) {
              append(text.substr(0, end + 1));
              append("\\/");
              text.remove_prefix(end + 2);
            }
            append(text);
          } else {
            switch (value) {
              case analysis::SpecialValue::kUndefined: break;
              case analysis::SpecialValue::kNull: append("null"); break;
              case analysis::SpecialValue::kTrue: append("true"); break;
              case analysis::SpecialValue::kFalse: append("false"); break;
              case analysis::SpecialValue::kNaN: append("(0 / 0)"); break;
              case analysis::SpecialValue::kInfinity: append("(1 / 0)"); break;
            }
          }
        }, field.value);
      }
      append(";\n");
    }
  } catch (Error) { output.resize(begin); }
}

static std::variant<PrintedFunction, TreePrintFailure> PrintFields(
    const FunctionTree& tree, std::ostream& output, std::size_t indent,
    const GlobalScope* scope, std::optional<abc::EntityOffset> record, const OriginalFlow* original, bool instance,
    const CaptureCells* captures, const ClassCaptureDestination* parent, const FunctionContext* owner,
    const analysis::IndexedSendableLiteral* static_types = nullptr,
    const ClassNames* prepared = nullptr, ConcurrentReferenceProof* concurrent = nullptr,
    const PrivateFieldPrintScope* private_scope = nullptr, bool delayed = false) {
  TreePrintTrace trace;
  TreePrintLocationScope location(tree);
  try {
    if (!tree.modules.empty() && !record) return Error::kUnsupportedContext;
    TreePrintSiteScope site(TreePrintSite::kDestinationVerification);
    if (captures) {
      if (!parent || !owner || !owner->InitializerSite() ||
          owner->InitializerSite()->kind != (instance ? ClassInitializerKind::kInstance : ClassInitializerKind::kStatic))
        return Error::kUnsupportedContext;
      const auto checked = VerifyClassCaptureDestination(*captures, tree, *parent, *owner);
      if (const auto* error = std::get_if<CaptureTreeError>(&checked)) {
        if (*error == CaptureTreeError::kWorkLimit) return trace.Capture(Error::kWorkLimit);
        if (*error == CaptureTreeError::kResourceLimit) return trace.Capture(Error::kResourceLimit);
        return Error::kUnsupportedContext;
      }
    }
    const auto destination = VerifyModuleDestination(tree, record.value_or(abc::EntityOffset{}), scope);
    const auto* verified = std::get_if<ModuleDestination>(&destination);
    if (!verified) {
      const auto error = std::get<ModuleEnclosureError>(destination);
      if (error == ModuleEnclosureError::kResourceLimit) return trace.Capture(Error::kResourceLimit);
      if (error == ModuleEnclosureError::kWorkLimit) return trace.Capture(Error::kWorkLimit);
      return Error::kUnsupportedContext;
    }
    auto result = TreePrinter(tree, output, scope, original, concurrent, prepared)
        .DelayedFields(delayed).Direct(false, true, indent, {}, instance, captures != nullptr, static_types, private_scope);
    if (!tree.modules.empty()) result.module_binding = PrintedFunction::ModuleBinding{*record, scope->module_enclosure->Owner()};
    return result;
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}

std::variant<PrintedFunction, TreePrintFailure> PrintStaticFields(
    const FunctionTree& tree, std::ostream& output,
    std::size_t indent, const GlobalScope* scope, std::optional<abc::EntityOffset> record,
    const OriginalFlow* original, bool instance) {
  return PrintFields(tree, output, indent, scope, record, original,
      instance, nullptr, nullptr, nullptr);
}

std::variant<PrintedFunction, TreePrintFailure> PrintFunctionTree(
    const FunctionTree& tree, std::ostream& output, const GlobalScope* scope,const OriginalFlow* original) {
  TreePrintTrace trace;
  try { return TreePrinter(tree, output, scope,original).Direct();
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}

std::variant<PrintedFunction, TreePrintFailure> PrintModuleTree(
    const FunctionTree& tree, std::ostream& output, const GlobalScope* scope, std::optional<ModuleDefaultExport> default_export,const OriginalFlow* original) {
  TreePrintTrace trace;
  try { return TreePrinter(tree, output, scope,original).Direct(true, false, 0, default_export);
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}

std::variant<PrintedFamilyDraft, FamilyPrepareFailure, TreePrintFailure> PreparedFamily::PrintDraft(
    FamilyDestination destination, std::ostream& output, std::size_t indent,
    const ClassNames* prepared, const ClassKeyWriter* key, ConcurrentReferenceProof* concurrent,
    const PrivateFieldPrintScope* private_fields) const {
  // Verification and emission share this synchronous invocation. There is
  // no retained proof across destination changes or independent drafts.
  auto checked = CheckDestination(destination);
  if (const auto* failure = std::get_if<FamilyPrepareFailure>(&checked)) return *failure;
  const auto* member = ClassContext();
  if (!member && indent) return TreePrintError::kUnsupportedContext;
  TreePrintTrace trace;
  try {
    TreePrinter printer(Family(), output, member, destination.globals,
                        member ? prepared : nullptr, member ? key : nullptr,
                        member ? concurrent : nullptr, member ? private_fields : nullptr);
    return printer.PreparedDraft(indent, std::get<FamilyEnclosure>(checked));
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}

std::variant<PrintedFamilyDraft, TreePrintFailure> PrintFamilyDraft(const ConstructedFamily& family,
    std::ostream& output, const GlobalScope* scope,
    FamilyPositionRetention positions) {
  TreePrintTrace trace;
  try {
    return TreePrinter(family, output, nullptr, scope)
        .Draft(0, false, {}, false, false, false, false, nullptr, positions);
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}
std::variant<PrintedFamilyDraft, TreePrintFailure> PrintScriptFamilyDraft(const ConstructedFamily& family,
    std::ostream& output, const GlobalScope* scope) {
  TreePrintTrace trace;
  try { return TreePrinter(family,output,nullptr,scope).Draft(0,false,{},true); }
  catch (const TreePrintFailure& failure) { return failure; }
  catch (Error error) { return trace.Capture(error); }
  catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit); }
  catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit); }
}
std::variant<PrintedFamilyDraft, TreePrintFailure> PrintModuleFamilyDraft(const ConstructedFamily& family,
    std::ostream& output, const GlobalScope* scope, std::optional<ModuleDefaultExport> default_export) {
  TreePrintTrace trace;
  try { return TreePrinter(family, output, nullptr, scope).Draft(0, true, default_export);
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}
std::variant<PrintedFamilyDraft, TreePrintFailure> PrintClassFamilyDraft(const ConstructedFamily& family,
    const ClassTreeContext& context, std::ostream& output, const GlobalScope* scope, std::size_t indent,
    const ClassNames* prepared, const ClassKeyWriter* key, ConcurrentReferenceProof* concurrent,
    const PrivateFieldPrintScope* private_scope) {
  TreePrintTrace trace;
  try {
    return TreePrinter(family, output, &context, scope, prepared, key, concurrent, private_scope).Draft(indent);
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}

static std::variant<PrintedFunction, TreePrintFailure> PrintVerifiedMember(
    const VerifiedFunction& function, std::ostream& output, const GlobalScope* scope,
    std::span<const std::uint16_t> private_fields) {
  TreePrintTrace trace;
  TreePrintLocationScope location(function.Tree());
  try {
    if (!function.Receipt().record) return Error::kUnsupportedContext;
    TreePrintSiteScope site(TreePrintSite::kDestinationVerification);
    const auto destination = VerifyModuleDestination(function.Tree(), *function.Receipt().record, scope);
    const auto* modules = std::get_if<ModuleDestination>(&destination);
    if (!modules) {
      const auto error = std::get<ModuleEnclosureError>(destination);
      if (error == ModuleEnclosureError::kResourceLimit) return trace.Capture(Error::kResourceLimit);
      if (error == ModuleEnclosureError::kWorkLimit) return trace.Capture(Error::kWorkLimit);
      return Error::kUnsupportedContext;
    }
    const auto globals = VerifyTreeGlobals(function.Tree(), scope);
    const auto* checked = std::get_if<TreeGlobals>(&globals);
    if (!checked) {
      const auto error = std::get<TreeGlobalError>(globals);
      if (error == TreeGlobalError::kResourceLimit) return trace.Capture(Error::kResourceLimit);
      if (error == TreeGlobalError::kWorkLimit) return trace.Capture(Error::kWorkLimit);
      return Error::kUnsupportedContext;
    }
    auto result = TreePrinter(function, output, scope, private_fields).Print();
    return result;
  } catch (const TreePrintFailure& failure) { return failure;
  } catch (Error error) { return trace.Capture(error);
  } catch (const std::bad_alloc&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::length_error&) { return trace.Capture(Error::kResourceLimit);
  } catch (const std::ios_base::failure&) { return Error::kWrite; }
}

std::variant<PrintedFunction, TreePrintFailure> PrintFunctionTree(
    const VerifiedFunction& function, std::ostream& output, const GlobalScope* scope) {
  return PrintVerifiedMember(function, output, scope, {});
}

std::variant<PrintedFunction, TreePrintFailure> PrintPrivateClassMember(
    const VerifiedFunction& function, std::span<const std::uint16_t> fields, std::ostream& output,
    const GlobalScope* scope) {
  if (fields.empty() && !(function.ClassContext() && function.ClassContext()->TemplateSite()))
    return Error::kUnsupportedContext;
  return PrintVerifiedMember(function, output, scope, fields);
}
}  // namespace abcd::source

namespace abcd::source {
namespace {
// Check the field declarations before appending the disjoint method slots.
// A missing field must never be covered by an installed method.
std::optional<PrivateFieldPrintScope> ClassPrivatePrintScope(const ClassTree& tree,
    std::vector<std::uint16_t>& ordinals) {
  if (!tree.instance_fields) return {};
  const auto& instance = *tree.instance_fields;
  const auto& initializer = instance.context.InitializerSite();
  if (!initializer || !initializer->private_class) return {};
  const auto pc = tree.creation.original_pc.value_or(tree.creation.pc);
  const PrivateFieldOwner owner{tree.creation.creator, pc};
  const auto count = initializer->private_field_count;
  if (tree.sendable || (!count && (!tree.installed_methods || tree.installed_methods->table->methods.empty())))
    throw Error::kUnsupportedContext;
  ordinals.reserve(count);
  const auto collect = [&](const ClassFieldBody& fields, ClassInitializerKind kind) {
    const auto* creation = fields.context.CreationSite();
    const auto& context = fields.context.InitializerSite();
    const auto& body = fields.Tree();
    if (!creation || creation->creator != owner.first || !context || context->kind != kind ||
        context->creation != tree.operation || context->private_class != pc ||
        context->private_field_count != count || body.body.value >= body.statements.size())
      throw Error::kUnsupportedContext;
    const auto* block = std::get_if<BlockStmt>(&body.statements[body.body.value].statement);
    if (!block || block->first_child > body.children.size() ||
        block->child_count > body.children.size() - block->first_child) throw Error::kUnsupportedContext;
    for (const auto child : std::span(body.children).subspan(block->first_child, block->child_count)) {
      if (child.value >= body.statements.size()) throw Error::kUnsupportedContext;
      const auto* statement = std::get_if<ExpressionStmt>(&body.statements[child.value].statement);
      if (!statement) continue;
      if (statement->expression.value >= body.expressions.size()) throw Error::kUnsupportedContext;
      const auto* field = std::get_if<FieldDefinitionExpr>(&body.expressions[statement->expression.value].expression);
      const auto* key = field ? std::get_if<analysis::PrivateFieldId>(&field->key) : nullptr;
      if (!key) continue;
      if (owner != PrivateFieldOwner{key->creator, key->creation} || key->ordinal >= count || ordinals.size() == count)
        throw Error::kUnsupportedContext;
      ordinals.push_back(key->ordinal);
    }
  };
  collect(instance, ClassInitializerKind::kInstance);
  if (tree.initializer && tree.initializer->context.InitializerSite() &&
      tree.initializer->context.InitializerSite()->private_class)
    collect(*tree.initializer, ClassInitializerKind::kStatic);
  if (ordinals.size() != count) throw Error::kUnsupportedContext;
  std::ranges::sort(ordinals, [&](auto left, auto right) { return left < right; });
  if (std::ranges::adjacent_find(ordinals,
      [&](auto left, auto right) { return left == right; }) != ordinals.end())
    throw Error::kUnsupportedContext;
  if (tree.installed_methods) {
    for (const auto& method : tree.installed_methods->table->methods) {
      if (!ordinals.empty() && method.slot.value <= ordinals.back()) throw Error::kUnsupportedContext;
      ordinals.push_back(method.slot.value);
    }
  }
  return PrivateFieldPrintScope{owner, ordinals, tree.installed_methods.has_value()};
}

std::variant<PrintedClassTree, TreePrintFailure, FamilyPrepareFailure> PrintClassPart(
    const ClassTree& tree, std::ostream& output, const GlobalScope* globals, std::size_t indent, ClassPrintForm form,
    const ClassCaptureDestination* parent, const ClassNames* prepared, TreePrinter* creator,
    ConcurrentReferenceProof* concurrent, HostOperationSet* script_host_operations) {
  using Failure = TreePrintError;
  TreePrintTrace trace;
  trace.failure.site=TreePrintSite::kClassMemberRetention;
  trace.failure.location.method=tree.creation.target;
  try {
    if (!tree.DraftPrepared() ||
        tree.constructor->Identity() != tree.identity ||
        tree.constructor->Family().members[tree.constructor->Family().root.value].tree.method != tree.creation.target)
      return Failure::kUnsupportedContext;
    // Only the enclosing ClassExpr may emit a derived header/heritage. The
    // public whole-class route remains restricted to actual base constructors.
    if (tree.constructor->Family().members[tree.constructor->Family().root.value].tree.callable != tree.callable ||
        tree.callable !=
        (form == ClassPrintForm::kDerivedBody ? CallableKind::kDerivedConstructor : CallableKind::kBaseConstructor))
      return Failure::kUnsupportedContext;
    if ((tree.sendable_needs_name || (tree.class_self && tree.class_self->certificate)) &&
        (form == ClassPrintForm::kExpression ||
         form == ClassPrintForm::kInferredExpression))
      return Failure::kUnsupportedContext;
    if (!parent) {
      if (tree.initializer && !tree.initializer->Tree().captures.empty())
        return Failure::kUnsupportedContext;
      if (tree.constructor->Family().root_capture) return Failure::kUnsupportedContext;
      for (const auto& member : tree.members) if (member && member->Family().root_capture) return Failure::kUnsupportedContext;
      for (const auto& site : tree.definitions)
        for (const auto& member : site.bodies)
          if (member && member->Family().root_capture) return Failure::kUnsupportedContext;
    }
    PrintedClassTree result;
    const auto withheld = [&](const PreparedFamily& member) -> const ConditionalFrameBinding* {
      const auto& family = member.Family();
      const auto& root = family.members[family.root.value].tree;
      if (!root.conditional_binding_join || !root.conditional_binding_join->frame_reads) return nullptr;
      if (globals && globals->close_frames && globals->close_frames->Find(root)) return nullptr;
      if (root.close_frame_selection && root.close_frame_selection->ordinary_fallback) return nullptr;
      return root.conditional_binding_join.get();
    };
    bool member_gaps = !tree.omissions.empty();
    for (const auto& member : tree.members) member_gaps |= member && withheld(*member);
    auto count = tree.members.size() + 1;
    if (tree.initializer && tree.initializer->Family()) ++count;
    if (tree.instance_fields && tree.instance_fields->Family()) ++count;
    for (const auto& accessor : tree.definitions) {
      count += accessor.bodies[0].has_value() + accessor.bodies[1].has_value();
      member_gaps |= accessor.omissions[0].has_value() || accessor.omissions[1].has_value();
      for (const auto& body : accessor.bodies) member_gaps |= body && withheld(*body);
    }
    if (!script_host_operations) result.members.reserve(count);
    const auto append = [&](std::string_view text) {
      TreePrintSiteScope site(TreePrintSite::kTokenOutput);
      trace.failure.written_bytes=result.bytes;
      if (text.size() > std::numeric_limits<std::size_t>::max() - result.bytes) {throw Failure::kOutputLimit;}
      output << text;
      if (!output) throw Failure::kWrite;
      result.bytes += text.size();
    };
    const auto quoted = [&](std::u16string_view text) {
      const auto printed = WriteStringLiteral(text, output);
      if (const auto* bytes = std::get_if<std::size_t>(&printed)) {
        if (*bytes > std::numeric_limits<std::size_t>::max() - result.bytes) throw Failure::kOutputLimit;
        result.bytes += *bytes;
      }
      else {
        switch (std::get<EmitError>(printed)) {
          case EmitError::kOutputLimit: throw Failure::kOutputLimit;
          case EmitError::kWrite: throw Failure::kWrite;
          default: throw Failure::kInvalidLiteral;
        }
      }
    };
    const auto number = [&](std::size_t value) {
      std::array<char, std::numeric_limits<std::size_t>::digits10 + 1> buffer;
      const auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
      if (converted.ec != std::errc{}) throw Failure::kUnsupportedContext;
      append(std::string_view(buffer.data(), static_cast<std::size_t>(converted.ptr - buffer.data())));
    };
    std::vector<std::uint16_t> ordinals;
    const auto private_scope = ClassPrivatePrintScope(tree, ordinals);
    // The pinned Ark runtime exposes private field symbols in reflection.
    // Native private syntax preserves that ABI when compiled for Ark.
    result.arkts = private_scope.has_value();
    FamilyDestination destination{Strictness::kStrict, globals, FunctionFragment::kClassMember, {}, nullptr, parent};
    if (tree.sendable_needs_name) destination.sendable_class = &tree;
    const auto append_member = [&](const auto& printed) {
      result.bytes += printed.bytes;
      if (script_host_operations) script_host_operations->Merge(printed.host_operations);
    };
    const auto member = [&](const PreparedFamily& family, const ClassKeyWriter* key = nullptr) {
      auto printed = family.PrintDraft(destination, output,
          indent + 1, prepared, key, concurrent, private_scope ? &*private_scope : nullptr);
      if (const auto* failure = std::get_if<FamilyPrepareFailure>(&printed)) throw *failure;
      if (const auto* failure = std::get_if<TreePrintFailure>(&printed)) throw *failure;
      auto positions = std::get<PrintedFamilyDraft>(std::move(printed));
      for (const auto& body : positions.members) {
        result.incomplete |= body.incomplete;
        result.approximate |= body.approximate;
        result.arkts |= body.arkts;
        result.javascript_only |= body.javascript_only;
      }
      const auto offset = result.bytes;
      append_member(positions);
      if (!script_host_operations) result.members.push_back({offset, std::move(positions)});
    };
    // Computed-property NamedEvaluation preserves runtime class.name without
    // inventing an immutable class-name binding that shadows a mutable module
    // export read inside a method. The wrapper is never exposed to user code.
    // A class expression can follow return or another line-sensitive token.
    // Keep the gap comment on the same line as the expression it annotates.
    if (member_gaps) append("/* INCOMPLETE class: unrecovered members */ ");
    if (form == ClassPrintForm::kExpression) { append("({["); quoted(tree.name); append("]: class {\n"); }
    else if (form == ClassPrintForm::kNamedExpression || form == ClassPrintForm::kBareNamedExpression || form == ClassPrintForm::kDeclaration) {
      append(form == ClassPrintForm::kNamedExpression ? "(class " : "class ");
      WriteIdentifier(tree.name, append);
      append(" {\n");
    }
    else if (form == ClassPrintForm::kInferredExpression) append("class {\n");
    else append(" {\n");
    if(const auto failure=VerifySendableClass(tree,true)) {
      if(failure->kind==SendableError::kWorkLimit)throw Failure::kWorkLimit;
      throw FamilyPrepareFailure{FamilyPrepareError::kPlacement};
    }
    if(tree.sendable) {
      result.arkts=true;
      const auto lexical = [](const PreparedFamily& prepared) {
        const auto& capture = prepared.Family().root_capture;
        return capture && !capture->targets.empty();
      };
      if (lexical(*tree.constructor) || std::ranges::any_of(tree.members,
          [&](const auto& member) { return lexical(*member); })) {
        result.approximate = true;
        for (std::size_t level = 0; level <= indent; ++level) append("  ");
        append("/* APPROXIMATE: lexical capture assumes the enclosing scope is available "
               "to the Sendable class. Shared runtime behavior is unverified. */\n");
      }
      // Storage descriptions have no initializer. OH7's TS transform erases
      // these descriptions while retaining every constructor [[Set]]. Do not
      // enable --use-define-semantic when recompiling this output.
      // Static descriptors get their type on the actual definition emitted by
      // the initializer. Only instance storage is described separately here.
      for(std::size_t i=0;i<tree.sendable->fields.instance_count;++i) {
        for(std::size_t level=0;level<=indent;++level)append("  ");
        const auto& field=tree.sendable->fields.fields[i];
        const auto search=std::bit_width(tree.sendable->field_names.size())+1;
        const auto& key=*tree.sendable->FieldName(i);
        if(ClassifyMemberKey(key)==MemberKeySyntax::kIdentifier) {
          for(const auto unit:key){const char c=static_cast<char>(unit);append({&c,1});}
        } else {
          quoted(key);
        }
        append(": ");bool first=true;
        if(GenericSendableType(field.type)) {
          const auto found=std::lower_bound(tree.sendable_types.begin(),tree.sendable_types.end(),i,[](const auto& item,auto ordinal){return item.field<ordinal;});
          if(found==tree.sendable_types.end()||found->field!=i) {
            WriteErasedSendableGenericType(prepared, append);
          } else {
            const auto& family=tree.constructor->Family();const auto& body=family.members[family.root.value].tree;
            std::vector<NameId> path;path.reserve(found->depth);
            auto at=found->constructor;
            for(std::uint32_t n=0;n<found->depth;++n) {
              const auto& member=std::get<MemberExpr>(body.expressions[at.value].expression);
              path.push_back(std::get<NameId>(member.key));at=member.base;
            }
            const auto emit_name = [&](NameId name) {
              const auto& text = body.names[name.value];
              for (const auto unit : text) {
                const char character = static_cast<char>(unit);
                append({&character, 1});
              }
            };
            emit_name(body.symbols[found->imported.value].name);
            for(auto part=path.rbegin();part!=path.rend();++part){append(".");emit_name(*part);}
          }
          first=false;
        }
        WriteSendableReferenceType(field.type, first, prepared ? prepared->sendable_reference_alias : std::nullopt, append);
        WriteSendablePrimitiveTypes(field.type, first, append);
        append(";\n");
      }
    }
    const auto& constructor = tree.constructor->Family();
    const bool delayed = constructor.members[constructor.root.value].tree.delayed_instance_call.has_value();
    if (delayed && (!tree.instance_fields || tree.sendable || private_scope || tree.installed_methods))
      throw Failure::kUnsupportedContext;
    member(*tree.constructor);
    const auto omitted_header = [&](const ClassTreeContext& context, abc::EntityOffset failed) {
      // The creation occurrence owns placement, property key, callable kind and
      // function.length even when the body fails. Write keys in a line comment
      // with all line terminators escaped, including for quoted property names.
      const auto* defined = context.DefinedMember();
      append(" | ");
      if (context.Placement() == abc::ClassPlacement::kStatic) append("static ");
      if (IsAsyncCallable(context.Callable())) append("async ");
      if (IsGeneratorCallable(context.Callable())) append("*");
      if (context.MemberKind() == abc::ClassMethodKind::kGetter) append("get ");
      if (context.MemberKind() == abc::ClassMethodKind::kSetter) append("set ");
      if (defined && defined->computed_key) append("[computed]");
      else quoted(context.Name());
      append("; length "); number(context.Length());
      append("; method "); number(context.Target().value);
      append("; failed method "); number(failed.value);
    };
    const auto withheld_member = [&](const PreparedFamily& family, const ConditionalFrameBinding& proof) {
      const auto* context = family.ClassContext();
      if (!context || context->Target()!=proof.method) throw Failure::kUnsupportedContext;
      omitted_header(*context, proof.method);
      append("; input proof PC "); number(proof.join.value);
      const auto& members = family.Family();
      if (const auto pc = members.members[members.root.value].tree.close_frame_entry_access) {
        append("; module entry environment access PC "); number(pc->value);
      }
      append("\n");
      result.incomplete = true;
    };
    const auto omitted_member = [&](const ClassMemberOmission& omitted) {
      omitted_header(omitted.context, omitted.method);
      if (omitted.parent) {
        append("; parent "); number(omitted.parent->value);
        append("; creation PC "); number(omitted.creation_pc->value);
      }
      if (std::holds_alternative<CompletionError>(omitted.failure)) {
        append("; unresolved cleanup after iterator close");
      } else if (const auto pc = omitted.Pc()) {
        const auto* control = std::get_if<PhasedControlFailure>(&omitted.failure);
        if (control && control->rest_store_gap)
          append("; array rest store throws without iterator close at PC ");
        else if (std::holds_alternative<analysis::SemanticFailure>(omitted.failure))
          append("; unnormalized generator entry at PC ");
        else if (std::holds_alternative<CallPlanFailure>(omitted.failure))
          append("; unresolved call reference at PC ");
        else append(control ? "; control proof PC " : "; input proof PC ");
        number(pc->value);
      }
      append("\n"); result.incomplete = true;
    };
    std::size_t gap = 0;
    for (std::size_t i = 0; i < tree.members.size(); ++i) {
      if (!tree.members[i]) {
        const auto& omitted = tree.omissions[gap++];
        for (std::size_t level = 0; level <= indent; ++level) append("  ");
        append("// UNRECOVERED class member "); number(i);
        omitted_member(omitted);
        continue;
      }
      const auto& family = *tree.members[i];
      if (i >= tree.member_sites.size()) {
        // DraftPrepared has checked every installed template against its slot.
        if (!tree.installed_methods || withheld(family)) throw Failure::kUnsupportedContext;
        member(family);
        continue;
      }
      const auto* site = family.ClassCreation();
      if (!site || family.Identity() != tree.identity ||
          site->creator != tree.creation.creator ||
          site->pc != tree.creation.original_pc.value_or(tree.creation.pc) ||
          site->property != i)
        throw Failure::kUnsupportedContext;
      if (const auto* proof = withheld(family)) {
        for (std::size_t level = 0; level <= indent; ++level) append("  ");
        append("// UNRECOVERED class member "); number(i);
        withheld_member(family, *proof);
      } else member(family);
    }
    std::optional<DefinitionOrder> previous_definition;
    std::size_t installation = 0;
    const auto keys = parent ? std::get<ClassExpr>(parent->tree.expressions[parent->expression.value].expression).keys : ArgumentRange{};
    if (parent && (keys.first > parent->tree.arguments.size() ||
        keys.count > parent->tree.arguments.size() - keys.first)) throw Failure::kUnsupportedContext;
    std::uint32_t next_key = 0;
    std::size_t invoked_keys = 0;
    if (tree.installation_order &&
        (!tree.initializer ||
         tree.installation_order->initializer != tree.initializer->call ||
         tree.installation_order->definitions.size() != tree.definitions.size()))
      throw Failure::kUnsupportedContext;
    for (const auto& accessor : tree.definitions) {
      const bool ordered = tree.installation_order &&
          tree.installation_order->definitions[installation++] == accessor.site.definition;
      if ((tree.initializer && !ordered &&
           (!tree.class_self || !tree.class_self->certificate)) ||
          (previous_definition && *previous_definition >= accessor.site.order))
        throw Failure::kUnsupportedContext;
      previous_definition = accessor.site.order;
      // The creator owns one key per definition, independent of whether its
      // body survived. Never let an omitted key slide to the next method.
      const auto* computed = std::get_if<ComputedMemberKey>(&accessor.site.key);
      std::optional<ExprId> key_expression;
      const bool invoked = computed && !keys.count;
      if (computed) {
        if (!creator || !parent) throw Failure::kUnsupportedContext;
        if (invoked) {
          if (accessor.omissions[0] || accessor.omissions[1] ||
              accessor.bodies[0].has_value() == accessor.bodies[1].has_value()) throw Failure::kUnsupportedContext;
          key_expression = creator->AccessorCallKey(tree, accessor.site, parent->expression, invoked_keys++);
        }
        else {
          if (next_key == keys.count) throw Failure::kUnsupportedContext;
          key_expression = parent->tree.arguments[keys.first + next_key++];
        }
      }
      bool emitted_key = false;
      const auto emit_member = [&](const PreparedFamily& family, abc::ClassMethodKind kind) {
        const auto* site = family.DefinedMemberCreation();
        if (!site || family.Identity() != tree.identity || site->function.creator != tree.creation.creator ||
            !site->AtOperation(accessor.site.definition) || site->kind != kind ||
            site->placement != (accessor.site.prototype ? abc::ClassPlacement::kPrototype : abc::ClassPlacement::kStatic))
          throw Failure::kUnsupportedContext;
        if (!computed) { member(family); return; }
        if (emitted_key) throw Failure::kUnsupportedContext;
        emitted_key = true;
        struct KeyContext { TreePrinter& creator; ExprId expression; std::size_t member_offset; bool invoked; };
        KeyContext context{*creator, *key_expression, result.bytes, invoked};
        const ClassKeyWriter writer{computed->use, &context,
            [](void* data, std::size_t offset) {
              const auto& key = *static_cast<const KeyContext*>(data);
              return key.creator.PrintClassKey(key.expression, key.member_offset + offset, key.invoked);
            }};
        member(family, &writer);
      };
      const auto methods = accessor.site.Methods();
      for (std::size_t i = 0; i < methods.size(); ++i) {
        if (accessor.bodies[i]) {
          if (const auto* proof = withheld(*accessor.bodies[i])) {
            for (std::size_t level = 0; level <= indent; ++level) append("  ");
            append("// UNRECOVERED class definition "); number(accessor.site.definition.value);
            append("; slot "); number(i);
            withheld_member(*accessor.bodies[i], *proof);
          } else emit_member(*accessor.bodies[i], methods[i].kind);
        } else if (accessor.omissions[i]) {
          for (std::size_t level = 0; level <= indent; ++level) append("  ");
          append("// UNRECOVERED class definition "); number(accessor.site.definition.value);
          append("; slot "); number(i);
          omitted_member(*accessor.omissions[i]);
        }
      }
      if (key_expression && !emitted_key) {
        if (invoked || !result.incomplete) throw Failure::kUnsupportedContext;
        for (std::size_t level = 0; level <= indent; ++level) append("  ");
        append("// UNRECOVERED computed key (not executed): ");
        append(creator->ClassKeyComment(*key_expression, result.bytes));
        append("\n");
      }
    }
    if (next_key != keys.count) throw Failure::kUnsupportedContext;
    const auto fields = [&](const ClassFieldBody& body, bool instance) {
      const auto* site = body.context.CreationSite();
      const auto kind = instance ? ClassInitializerKind::kInstance : ClassInitializerKind::kStatic;
      const auto* static_types = instance ? nullptr : tree.sendable.get();
      const auto& initializer = body.context.InitializerSite();
      if (!site || body.Tree().identity != tree.identity || body.Tree().method != site->target ||
          site->creator != tree.creation.creator || body.context.Callable() != CallableKind::kMethod ||
          !initializer || initializer->kind != kind)
        throw Failure::kUnsupportedContext;
      if (initializer->private_class && !private_scope)
        throw Failure::kUnsupportedContext;
      const auto globals_check = VerifyTreeGlobals(body.Tree(), globals);
      const auto* checked = std::get_if<TreeGlobals>(&globals_check);
      if (!checked) {
        const auto error = std::get<TreeGlobalError>(globals_check);
        if (error == TreeGlobalError::kResourceLimit) throw Failure::kResourceLimit;
        if (error == TreeGlobalError::kWorkLimit) throw Failure::kWorkLimit;
        throw Failure::kUnsupportedContext;
      }
      const bool defer = instance && delayed;
      if (defer) {
        // The prefix proof forbids escape of this. Declare only plain,
        // static-name public data slots on the fresh receiver. No getter,
        // computed key or initializer may observe the predeclared slots.
        // The private method retains the initializer's own lexical scope.
        const auto& fields = body.Tree();
        if ((body.Family() && body.Family()->members.size() != 1) || fields.self || fields.class_scope) throw Failure::kUnsupportedContext;
        std::vector<bool> receivers(fields.expressions.size());
        for (const auto& expression : fields.expressions) {
          const auto* field = std::get_if<FieldDefinitionExpr>(&expression.expression);
          if (!field) continue;
          const auto* key = std::get_if<NameId>(&field->key);
          if (!key || !std::holds_alternative<ThisExpr>(fields.expressions[field->receiver.value].expression))
            throw Failure::kUnsupportedContext;
          receivers[field->receiver.value] = true;
          for (std::size_t i = 0; i <= indent; ++i) append("  ");
          append("["); quoted(fields.names[key->value]); append("];\n");
        }
        for (std::size_t i = 0; i < fields.expressions.size(); ++i)
          if (std::holds_alternative<ThisExpr>(fields.expressions[i].expression) && !receivers[i])
            throw Failure::kUnsupportedContext;
        for (std::size_t i = 0; i <= indent; ++i) append("  ");
        // This helper has the same private-method syntax as installed methods.
        // Permit Ark re-emission only for the matching module destination.
        if (globals && globals->module_enclosure &&
            globals->family_destination == FamilySourceDestination::kArkTsModule &&
            globals->module_enclosure->Identity() == tree.identity &&
            tree.identity.contract == SourceContract::kLanguageSourceV10) {
          append("/* APPROXIMATE: the synthetic private initializer can change reflection on Ark. */ ");
          result.arkts = true;
        } else result.javascript_only = true;
        append("#initializeFields() {\n");
        result.approximate = true;
      }
      if (const auto* family = body.Family()) {
        if (const auto* captures = body.Captures()) {
          if (!parent) throw Failure::kUnsupportedContext;
          const auto verified = VerifyClassCaptureDestination(*captures, body.Tree(), *parent, body.context);
          if (const auto* error = std::get_if<CaptureTreeError>(&verified)) {
            if (*error == CaptureTreeError::kResourceLimit) throw Failure::kResourceLimit;
            if (*error == CaptureTreeError::kWorkLimit) throw Failure::kWorkLimit;
            throw Failure::kUnsupportedContext;
          }
        }
        auto positions = TreePrinter(*family, output,
            nullptr, globals, prepared, nullptr, concurrent,
            initializer->private_class && private_scope ? &*private_scope : nullptr).DelayedFields(defer).Draft(
                indent + 1 + defer, false, {}, false, true, instance, body.Captures() != nullptr, static_types);
        const auto offset = result.bytes;
        append_member(positions);
        for (const auto& member : positions.members) {
          result.incomplete |= member.incomplete;
          result.approximate |= member.approximate;
          result.arkts |= member.arkts;
          result.javascript_only |= member.javascript_only;
        }
        if (!script_host_operations) result.members.push_back({offset, std::move(positions)});
      } else {
        const auto& single = std::get<ClassFieldBody::Body>(body.source);
        // Static fields and capturing instance fields are in the enclosing
        // name inventory. Borrow its variable projection and capture names.
        const auto* field_names = instance && !body.Captures() ? nullptr : prepared;
        auto printed = PrintFields(single.tree, output,
            indent + 1 + defer, globals, single.record, single.flow.original.get(), instance,
            body.Captures(), parent, &body.context, static_types, field_names, concurrent,
            initializer->private_class && private_scope ? &*private_scope : nullptr, defer);
        if (const auto* error = std::get_if<TreePrintFailure>(&printed)) throw *error;
        auto positions = std::get<PrintedFunction>(std::move(printed));
        positions.enclosing_offset = result.bytes;
        append_member(positions);
        result.approximate |= positions.approximate;
        result.arkts |= positions.arkts;
        result.javascript_only |= positions.javascript_only;
        if (!script_host_operations) {
          auto& destination = instance ? result.instance_fields : result.initializer;
          destination = std::move(positions);
        }
      }
      if (defer) {
        for (std::size_t i = 0; i <= indent; ++i) append("  ");
        append("}\n");
      }
    };
    if (tree.initializer) fields(*tree.initializer, false);
    if (tree.instance_fields) {
      if (tree.instance_fields->site.creation != tree.operation || !tree.constructor)
        throw Failure::kUnsupportedContext;
      fields(*tree.instance_fields, true);
    }
    for (std::size_t i = 0; i < indent; ++i) append("  ");
    append("}");
    if (form == ClassPrintForm::kExpression) { append("})["); quoted(tree.name); append("]"); }
    else if (form == ClassPrintForm::kNamedExpression) append(")");
    return result;
  } catch (const TreePrintFailure& failure) { return failure; }
    catch (Failure failure) { return trace.Capture(failure); }
    catch (const FamilyPrepareFailure& failure) { trace.Propagate();return failure; }
    catch (const std::bad_alloc&) { return trace.Capture(Failure::kResourceLimit); }
    catch (const std::length_error&) { return trace.Capture(Failure::kResourceLimit); }
    catch (const std::ios_base::failure&) { return Failure::kWrite; }
}
}  // namespace
std::variant<PrintedClassTree, TreePrintFailure, FamilyPrepareFailure> PrintClassTree(
    const ClassTree& tree, std::ostream& output, const GlobalScope* globals, std::size_t indent) {
  TreePrintTrace trace;trace.failure.site=TreePrintSite::kClassNamePlanning;trace.failure.location.method=tree.creation.target;
  auto planned = PlanPrintedClassNames(tree, globals);
  if (const auto* error = std::get_if<TreeStructureError>(&planned)) {
    trace.failure.cause = *error;
    if (*error == TreeStructureError::kResourceLimit) return trace.Capture(TreePrintError::kResourceLimit);
    if (*error == TreeStructureError::kWorkLimit) return trace.Capture(TreePrintError::kWorkLimit);
    return trace.Capture(TreePrintError::kUnsupportedContext);
  }
  const auto& names = std::get<ClassNames>(planned);
  if (names.sendable_storage_namespace || names.sendable_reference_alias) return TreePrintError::kUnsupportedContext;
  const auto name = names.Lookup(tree);
  auto result = PrintClassPart(tree, output, globals, indent,
      name.named ? ClassPrintForm::kNamedExpression : ClassPrintForm::kExpression, nullptr, &names);
  return result;
}
}  // namespace abcd::source
