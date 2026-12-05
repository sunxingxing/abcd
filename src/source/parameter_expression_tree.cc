#include <ranges>
#include <tuple>
#include "parameter_expression_tree.h"

#include <bit>

#include "array_initialization.h"
#include "default_signature.h"
#include "module_aliases.h"
#include "recovery_scratch.h"
#include "tree_checks.h"
#include "tree_flow.h"
namespace abcd::source {
namespace {
using namespace analysis;
void Need(bool ok) { RequireTree(ok, TreeStructureError::kOwnership); }
template <class T>
void Need(const std::optional<T>& v) {
  Need(v.has_value());
}
template <class T>
void Need(const std::shared_ptr<T>& v) {
  Need(static_cast<bool>(v));
}
template <class T, class E>
void Result(const std::variant<T, E>& value, E resource, E work) {
  if (const auto* e = std::get_if<E>(&value))
    throw *e == resource ? TreeStructureError::kResourceLimit
    : *e == work         ? TreeStructureError::kWorkLimit
                         : TreeStructureError::kOwnership;
}
TreeLiteral Literal(const ValueOperand& v) {
  if (const auto* n = std::get_if<analysis::IntegerLiteral>(&v))
    return IntegerLiteral{n->value};
  if (const auto* n = std::get_if<Float64Bits>(&v))
    return NumberLiteral{n->value};
  const auto* s = std::get_if<SpecialValue>(&v);
  Need(s);
  switch (*s) {
    case SpecialValue::kUndefined:
      return UndefinedLiteral{};
    case SpecialValue::kNull:
      return NullLiteral{};
    case SpecialValue::kTrue:
      return BooleanLiteral{true};
    case SpecialValue::kFalse:
      return BooleanLiteral{false};
    default:
      Need(false);
      return UndefinedLiteral{};
  }
}
bool SameLiteral(const TreeLiteral& actual, const TreeLiteral& expected) {
  if (actual.index() != expected.index()) return false;
  return std::visit(
      [&](const auto& a) {
        using T = std::decay_t<decltype(a)>;
        const auto& b = std::get<T>(expected);
        if constexpr (requires { a.value; })
          return a.value == b.value;
        else if constexpr (requires { a.bits; })
          return a.bits == b.bits;
        else
          return true;
      },
      actual);
}
bool SameLiteral(const TreeExpression& node, const ValueOperand& v) {
  const auto* actual = std::get_if<TreeLiteral>(&node);
  return actual && SameLiteral(*actual, Literal(v));
}
TreeExpression ParameterEntryRead(const FunctionTree& tree, const ValueProgram& graph, ValueId value) {
  Need(value.value < graph.values.size());
  const auto* entry = std::get_if<EntryDefinition>(&graph.values[value.value].origin);
  Need(entry != nullptr);
  if (const auto* formal = std::get_if<ParameterEntry>(entry)) {
    Need(formal->index < tree.parameters.size());
    return SymbolExpr{tree.parameters[formal->index].symbol};
  }
  if (std::holds_alternative<CallableEntry>(*entry)) {
    Need(tree.self && tree.self_form == SelfForm::kCreationBinding &&
        ParameterCallableInput(graph.values[value.value]));
    return SymbolExpr{*tree.self};
  }
  Need(!IsArrowCallable(tree.callable));
  if (std::holds_alternative<ReceiverEntry>(*entry)) {
    Need(tree.callable != CallableKind::kDerivedConstructor);
    return ThisExpr{tree.owner};
  }
  Need(std::holds_alternative<NewTargetEntry>(*entry) && NativeNewTarget(tree.identity.contract));
  return NewTargetExpr{tree.owner};
}
void CheckParameterEntryRead(const FunctionTree& tree, const ValueProgram& graph,
    ValueId value, const TreeExpression& syntax) {
  const auto expected = ParameterEntryRead(tree, graph, value);
  if (const auto* symbol = std::get_if<SymbolExpr>(&expected)) {
    const auto* actual = std::get_if<SymbolExpr>(&syntax);
    Need(actual && actual->symbol == symbol->symbol && actual->loading == symbol->loading &&
         actual->domain == symbol->domain);
  } else if (std::holds_alternative<ThisExpr>(expected)) {
    const auto* actual = std::get_if<ThisExpr>(&syntax);
    Need(actual && actual->owner == tree.owner);
  } else {
    const auto* actual = std::get_if<NewTargetExpr>(&syntax);
    Need(actual && actual->owner == tree.owner && actual->form == NewTargetForm::kAbiEntry);
  }
}
TreeUnary Unary(UnaryOperator u) {
  switch (u) {
    case UnaryOperator::kNegate:
      return TreeUnary::kNegate;
    case UnaryOperator::kBitNot:
      return TreeUnary::kBitNot;
    case UnaryOperator::kToNumber:
      return TreeUnary::kPlus;
    case UnaryOperator::kLogicalNot:
      return TreeUnary::kNot;
    case UnaryOperator::kTypeOf:
      return TreeUnary::kTypeof;
    default:
      Need(false);
      return TreeUnary::kNot;
  }
}
template <class T>
void Reserve(std::vector<T>& v, std::size_t count, TreeCheckBudget& q) {
  if (count <= v.capacity()) return;
  Need(v.capacity() <= SIZE_MAX / 2);
  count = std::max(count, v.capacity() * 2);
  q.Admit(count, sizeof(T));
  q.Step(v.size());
  v.reserve(count);
  q.Admit(v.capacity() - count, sizeof(T));
}
}  // namespace
class ParameterTreeBuilder {
  const DefaultBody& body;
  FunctionTree& tree;
  const DefaultSignatureContext& context;
  TreeCheckBudget& q;
  std::shared_ptr<ParameterExpressionSource> source;
  std::vector<std::optional<ExprId>> values;
  std::vector<std::optional<std::uint32_t>> formals;
  std::vector<ModuleEvaluation> modules;
  std::vector<std::pair<ModuleSymbol, SymbolId>> aliases;
  ExprId Add(TreeExpression expression, OriginId origin) {
    Need(tree.expressions.size() < UINT32_MAX);
    Reserve(tree.expressions, tree.expressions.size() + 1, q);
    ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(expression), {origin.value}});
    return id;
  }
  ExprId Operand(const ValueOperand& operand, OriginId origin) {
    if (const auto* v = std::get_if<ValueId>(&operand)) {
      Need(v->value < values.size());
      if (values[v->value]) return *values[v->value];
      if (!formals[v->value]) {
        const auto& graph = source->Input();
        Need(ParameterReceiverInput(graph.values[v->value]) || source->Certificate().callable_entry == *v);
        return Add(ParameterEntryRead(tree, graph, *v), origin);
      }
      Need(*formals[v->value] < tree.parameters.size());
      return Add(SymbolExpr{tree.parameters[*formals[v->value]].symbol}, origin);
    }
    return Add(Literal(operand), origin);
  }
  NameId Name(OpId op) {
    Need(context.constants && op.value < context.constants->operations.size());
    const auto* name =
        std::get_if<NameId>(&context.constants->operations[op.value]);
    Need(name && name->value < tree.names.size());
    q.Admit(tree.names[name->value].size() + 1, sizeof(char16_t));
    source->names_[op.value] = tree.names[name->value];
    return *name;
  }

  const AggregateConstant& Buffer(OpId operation, AggregateKind kind) {
    Need(context.constants && operation.value < context.constants->operations.size());
    const auto& constants = *context.constants;
    const auto* buffer = std::get_if<AggregateConstant>(&constants.operations[operation.value]);
    Need(buffer && buffer->kind == kind && buffer->first <= constants.properties.size() &&
        buffer->count <= constants.properties.size() - buffer->first);
    Reserve(source->buffers_, source->buffers_.size() + 1, q);
    source->buffers_.push_back({operation, 0});
    return *buffer;
  }

  TreeExpression ObjectLiteral(OpId operation, OriginId origin, bool buffered) {
    const auto fields = source->Certificate().LiteralDefinitions(operation);
    if (!buffered && fields.empty()) return EmptyObjectExpr{};
    const auto start = tree.properties.size();
    const auto* buffer = buffered ? &Buffer(operation, AggregateKind::kObject) : nullptr;
    const auto prefix = buffer ? buffer->count : 0;
    const auto count = static_cast<std::size_t>(prefix) + fields.size();
    Need(start <= UINT32_MAX && count <= UINT32_MAX - start);
    Reserve(tree.properties, start + count, q);
    for (std::uint32_t i = 0; i < prefix; ++i) {
      q.Step();
      const auto& entry = context.constants->properties[buffer->first + i];
      const auto* literal = std::get_if<TreeLiteral>(&entry.value);
      Need(literal && entry.key.value < tree.names.size());
      tree.properties.push_back({entry.key, Add(*literal, origin), {origin.value}});
    }
    if (!fields.empty() && source->fields_.empty())
      q.Array(source->fields_, source->Input().ops.size());
    for (const auto& field : fields) {
      q.Step();
      source->fields_[field.definition.value] = PropertyId{static_cast<std::uint32_t>(tree.properties.size())};
      tree.properties.emplace_back();
    }
    return ObjectExpr{{static_cast<std::uint32_t>(start), static_cast<std::uint32_t>(count)},
                      AggregateKind::kObject, prefix};
  }

  TreeExpression ArrayLiteral(OpId operation, OriginId origin, bool buffered) {
    const auto definitions = source->Certificate().LiteralDefinitions(operation);
    if (!buffered && definitions.empty()) return EmptyArrayExpr{};
    const auto* buffer = buffered ? &Buffer(operation, AggregateKind::kArray) : nullptr;
    const auto prefix = buffer ? buffer->count : 0;
    const auto count = static_cast<std::size_t>(prefix) + definitions.size();
    Need(tree.arguments.size() <= UINT32_MAX && count <= UINT32_MAX - tree.arguments.size());
    const ArgumentRange elements{static_cast<std::uint32_t>(tree.arguments.size()),
                                 static_cast<std::uint32_t>(count)};
    Reserve(tree.arguments, tree.arguments.size() + count, q);
    for (std::uint32_t i = 0; i < prefix; ++i) {
      q.Step();
      const auto* value = std::get_if<TreeLiteral>(&context.constants->properties[buffer->first + i].value);
      Need(value);
      const auto child = Add(*value, origin);
      tree.arguments.push_back(Add(ArrayElement{ArrayValueElement{child}}, origin));
    }
    const auto& graph = source->Input();
    ArrayCursor cursor{{}, prefix};
    for (const auto& definition : definitions) {
      q.Step();
      const auto step = IndexedArrayElement(graph, definition.definition, cursor);
      const auto* element = std::get_if<ArrayInitializationStep>(&step);
      Need(element != nullptr);
      cursor = element->after;
      const auto id = Add(ArrayElement{ArrayElision{}}, graph.ops[definition.definition.value].origin);
      source->operations_[definition.definition.value] = id;
      tree.arguments.push_back(id);
    }
    return ArrayExpr{elements, prefix};
  }

  void RetainBuffers() {
    if (source->buffers_.empty()) return;
    const auto& constants = *context.constants;
    const auto range = [&](const ParameterBufferUse& use) {
      const auto& buffer = std::get<AggregateConstant>(constants.operations[use.operation.value]);
      return std::tuple{buffer.first, buffer.count, buffer.kind};
    };
    // The resolver interns property ranges by pool slot and kind. Keep one
    // immutable value sequence per resolved range after that arena is released.
    std::sort(source->buffers_.begin(), source->buffers_.end(), [&](const auto& a, const auto& b) {
      q.Step(); return range(a) < range(b);
    });
    std::optional<std::tuple<std::uint32_t, std::uint32_t, AggregateKind>> previous;
    for (auto& use : source->buffers_) {
      q.Step();
      const auto current = range(use);
      if (current != previous) {
        previous = current;
        const auto [first, count, kind] = current;
        Reserve(source->buffer_data_, source->buffer_data_.size() + 1, q);
        auto& buffer = source->buffer_data_.emplace_back(ParameterBufferData{{first, count}, {}, {}});
        Reserve(buffer.values, count, q);
        if (kind == AggregateKind::kObject) Reserve(buffer.keys, count, q);
        for (std::uint32_t i = 0; i < count; ++i) {
          q.Step();
          const auto& property = constants.properties[first + i];
          if (kind == AggregateKind::kObject) {
            Need(property.key.value < tree.names.size());
            const auto& key = tree.names[property.key.value];
            q.Step(key.size());
            q.Admit(key.size() + 1, sizeof(char16_t));
            const auto& saved = buffer.keys.emplace_back(key);
            q.Admit(saved.capacity() - key.size(), sizeof(char16_t));
          }
          const auto& value = std::get<TreeLiteral>(property.value);
          if (const auto* id = std::get_if<TextId>(&value)) {
            Need(id->value < tree.texts.size());
            const auto& text = tree.texts[id->value];
            q.Step(text.size()); q.Admit(text.size() + 1, sizeof(char16_t));
            const auto& saved = buffer.values.emplace_back(std::in_place_type<std::u16string>, text);
            q.Admit(std::get<std::u16string>(saved).capacity() - text.size(), sizeof(char16_t));
          } else buffer.values.emplace_back(value);
        }
      }
      use.buffer = static_cast<std::uint32_t>(source->buffer_data_.size() - 1);
    }
    std::sort(source->buffers_.begin(), source->buffers_.end(), [&](const auto& a, const auto& b) {
      q.Step(); return a.operation < b.operation;
    });
  }

 public:
  ParameterTreeBuilder(const DefaultBody& b, FunctionTree& t,
                       const DefaultSignatureContext& c, TreeCheckBudget& quota)
      : body(b), tree(t), context(c), q(quota) {}
  void Run() {
    Need(body.Expressions() && body.CellParameterOriginal() &&
         !tree.parameter_expressions && tree.signature.empty());
    q.Admit(1, sizeof(ParameterExpressionSource));
    source = std::shared_ptr<ParameterExpressionSource>(
        new ParameterExpressionSource,
        std::default_delete<ParameterExpressionSource>{},
        RecoveryAllocator<ParameterExpressionSource>{q});
    source->input_ = body.ExpressionInput();
    Need(source->input_ && source->input_->graph == body.CellParameterOriginal());
    const auto& g = source->Input();
    const auto& c = source->Certificate();
    auto parameter = BuildParameterPlan(g, c.formals, q.Remaining());
    Result(parameter, ParameterPlanError::kResourceLimit,
           ParameterPlanError::kWorkLimit);
    const auto& p = std::get<ParameterPlan>(parameter);
    q.Admit(p.allocated_bytes, 1);
    q.Step(p.work);
    auto verified = VerifyParameterExpressions(g, p, c, q.Remaining());
    if (const auto* e = std::get_if<ParameterExpressionFailure>(&verified))
      throw e->kind == ParameterExpressionError::kResourceLimit
          ? TreeStructureError::kResourceLimit
      : e->kind == ParameterExpressionError::kWorkLimit
          ? TreeStructureError::kWorkLimit
          : TreeStructureError::kOwnership;
    const auto cost = std::get<ParameterExpressionCost>(verified);
    q.Admit(cost.allocated_bytes, 1);
    q.Step(cost.work);
    q.Array(source->operations_, g.ops.size());
    q.Array(source->roots_, tree.parameters.size());
    q.Array(source->names_, g.ops.size());
    q.Array(source->bindings_, g.ops.size());
    q.Array(values, g.values.size());
    q.Array(formals, g.values.size());
    for (std::uint32_t i = 0; i < p.formals.size(); ++i) {
      q.Step();
      if (p.formals[i].entry) formals[p.formals[i].entry->value] = i;
    }
    for (const auto& d : c.defaults) {
      q.Step();
      if (d.merged) formals[d.merged->value] = d.parameter;
    }
    std::vector<std::optional<SymbolId>> captures;
    if (!body.SignatureCaptures().empty()) {
      auto flow = VerifyTreeFlow(body.Graph(), context.control,
                                 context.evaluation, tree, q.Remaining());
      Result(flow, TreeFlowError::kResourceLimit, TreeFlowError::kWorkLimit);
      const auto& f = std::get<TreeFlow>(flow);
      q.Admit(f.allocated_bytes, 1);
      q.Step(f.work);
      q.Array(captures, g.ops.size());
      for (const auto& s : body.SignatureCaptures()) {
        q.Step();
        Need(context.evaluation.cells);
        const auto cell = FindCell(context.evaluation.cells->cells, s.storage);
        Need(cell && cell->value < f.cells.size() && f.cells[cell->value]);
        captures[s.read.value] = f.cells[cell->value];
      }
    }
    if (context.modules) {
      q.Array(modules, context.modules->signature_evaluations.size());
      std::copy(context.modules->signature_evaluations.begin(),
                context.modules->signature_evaluations.end(), modules.begin());
      std::sort(modules.begin(), modules.end(),
                [&](const auto& a, const auto& b) {
                  q.Step();
                  return a.pair.read < b.pair.read;
                });
    }
    q.Array(aliases, tree.modules.size());
    for (std::size_t i = 0; i < aliases.size(); ++i) {
      q.Step();
      aliases[i] = {tree.modules[i].target, tree.modules[i].symbol};
    }
    std::sort(aliases.begin(), aliases.end(),
              [&](const auto& a, const auto& b) {
                q.Step();
                return a.first < b.first;
              });
    // Already ordered original events are a topological expression schedule. No
    // recursive subtree copying: a result has one value consumer (guards
    // apart).
    for (const auto& e : c.events) {
      q.Step();
      const auto& op = g.ops[e.operation.value];
      const auto& d =
          c.defaults[std::lower_bound(c.defaults.begin(),
                                          c.defaults.end(), e.parameter,
                                          [&](const auto& a, auto p) {
                                            q.Step();
                                            return a.parameter < p;
                                          }) -
                         c.defaults.begin()];
      if (d.IsTest(e.operation) || d.IsCellCommit(e.operation) ||
          std::holds_alternative<ValueJump>(op.operation))
        continue;
      const auto use = [&](std::uint32_t n) -> const ValueOperand& {
        Need(n < op.use_count);
        return g.uses[op.first_use.value + n].operand;
      };
      if (std::holds_alternative<ValueGuard>(op.operation)) {
        const auto* value = std::get_if<ValueId>(&use(0));
        Need(value && values[value->value]);
        source->operations_[e.operation.value] = values[value->value];
        continue;
      }
      if (std::holds_alternative<ValueOwnWrite>(op.operation)) {
        Need(e.operation.value < source->fields_.size() && source->fields_[e.operation.value]);
        const auto field = *source->fields_[e.operation.value];
        tree.properties[field.value] = {Name(e.operation), Operand(use(1), op.origin), {op.origin.value}};
        continue;
      }
      if (std::holds_alternative<ValueIndexedWrite>(op.operation)) {
        const auto element = source->operations_[e.operation.value];
        Need(element);
        const auto value = Operand(use(1), op.origin);
        std::get<ArrayElement>(tree.expressions[element->value].expression).element = ArrayValueElement{value};
        continue;
      }
      TreeExpression node;
      if (std::holds_alternative<ValueCopy>(op.operation)) {
        source->operations_[e.operation.value] = Operand(use(0), op.origin);
        Need(op.result);
        values[op.result->value] = source->operations_[e.operation.value];
        continue;
      } else if (std::holds_alternative<ValueString>(op.operation)) {
        Need(context.constants);
        const auto* text = std::get_if<TextId>(
            &context.constants->operations[e.operation.value]);
        Need(text && text->value < tree.texts.size());
        node = TreeLiteral{*text};
        q.Admit(tree.texts[text->value].size() + 1, sizeof(char16_t));
        source->names_[e.operation.value] = tree.texts[text->value];
      } else if (const auto* read = std::get_if<ValueNamedRead>(&op.operation))
        node = MemberExpr{Operand(use(0), op.origin), Name(e.operation),
                          read->lookup};
      else if (std::holds_alternative<ValuePropertyRead>(op.operation))
        node = MemberExpr{Operand(use(0), op.origin),
                          ComputedKey{Operand(use(1), op.origin)}};
      else if (const auto* unary = std::get_if<ValueUnary>(&op.operation))
        node = UnaryExpr{Unary(unary->op), Operand(use(0), op.origin)};
      else if (const auto* binary = std::get_if<ValueBinary>(&op.operation))
        node = BinaryExpr{binary->op, Operand(use(0), op.origin),
                          Operand(use(1), op.origin)};
      else if (std::holds_alternative<ValueGlobalRead>(op.operation))
        node = GlobalNameExpr{Name(e.operation)};
      else if (std::holds_alternative<ValueGlobalObject>(op.operation))
        node = RealmObjectExpr{};
      else if (const auto* object = std::get_if<ValueObjectAllocation>(&op.operation)) {
        node = ObjectLiteral(e.operation, op.origin, object->literal.has_value());
      } else if (const auto* array = std::get_if<ValueArrayAllocation>(&op.operation)) {
        node = ArrayLiteral(e.operation, op.origin, array->literal.has_value());
      } else if (const auto* module =
                   std::get_if<ValueModuleRead>(&op.operation)) {
        Need(context.modules);
        const auto binding =
            std::lower_bound(modules.begin(), modules.end(), e.operation,
                             [&](const auto& m, auto op) {
                               q.Step();
                               return m.pair.read < op;
                             });
        Need(binding != modules.end() && binding->pair.read == e.operation);
        const auto symbol =
            std::lower_bound(aliases.begin(), aliases.end(), binding->target,
                             [&](const auto& m, auto target) {
                               q.Step();
                               return m.first < target;
                             });
        Need(symbol != aliases.end() && symbol->first == binding->target);
        source->bindings_[e.operation.value] = symbol->second;
        node = SymbolExpr{symbol->second, module->loading, module->domain};
      } else if (std::holds_alternative<ValueLexicalLoad>(op.operation)) {
        if (!c.cell_reads.empty() && c.cell_reads[e.operation.value])
          node = ParameterEntryRead(tree, g, *c.cell_reads[e.operation.value]);
        else {
          Need(e.operation.value < captures.size() && captures[e.operation.value]);
          source->bindings_[e.operation.value] = captures[e.operation.value];
          node = SymbolExpr{*captures[e.operation.value]};
        }
      } else if (const auto* invoke = std::get_if<ValueInvoke>(&op.operation)) {
        // The member callee is the read's own MemberExpr; its base already
        // owns the receiver occurrence (verified by the proof).
        const bool member = invoke->receiver == InvokeReceiver::kExplicit;
        const auto callee = Operand(use(0), op.origin);
        if (member) Need(std::holds_alternative<MemberExpr>(tree.expressions[callee.value].expression));
        const auto prefix = member ? 2U : 1U;
        Need(op.use_count == prefix + invoke->arguments);
        std::vector<ExprId> arguments;
        for (auto n = prefix; n < op.use_count; ++n) { q.Step(); arguments.push_back(Operand(use(n), op.origin)); }
        Reserve(tree.arguments, tree.arguments.size() + arguments.size(), q);
        const ArgumentRange range{static_cast<std::uint32_t>(tree.arguments.size()), invoke->arguments};
        tree.arguments.insert(tree.arguments.end(), arguments.begin(), arguments.end());
        node = CallExpr{callee, range, member ? CallReference::kMember : CallReference::kValue};
      } else if (const auto* construct = std::get_if<ValueConstruct>(&op.operation)) {
        const auto callee = Operand(use(0), op.origin);
        Need(op.use_count == 1 + construct->arguments);
        std::vector<ExprId> arguments;
        for (std::uint32_t n = 1; n < op.use_count; ++n) { q.Step(); arguments.push_back(Operand(use(n), op.origin)); }
        Reserve(tree.arguments, tree.arguments.size() + arguments.size(), q);
        const ArgumentRange range{static_cast<std::uint32_t>(tree.arguments.size()), construct->arguments};
        tree.arguments.insert(tree.arguments.end(), arguments.begin(), arguments.end());
        node = ConstructExpr{callee, range};
      } else {
        Need(false);
      }
      const auto id = Add(std::move(node), op.origin);
      source->operations_[e.operation.value] = id;
      Need(op.result);
      values[op.result->value] = id;
    }
    for (const auto& d : c.defaults) {
      q.Step();
      if (d.input)
        source->roots_[d.parameter] =
            Operand(d.fallback, g.ops[d.branch.value].origin);
      else {
        Need(source->operations_[d.initializer.value]);
        source->roots_[d.parameter] = source->operations_[d.initializer.value];
      }
      tree.parameters[d.parameter].initializer = source->roots_[d.parameter];
    }
    Reserve(tree.signature, c.events.size(), q);
    for (const auto& e : c.events) {
      q.Step();
      tree.signature.push_back({e.operation,
                                {e.parameter},
                                {g.ops[e.operation.value].origin.value}});
    }
    RetainBuffers();
    tree.parameter_expressions = std::move(source);
    VerifyParameterExpressionTree(tree, q);
  }
};
void BuildParameterExpressionSignature(const DefaultBody& b, FunctionTree& t,
                                       const DefaultSignatureContext& c,
                                       TreeCheckBudget& q) {
  ParameterTreeBuilder{b, t, c, q}.Run();
}
static void VerifyParameterExpressionTree(const FunctionTree& tree, TreeCheckBudget& q,
                                          const ExpressionConstants* constants) {
  Need(tree.parameter_expressions);
  Need(tree.strictness == Strictness::kStrict &&
       !IsAsyncCallable(tree.callable) && !IsGeneratorCallable(tree.callable));
  const auto& s = *tree.parameter_expressions;
  const auto& g = s.Input();
  const auto& c = s.Certificate();
  Need(tree.value_revision.value == g.revision.value + 1 &&
       tree.cfg_revision.value == g.cfg_revision.value + 1 &&
       tree.parameters.size() == c.formals);
  auto parameters = BuildParameterPlan(g, c.formals, q.Remaining());
  Result(parameters, ParameterPlanError::kResourceLimit,
         ParameterPlanError::kWorkLimit);
  const auto& p = std::get<ParameterPlan>(parameters);
  q.Admit(p.allocated_bytes, 1);
  q.Step(p.work);
  auto raw = VerifyParameterExpressions(g, p, c, q.Remaining());
  if (auto* e = std::get_if<ParameterExpressionFailure>(&raw))
    throw e->kind == ParameterExpressionError::kResourceLimit
        ? TreeStructureError::kResourceLimit
    : e->kind == ParameterExpressionError::kWorkLimit
        ? TreeStructureError::kWorkLimit
        : TreeStructureError::kOwnership;
  const auto cost = std::get<ParameterExpressionCost>(raw);
  q.Admit(cost.allocated_bytes, 1);
  q.Step(cost.work);
  Need(s.Roots().size() == tree.parameters.size() &&
       s.Operations().size() == g.ops.size() &&
       s.Names().size() == g.ops.size() &&
       s.Bindings().size() == g.ops.size() &&
       tree.signature.size() == c.events.size() &&
       (s.Fields().empty() || s.Fields().size() == g.ops.size()));
  const auto same_buffer_value = [&](const TreeLiteral& value, const ParameterBufferValue& expected) {
    if (const auto* text = std::get_if<std::u16string>(&expected)) {
      const auto* id = std::get_if<TextId>(&value);
      Need(id && id->value < tree.texts.size());
      q.Step(tree.texts[id->value].size());
      return tree.texts[id->value] == *text;
    }
    return SameLiteral(value, std::get<TreeLiteral>(expected));
  };
  if (constants) for (const auto& buffer : s.BufferData()) {
    q.Step();
    const auto [first, count] = buffer.properties;
    Need(first <= constants->properties.size() && count <= constants->properties.size() - first &&
        count == buffer.values.size());
    for (std::size_t i = 0; i < count; ++i) {
      q.Step();
      const auto* literal = std::get_if<TreeLiteral>(&constants->properties[first + i].value);
      Need(literal && same_buffer_value(*literal, buffer.values[i]));
      if (!buffer.keys.empty()) {
        const auto key = constants->properties[first + i].key;
        Need(key.value < tree.names.size() && tree.names[key.value] == buffer.keys[i]);
        q.Step(buffer.keys[i].size());
      }
    }
  }
  for (std::uint32_t i = 0; i < tree.parameters.size(); ++i) {
    q.Step();
    Need(tree.parameters[i].initializer == s.Roots()[i] &&
         (!s.Roots()[i] || !tree.parameters[i].rest));
  }
  std::vector<std::optional<std::uint32_t>> formals;
  std::vector<ModuleEvaluation> modules;
  std::vector<std::pair<ModuleSymbol, SymbolId>> aliases;
  q.Array(formals, g.values.size());
  for (std::uint32_t i = 0; i < p.formals.size(); ++i) {
    q.Step();
    if (p.formals[i].entry) formals[p.formals[i].entry->value] = i;
  }
  for (const auto& d : c.defaults) {
    q.Step();
    if (d.merged) formals[d.merged->value] = d.parameter;
  }
  const auto buffer_for = [&](OpId op, AggregateKind kind) -> const ParameterBufferData& {
    const auto match = std::lower_bound(s.Buffers().begin(), s.Buffers().end(), op,
        [&](const auto& row, OpId id) { q.Step(); return row.operation < id; });
    Need(match != s.Buffers().end() && match->operation == op && match->buffer < s.BufferData().size());
    const auto& buffer = s.BufferData()[match->buffer];
    if (constants) {
      Need(op.value < constants->operations.size());
      const auto* resolved = std::get_if<AggregateConstant>(&constants->operations[op.value]);
      Need(resolved && resolved->kind == kind &&
          resolved->first == buffer.properties.first && resolved->count == buffer.properties.count);
    }
    return buffer;
  };
  struct Task {
    ValueOperand value;
    ExprId expression;
    std::uint32_t parameter;
    std::optional<OpId> emit = {};
  };
  std::vector<Task> tasks;
  Need(c.literal_definitions.size() <= SIZE_MAX - c.defaults.size() &&
       tree.expressions.size() <= (SIZE_MAX - c.defaults.size() - c.literal_definitions.size()) / 2);
  Reserve(tasks, tree.expressions.size() * 2 + c.defaults.size() + c.literal_definitions.size(), q);
  std::vector<std::uint8_t> seen;
  q.Array(seen, tree.expressions.size());
  std::vector<std::optional<ExprId>> observed;
  q.Array(observed, g.ops.size());
  std::vector<OpId> order;
  Reserve(order, c.events.size(), q);
  std::vector<std::optional<OpId>> guard;
  q.Array(guard, g.ops.size());
  for (const auto& e : c.events) {
    q.Step();
    const auto& op = g.ops[e.operation.value];
    if (std::holds_alternative<ValueGuard>(op.operation)) {
      const auto* v = std::get_if<ValueId>(&g.uses[op.first_use.value].operand);
      Need(v);
      const auto* from = std::get_if<OpResult>(&g.values[v->value].origin);
      Need(from && !guard[from->op.value]);
      guard[from->op.value] = e.operation;
    }
  }
  for (auto i = c.defaults.size(); i-- > 0;) {
    const auto& d = c.defaults[i];
    q.Step();
    Need(s.Roots()[d.parameter]);
    tasks.push_back({d.fallback, *s.Roots()[d.parameter], d.parameter});
  }
  while (!tasks.empty()) {
    q.Step();
    const auto task = tasks.back();
    tasks.pop_back();
    Need(task.expression.value < tree.expressions.size());
    if (task.emit) {
      order.push_back(*task.emit);
      if (guard[task.emit->value]) order.push_back(*guard[task.emit->value]);
      continue;
    }
    Need(!seen[task.expression.value]);
    seen[task.expression.value] = 1;
    const auto& node = tree.expressions[task.expression.value];
    const auto& syntax = node.expression;
    const auto* id = std::get_if<ValueId>(&task.value);
    if (!id) {
      Need(SameLiteral(syntax, task.value));
      continue;
    }
    Need(id->value < g.values.size());
    if (formals[id->value]) {
      const auto ordinal = *formals[id->value];
      Need(ordinal < task.parameter);
      const auto* symbol = std::get_if<SymbolExpr>(&syntax);
      Need(symbol && symbol->symbol == tree.parameters[ordinal].symbol);
      continue;
    }
    if (ParameterReceiverInput(g.values[id->value]) || c.callable_entry == *id) {
      CheckParameterEntryRead(tree, g, *id, syntax);
      continue;
    }
    const auto* result = std::get_if<OpResult>(&g.values[id->value].origin);
    Need(result && result->op.value < g.ops.size());
    const auto opid = result->op;
    const auto& op = g.ops[opid.value];
    Need(!observed[opid.value] &&
         s.Operations()[opid.value] == task.expression &&
         node.origin.value == op.origin.value);
    observed[opid.value] = task.expression;
    Need(tasks.size() < tasks.capacity());
    tasks.push_back({task.value, task.expression, task.parameter, opid});
    const auto child = [&](std::uint32_t n, ExprId expr) {
      Need(n < op.use_count && tasks.size() < tasks.capacity());
      tasks.push_back(
          {g.uses[op.first_use.value + n].operand, expr, task.parameter});
    };
    const auto name = [&](NameId actual) {
      Need(s.Names()[opid.value] && actual.value < tree.names.size());
      q.Step(tree.names[actual.value].size());
      Need(tree.names[actual.value] == *s.Names()[opid.value]);
    };
    if (std::holds_alternative<ValueCopy>(op.operation)) {
      Need(op.use_count == 1);
      const auto& input = g.uses[op.first_use.value].operand;
      if (const auto* v = std::get_if<ValueId>(&input)) {
        if (ParameterReceiverInput(g.values[v->value]) || c.callable_entry == *v) {
          CheckParameterEntryRead(tree, g, *v, syntax);
        } else {
          Need(formals[v->value] && *formals[v->value] < task.parameter);
          const auto* actual = std::get_if<SymbolExpr>(&syntax);
          Need(actual &&
               actual->symbol == tree.parameters[*formals[v->value]].symbol);
        }
      } else
        Need(SameLiteral(syntax, input));
    } else if (std::holds_alternative<ValueString>(op.operation)) {
      const auto* lit = std::get_if<TreeLiteral>(&syntax);
      const auto* text = lit ? std::get_if<TextId>(lit) : nullptr;
      Need(text && text->value < tree.texts.size() && s.Names()[opid.value] &&
           tree.texts[text->value] == *s.Names()[opid.value]);
    } else if (const auto* read = std::get_if<ValueNamedRead>(&op.operation)) {
      const auto* actual = std::get_if<MemberExpr>(&syntax);
      Need(actual && actual->lookup == read->lookup);
      const auto* key = std::get_if<NameId>(&actual->key);
      Need(key);
      name(*key);
      child(0, actual->base);
    } else if (std::holds_alternative<ValuePropertyRead>(op.operation)) {
      const auto* actual = std::get_if<MemberExpr>(&syntax);
      Need(actual && actual->lookup == PropertyLookup::kObject);
      const auto* key = std::get_if<ComputedKey>(&actual->key);
      Need(key);
      child(1, key->expression);
      child(0, actual->base);
    } else if (const auto* unary = std::get_if<ValueUnary>(&op.operation)) {
      const auto* actual = std::get_if<UnaryExpr>(&syntax);
      Need(actual && actual->operation == Unary(unary->op));
      child(0, actual->operand);
    } else if (const auto* binary = std::get_if<ValueBinary>(&op.operation)) {
      const auto* actual = std::get_if<BinaryExpr>(&syntax);
      Need(actual && actual->operation == binary->op);
      child(1, actual->right);
      child(0, actual->left);
    } else if (std::holds_alternative<ValueGlobalRead>(op.operation)) {
      const auto* actual = std::get_if<GlobalNameExpr>(&syntax);
      Need(actual);
      name(actual->name);
    } else if (std::holds_alternative<ValueGlobalObject>(op.operation))
      Need(std::holds_alternative<RealmObjectExpr>(syntax));
    else if (const auto* object = std::get_if<ValueObjectAllocation>(&op.operation)) {
      const auto fields = c.LiteralDefinitions(opid);
      Need(op.use_count == 0);
      if (!object->literal && fields.empty()) {
        Need(std::holds_alternative<EmptyObjectExpr>(syntax));
        continue;
      }
      const auto* buffer = object->literal ? &buffer_for(opid, AggregateKind::kObject) : nullptr;
      const auto prefix = buffer ? buffer->values.size() : 0;
      const auto* actual = std::get_if<ObjectExpr>(&syntax);
      Need(actual && actual->kind == AggregateKind::kObject && !actual->elisions &&
          actual->buffered == prefix && actual->properties.count == prefix + fields.size() &&
          actual->properties.first <= tree.properties.size() &&
          actual->properties.count <= tree.properties.size() - actual->properties.first);
      const auto property = [&](std::size_t index, OriginId origin) -> const DataProperty& {
        const auto& field = tree.properties[actual->properties.first + index];
        Need(field.key && field.key->value < tree.names.size() && field.origin.value == origin.value &&
            !field.computed_key && field.effect == ObjectPropertyEffect::kDefine &&
            field.kind == ObjectPropertyKind::kData && !field.elisions_before &&
            field.name_setting == PropertyNameSetting::kNone &&
            field.key_coercion == PropertyKeyCoercion::kBeforeValue);
        return field;
      };
      Need(!buffer || buffer->keys.size() == prefix);
      for (std::size_t i = 0; i < prefix; ++i) {
        q.Step();
        const auto& entry = property(i, op.origin);
        Need(entry.value.value < tree.expressions.size() && !seen[entry.value.value]);
        seen[entry.value.value] = 1;
        const auto& leaf = tree.expressions[entry.value.value];
        const auto* literal = std::get_if<TreeLiteral>(&leaf.expression);
        q.Step(buffer->keys[i].size());
        Need(leaf.origin == node.origin && literal && same_buffer_value(*literal, buffer->values[i]) &&
            tree.names[entry.key->value] == buffer->keys[i]);
      }
      // The object allocates before evaluating any field value. Each definition
      // has an original operation and its own source property action.
      tasks.pop_back();
      order.push_back(opid);
      auto index = actual->properties.count;
      for (const auto& field : fields | std::views::reverse) {
        q.Step();
        --index;
        const auto id = field.definition;
        const auto& definition = g.ops[id.value];
        const auto& entry = property(index, definition.origin);
        Need(!s.Fields().empty() && s.Fields()[id.value] == PropertyId{actual->properties.first + index} &&
            s.Names()[id.value] && tasks.capacity() - tasks.size() >= 2);
        q.Step(tree.names[entry.key->value].size());
        Need(tree.names[entry.key->value] == *s.Names()[id.value]);
        if (constants) {
          Need(id.value < constants->operations.size());
          const auto* key = std::get_if<NameId>(&constants->operations[id.value]);
          Need(key && *key == *entry.key);
        }
        tasks.push_back({SpecialValue::kUndefined, entry.value, task.parameter, id});
        tasks.push_back({g.uses[definition.first_use.value + 1].operand, entry.value, task.parameter});
      }
    }
    else if (const auto* array = std::get_if<ValueArrayAllocation>(&op.operation)) {
      const auto definitions = c.LiteralDefinitions(opid);
      Need(op.use_count == 0);
      if (!array->literal && definitions.empty()) {
        Need(std::holds_alternative<EmptyArrayExpr>(syntax));
        continue;
      }
      const auto* buffer = array->literal ? &buffer_for(opid, AggregateKind::kArray) : nullptr;
      Need(!buffer || buffer->keys.empty());
      const auto prefix = buffer ? buffer->values.size() : 0;
      const auto* actual = std::get_if<ArrayExpr>(&syntax);
      Need(actual && actual->elements.count == prefix + definitions.size() &&
          actual->buffered == prefix && actual->elements.first <= tree.arguments.size() &&
          actual->elements.count <= tree.arguments.size() - actual->elements.first);
      const auto leaf = [&](ExprId expression, OriginId origin) -> const TreeExpression& {
        Need(expression.value < tree.expressions.size() && !seen[expression.value] &&
            tree.expressions[expression.value].origin.value == origin.value);
        seen[expression.value] = 1;
        return tree.expressions[expression.value].expression;
      };
      const auto element_value = [&](ExprId expression, OriginId origin) {
        const auto* element = std::get_if<ArrayElement>(&leaf(expression, origin));
        const auto* value = element ? std::get_if<ArrayValueElement>(&element->element) : nullptr;
        Need(value != nullptr);
        return value->value;
      };
      for (std::uint32_t i = 0; i < prefix; ++i) {
        q.Step();
        const auto value = element_value(tree.arguments[actual->elements.first + i], op.origin);
        const auto* literal = std::get_if<TreeLiteral>(&leaf(value, op.origin));
        Need(literal && same_buffer_value(*literal, buffer->values[i]));
      }
      tasks.pop_back();
      order.push_back(opid);
      auto index = actual->elements.count;
      for (const auto& definition : definitions | std::views::reverse) {
        q.Step();
        --index;
        const auto id = definition.definition;
        const auto step = IndexedArrayElement(g, id, {{}, index});
        const auto* element = std::get_if<ArrayInitializationStep>(&step);
        const auto syntax = tree.arguments[actual->elements.first + index];
        Need(element && element->value && s.Operations()[id.value] == syntax &&
            !observed[id.value] && tasks.capacity() - tasks.size() >= 2);
        const auto value = element_value(syntax, g.ops[id.value].origin);
        observed[id.value] = syntax;
        tasks.push_back({SpecialValue::kUndefined, syntax, task.parameter, id});
        tasks.push_back({g.uses[element->value->value].operand, value, task.parameter});
      }
    }
    else if (std::holds_alternative<ValueLexicalLoad>(op.operation) &&
             !c.cell_reads.empty() && c.cell_reads[opid.value]) {
      CheckParameterEntryRead(tree, g, *c.cell_reads[opid.value], syntax);
    } else if (std::holds_alternative<ValueModuleRead>(op.operation) ||
             std::holds_alternative<ValueLexicalLoad>(op.operation)) {
      const auto* actual = std::get_if<SymbolExpr>(&syntax);
      Need(actual && s.Bindings()[opid.value] == actual->symbol &&
           actual->symbol.value < tree.symbols.size());
      const auto& binding = tree.symbols[actual->symbol.value];
      if (const auto* module = std::get_if<ValueModuleRead>(&op.operation))
        Need(binding.kind == BindingKind::kModule &&
             actual->loading == module->loading &&
             actual->domain == module->domain);
      else
        Need(binding.kind == BindingKind::kCapture ||
             (binding.kind == BindingKind::kClassInner && tree.class_scope && tree.class_inner &&
              binding.scope == tree.class_inner->scope));
    } else if (const auto* invoke = std::get_if<ValueInvoke>(&op.operation)) {
      const auto* actual = std::get_if<CallExpr>(&syntax);
      const bool member = invoke->receiver == InvokeReceiver::kExplicit;
      const auto prefix = member ? 2U : 1U;
      Need(actual && !actual->array_arguments &&
           actual->reference == (member ? CallReference::kMember : CallReference::kValue) &&
           actual->arguments.count == invoke->arguments &&
           actual->arguments.first <= tree.arguments.size() &&
           actual->arguments.count <= tree.arguments.size() - actual->arguments.first &&
           op.use_count == prefix + invoke->arguments);
      for (auto n = invoke->arguments; n-- > 0;)
        child(prefix + n, tree.arguments[actual->arguments.first + n]);
      // The receiver occurrence is the member callee's base (proved); the
      // callee subtree visits that base exactly once.
      child(0, actual->callee);
    } else if (const auto* construct = std::get_if<ValueConstruct>(&op.operation)) {
      const auto* actual = std::get_if<ConstructExpr>(&syntax);
      const auto* range = actual ? std::get_if<ArgumentRange>(&actual->arguments) : nullptr;
      Need(range && range->count == construct->arguments &&
           range->first <= tree.arguments.size() &&
           range->count <= tree.arguments.size() - range->first &&
           op.use_count == 1 + construct->arguments);
      for (auto n = construct->arguments; n-- > 0;)
        child(1 + n, tree.arguments[range->first + n]);
      child(0, actual->constructor);
    } else
      Need(false);
  }
  std::size_t next = 0;
  for (const auto& e : c.events) {
    q.Step();
    const auto& op = g.ops[e.operation.value];
    if (s.Operations()[e.operation.value] ||
        (!s.Fields().empty() && s.Fields()[e.operation.value])) {
      Need(next < order.size() && order[next++] == e.operation);
    }
  }
  Need(next == order.size());
  for (std::size_t i = 0; i < c.events.size(); ++i) {
    q.Step();
    const auto& e = c.events[i];
    const auto& placement = tree.signature[i];
    Need(placement.operation == e.operation &&
         placement.parameter.value == e.parameter &&
         placement.origin.value == g.ops[e.operation.value].origin.value);
    const auto& op = g.ops[e.operation.value];
    if (std::holds_alternative<ValueGuard>(op.operation)) {
      const auto* value =
          std::get_if<ValueId>(&g.uses[op.first_use.value].operand);
      Need(value);
      const auto* from = std::get_if<OpResult>(&g.values[value->value].origin);
      Need(from && observed[from->op.value] &&
           s.Operations()[e.operation.value] == observed[from->op.value]);
    } else if (s.Operations()[e.operation.value])
      Need(observed[e.operation.value] == s.Operations()[e.operation.value]);
  }
}
void VerifyParameterExpressionTree(const FunctionTree& tree, TreeCheckBudget& q) {
  VerifyParameterExpressionTree(tree, q, nullptr);
}
void VerifyParameterExpressionTree(const FunctionTree& tree, TreeCheckBudget& q,
                                   const ExpressionConstants& constants) {
  VerifyParameterExpressionTree(tree, q, &constants);
}
}  // namespace abcd::source
