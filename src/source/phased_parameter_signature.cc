// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "original_flow.h"
#include "parameter_recovery.h"
#include "phased_parameter_defaults.h"
#include "recovery_flow.h"

namespace abcd::source {
namespace {
void Need(bool b) { RequireTree(b, TreeStructureError::kOwnership); }
TreeLiteral Literal(const PhasedDefaultValue& v,
                    const ExpressionConstants* constants,
                    const PhasedParameterDefault& d) {
  return std::visit(
      [&](const auto& x) -> TreeLiteral {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, analysis::IntegerLiteral>)
          return IntegerLiteral{x.value};
        else if constexpr (std::is_same_v<T, analysis::Float64Bits>)
          return NumberLiteral{x.value};
        else if constexpr (std::is_same_v<T, abc::PoolIndex>) {
          Need(constants && d.initializer.value < constants->operations.size());
          const auto* text =
              std::get_if<TextId>(&constants->operations[d.initializer.value]);
          Need(text);
          return *text;
        } else {
          if constexpr (std::is_same_v<T, PhasedEmptyObject> ||
                        std::is_same_v<T, PhasedEmptyArray> ||
                        std::is_same_v<T, SignatureCapture> || std::is_same_v<T, PhasedModuleRead> || std::is_same_v<T, PhasedMemberRead>) {
            Need(false);  // not a TreeLiteral; see Initializer()
            return UndefinedLiteral{};
          } else
          switch (x) {
            case analysis::SpecialValue::kUndefined:
              return UndefinedLiteral{};
            case analysis::SpecialValue::kNull:
              return NullLiteral{};
            case analysis::SpecialValue::kTrue:
              return BooleanLiteral{true};
            case analysis::SpecialValue::kFalse:
              return BooleanLiteral{false};
            default:
              Need(false);
              return UndefinedLiteral{};
          }
        }
      },
      v);
}
TreeExpression Initializer(const PhasedDefaultValue& v,
                           const ExpressionConstants* constants,
                           const PhasedParameterDefault& d) {
  if (std::holds_alternative<PhasedEmptyObject>(v)) return EmptyObjectExpr{};
  if (std::holds_alternative<PhasedEmptyArray>(v)) return EmptyArrayExpr{};
  return Literal(v, constants, d);
}
template <class T>
void Grow(std::vector<T>& v, std::size_t extra) {
  const auto n = v.size() + extra;
  if (n <= v.capacity()) return;
  v.reserve(n);
}
void CheckOwner(const FunctionTree& tree) {
  const auto& owner = *tree.phased_defaults;
  Need(tree.identity == owner.Original().Identity() &&
       tree.method == owner.Original().Target());
}
SymbolId ModuleDefaultSymbol(const FunctionTree& tree, ModuleSymbol target) {
  const auto it = std::ranges::find(tree.modules, target, &TreeModuleAlias::target);
  Need(it != tree.modules.end() && !it->local && it->access == ModuleAccess::kReadOnly);
  return it->symbol;
}
SymbolId CaptureSymbol(const SignatureCapture& capture, const CellPlan* cells,
                       std::span<const std::optional<SymbolId>> bindings) {
  Need(cells);
  const auto cell = FindCell(*cells, capture.storage);
  Need(cell && cell->value < bindings.size() && bindings[cell->value]);
  return *bindings[cell->value];
}
}  // namespace
void BuildPhasedDefaultSignature(
    std::shared_ptr<const PhasedParameterDefaults> owner,
    const analysis::ValueProgram& graph, FunctionTree& tree,
    const ExpressionConstants& constants, const CellPlan* cells,
    std::span<const std::optional<SymbolId>> bindings) {
  Need(owner && !tree.phased_defaults);
  tree.phased_defaults = std::move(owner);
  CheckOwner(tree);
  const auto& c = tree.phased_defaults->Evidence();
  Need(tree.parameters.size() == c.formals);
  Grow(tree.expressions, c.defaults.size());
  for (const auto& d : c.defaults) {
    Need(d.ordinal < tree.parameters.size() &&
         !tree.parameters[d.ordinal].initializer &&
         d.initializer.value < graph.ops.size());
    const ExprId expression{
        static_cast<std::uint32_t>(tree.expressions.size())};
    if (const auto* member = std::get_if<PhasedMemberRead>(&d.fallback)) {
      Need(member->read == d.initializer && member->read.value < constants.operations.size());
      const auto* name = std::get_if<NameId>(&constants.operations[member->read.value]);
      Need(name && name->value < tree.names.size());
      const auto origin = graph.ops[member->read.value].origin;
      TreeExpression base = ThisExpr{tree.owner};
      if (member->parameter) {
        Need(*member->parameter < d.ordinal);
        base = SymbolExpr{tree.parameters[*member->parameter].symbol};
      }
      tree.expressions.push_back({base, {origin.value}});
      tree.parameters[d.ordinal].initializer = ExprId{static_cast<std::uint32_t>(tree.expressions.size())};
      tree.expressions.push_back({MemberExpr{expression, *name}, {origin.value}});
      continue;
    }
    if (const auto* module = std::get_if<PhasedModuleRead>(&d.fallback)) {
      Need(module->read == d.initializer);
      tree.expressions.push_back({SymbolExpr{ModuleDefaultSymbol(tree, module->target)},
                                  {graph.ops[d.initializer.value].origin.value}});
      tree.parameters[d.ordinal].initializer = expression;
      continue;
    }
    const auto* capture = std::get_if<SignatureCapture>(&d.fallback);
    const auto initializer = capture
        ? TreeExpression{SymbolExpr{CaptureSymbol(*capture, cells, bindings)}}
        : Initializer(d.fallback, &constants, d);
    tree.expressions.push_back({initializer,
                                {graph.ops[d.initializer.value].origin.value}});
    tree.parameters[d.ordinal].initializer = expression;
  }
  if (c.length_marker) {
    Need(*c.length_marker < tree.parameters.size() && !graph.ops.empty() &&
         !IsGeneratorCallable(tree.callable) &&
         !tree.parameters[*c.length_marker].rest);
    const ExprId expression{
        static_cast<std::uint32_t>(tree.expressions.size())};
    Grow(tree.expressions, 1);
    tree.expressions.push_back({TreeLiteral{UndefinedLiteral{}},
                                {graph.ops[0].origin.value}});
    tree.parameters[*c.length_marker].initializer = expression;
  }
  VerifyPhasedDefaultSignature(tree);
}
void VerifyPhasedDefaultSignature(const FunctionTree& tree) {
  if (!tree.phased_defaults) return;
  CheckOwner(tree);
  const auto& owner = *tree.phased_defaults;
  const auto& c = owner.Evidence();
  Need(tree.parameters.size() == c.formals);
  std::size_t next = 0;
  for (std::uint32_t i = 0; i < tree.parameters.size(); ++i) {
    const auto& p = tree.parameters[i];
    if (c.length_marker == i) {
      Need(p.initializer && p.initializer->value < tree.expressions.size() &&
           !p.rest && !IsGeneratorCallable(tree.callable));
      const auto* actual = std::get_if<TreeLiteral>(
          &tree.expressions[p.initializer->value].expression);
      Need(actual && std::holds_alternative<UndefinedLiteral>(*actual));
      continue;
    }
    if (next == c.defaults.size() || c.defaults[next].ordinal != i) {
      Need(!p.initializer);
      continue;
    }
    const auto& d = c.defaults[next++];
    Need(p.initializer && p.initializer->value < tree.expressions.size() &&
         !p.rest);
    const auto& expression = tree.expressions[p.initializer->value];
    Need(expression.origin.value < tree.origins.size());
    const auto* origin =
        std::get_if<OriginalSite>(&tree.origins[expression.origin.value]);
    Need(origin && origin->site.value == d.initializer.value);
    if (const auto* member = std::get_if<PhasedMemberRead>(&d.fallback)) {
      const auto* access = std::get_if<MemberExpr>(&expression.expression);
      Need(access && access->lookup == analysis::PropertyLookup::kObject &&
           access->base.value < tree.expressions.size());
      const auto* name = std::get_if<NameId>(&access->key);
      Need(name && name->value < tree.names.size());
      const auto& base = tree.expressions[access->base.value].expression;
      if (member->parameter) {
        const auto* ref = std::get_if<SymbolExpr>(&base);
        Need(ref && *member->parameter < i && ref->symbol == tree.parameters[*member->parameter].symbol);
      } else {
        const auto* self = std::get_if<ThisExpr>(&base);
        Need(self && self->owner == tree.owner && !IsArrowCallable(tree.callable));
      }
      continue;
    }
    if (const auto* module = std::get_if<PhasedModuleRead>(&d.fallback)) {
      const auto* read = std::get_if<SymbolExpr>(&expression.expression);
      Need(read && read->symbol == ModuleDefaultSymbol(tree, module->target) &&
           read->symbol.value < tree.symbols.size() && tree.symbols[read->symbol.value].kind == BindingKind::kModule &&
           read->loading == analysis::ModuleLoading::kOrdinary &&
           read->domain == analysis::ModuleDomain::kOrdinary && !read->approximate_import);
      continue;
    }
    if (std::holds_alternative<SignatureCapture>(d.fallback)) {
      const auto* read = std::get_if<SymbolExpr>(&expression.expression);
      Need(read && read->symbol.value < tree.symbols.size() &&
          tree.symbols[read->symbol.value].kind == BindingKind::kCapture &&
          read->loading == analysis::ModuleLoading::kOrdinary &&
          read->domain == analysis::ModuleDomain::kOrdinary && !read->approximate_import);
      continue;
    }
    if (std::holds_alternative<PhasedEmptyObject>(d.fallback)) {
      Need(std::holds_alternative<EmptyObjectExpr>(expression.expression));
      continue;
    }
    if (std::holds_alternative<PhasedEmptyArray>(d.fallback)) {
      Need(std::holds_alternative<EmptyArrayExpr>(expression.expression));
      continue;
    }
    const auto* actual = std::get_if<TreeLiteral>(&expression.expression);
    Need(actual);
    std::visit(
        [&](const auto& v) {
          using T = std::decay_t<decltype(v)>;
          if constexpr (std::is_same_v<T, analysis::IntegerLiteral>) {
            const auto* x = std::get_if<IntegerLiteral>(actual);
            Need(x && x->value == v.value);
          } else if constexpr (std::is_same_v<T, analysis::Float64Bits>) {
            const auto* x = std::get_if<NumberLiteral>(actual);
            Need(x && x->bits == v.value);
          } else if constexpr (std::is_same_v<T, abc::PoolIndex>) {
            const auto* x = std::get_if<TextId>(actual);
            Need(x && x->value < tree.texts.size());
          } else if constexpr (std::is_same_v<T, PhasedEmptyObject> ||
                               std::is_same_v<T, PhasedEmptyArray> ||
                               std::is_same_v<T, SignatureCapture> || std::is_same_v<T, PhasedModuleRead> || std::is_same_v<T, PhasedMemberRead>) {
            Need(false);
          } else
            switch (v) {
              case analysis::SpecialValue::kUndefined:
                Need(std::holds_alternative<UndefinedLiteral>(*actual));
                break;
              case analysis::SpecialValue::kNull:
                Need(std::holds_alternative<NullLiteral>(*actual));
                break;
              case analysis::SpecialValue::kTrue:
              case analysis::SpecialValue::kFalse: {
                const auto* x = std::get_if<BooleanLiteral>(actual);
                Need(x && x->value == (v == analysis::SpecialValue::kTrue));
                break;
              }
              default:
                Need(false);
            }
        },
        d.fallback);
  }
  Need(next == c.defaults.size());
}
void VerifyPhasedDefaultBindings(const FunctionTree& tree, const CellPlan* cells,
    std::span<const std::optional<SymbolId>> bindings) {
  if (!tree.phased_defaults) return;
  for (const auto& d : tree.phased_defaults->Evidence().defaults) {
    if (const auto* capture = std::get_if<SignatureCapture>(&d.fallback)) {
      const auto expression = *tree.parameters[d.ordinal].initializer;
      const auto& read = std::get<SymbolExpr>(tree.expressions[expression.value].expression);
      Need(read.symbol == CaptureSymbol(*capture, cells, bindings));
    }
  }
}
void VerifyPhasedDefaultInput(const analysis::ValueProgram& graph,
                              const FunctionTree& tree) {
  if (!tree.phased_defaults) return;
  VerifyPhasedDefaultSignature(tree);
  const auto& source = tree.phased_defaults->Original().Graph();
  Need(graph.ops.size() == source.ops.size() &&
       graph.phases.size() == source.phases.size() &&
       graph.origins.size() == source.origins.size());
  std::vector<std::uint8_t> decisions;
  decisions.resize(graph.ops.size());
  for (const auto& d : tree.phased_defaults->Evidence().defaults) {
    decisions[d.decision.value] = 1;
    const auto& op = graph.ops[d.decision.value];
    Need(op.life == analysis::ValueLife::kLive &&
         std::holds_alternative<analysis::ValueJump>(op.operation));
    const auto& before = graph.blocks[op.block.value];
    Need(before.edge_count == 1);
    const auto commit = graph.edges[before.first_edge.value].target;
    Need(graph.phases[commit.value].phase == analysis::ExceptionPhase::kCommit);
    const auto& outgoing = graph.blocks[commit.value];
    Need(outgoing.edge_count == 1);
    Need(graph.edges[outgoing.first_edge.value].target ==
         source.edges[d.provided.value].target);
    for (const auto initializer : d.initializer_ops) {
      Need(
          graph.ops[initializer.value].life == analysis::ValueLife::kRemoved &&
          graph.phases[graph.ops[initializer.value].block.value].reachability ==
              analysis::PhaseReachability::kUnreachable);
    }
    for (const auto& capture : d.captures) {
      Need(capture.initial_store.value < graph.ops.size() &&
           std::holds_alternative<analysis::ValueLexicalStore>(
               graph.ops[capture.initial_store.value].operation));
    }
  }
  for (std::size_t i = 0; i < graph.ops.size(); ++i) {
    const auto& op = graph.ops[i];
    const auto& raw = source.ops[i];
    Need(op.operand_provenance == raw.operand_provenance &&
         graph.origins[i].site == source.origins[i].site &&
         graph.origins[i].pc == source.origins[i].pc &&
         graph.origins[i].original == source.origins[i].original);
    if (op.life != analysis::ValueLife::kLive) continue;
    Need(raw.life == analysis::ValueLife::kLive && op.normal == raw.normal &&
         op.before_throw == raw.before_throw &&
         op.exceptional == raw.exceptional &&
         op.exception_cause == raw.exception_cause);
    if (!decisions[i]) Need(op.operation == raw.operation);
  }
  // An initializer moved into the signature keeps its
  // own exit only in the original; every other exit corresponds in order.
  std::vector<std::uint8_t> moved;
  moved.resize(graph.ops.size());
  for (const auto& d : tree.phased_defaults->Evidence().defaults)
    for (const auto initializer : d.initializer_ops) {
      moved[initializer.value] = 1;
    }
  std::size_t j = 0;
  for (std::size_t i = 0; i < graph.exceptional_exits.size(); ++i, ++j) {
    while (j < source.exceptional_exits.size() &&
           source.exceptional_exits[j].op.value < moved.size() &&
           moved[source.exceptional_exits[j].op.value]) {
      ++j;
    }
    Need(j < source.exceptional_exits.size());
    const auto& a = graph.exceptional_exits[i];
    const auto& b = source.exceptional_exits[j];
    Need(a.op == b.op && a.origin == b.origin &&
         a.before_throw == b.before_throw &&
         a.handler.has_value() == b.handler.has_value());
    if (a.handler)
      Need(a.handler->entry == b.handler->entry &&
           a.handler->dispatch == b.handler->dispatch);
  }
  for (; j < source.exceptional_exits.size(); ++j) {
    Need(source.exceptional_exits[j].op.value < moved.size() &&
         moved[source.exceptional_exits[j].op.value]);
  }
}
void VerifyPhasedDefaultRecovery(const FunctionTree& tree,
                                 const RecoveryFlow& flow) {
  if (!tree.phased_defaults) return;
  VerifyPhasedDefaultSignature(tree);
  const auto& c = tree.phased_defaults->Evidence();
  Need(flow.original &&
       flow.original->phased_defaults == tree.phased_defaults &&
       flow.parameter_defaults.size() ==
           c.defaults.size() + (c.length_marker ? 1 : 0));
  const auto boundaries = IndexParameterFlow(tree, flow);
  const auto edges =
      [&](FlowPoint from,
          std::initializer_list<std::pair<FlowPoint, FlowCompletion>>
              expected) {
        Need(from.value < flow.events.size());
        std::size_t count = 0;
        unsigned seen = 0;
        for (auto at = flow.events[from.value].outgoing; at;) {
          Need(*at < flow.edges.size() && count < expected.size());
          const auto& edge = flow.edges[*at];
          Need(edge.from == from);
          unsigned ordinal = 0;
          bool found = false;
          for (const auto& [to, kind] : expected) {
            if (edge.to == to && edge.completion == kind) {
              Need(!(seen & (1U << ordinal)));
              seen |= 1U << ordinal;
              found = true;
            }
            ++ordinal;
          }
          Need(found);
          ++count;
          at = edge.outgoing;
        }
        Need(count == expected.size());
      };
  const auto check = [&](std::uint32_t ordinal, bool allocation, bool captured, bool member,
                         const FlowParameterDefault& ports) {
    Need(ports.parameter.value == ordinal &&
         tree.parameters[ordinal].initializer == ports.initializer);
    for (const auto p : {ports.argument, ports.decision, ports.provided,
                         ports.missing, ports.initialized})
      Need(p.value < flow.events.size());
    Need(ports.initializer.value < flow.expressions.size());
    edges(ports.argument, {{ports.decision, FlowCompletion::kNormal}});
    edges(ports.decision, {{ports.provided, FlowCompletion::kNotTaken},
                           {flow.expressions[ports.initializer.value],
                            FlowCompletion::kTaken}});
    edges(ports.provided, {{ports.initialized, FlowCompletion::kNormal}});
    edges(ports.missing, {{ports.initialized, FlowCompletion::kNormal}});
    Need(boundaries[ordinal].commit == ports.initialized);
    if (ordinal) {
      Need(boundaries[ordinal - 1].commit.has_value());
      edges(*boundaries[ordinal - 1].commit, {{ports.argument, FlowCompletion::kNormal}});
    } else {
      VerifyParameterEntry(flow, ports.argument);
    }
    if (ordinal + 1 < boundaries.size()) {
      Need(boundaries[ordinal + 1].start.has_value());
      edges(ports.initialized,
            {{*boundaries[ordinal + 1].start, FlowCompletion::kNormal}});
    } else {
      Need(tree.body.value < flow.statements.size());
      edges(ports.initialized,
            {{flow.statements[tree.body.value], FlowCompletion::kNormal}});
    }
    Need(ports.initializer.value < flow.actions.size() &&
         flow.actions[ports.initializer.value]);
    const auto& action = *flow.actions[ports.initializer.value];
    Need(action.normal == ports.missing &&
         action.exceptions.thrown == flow.terminal &&
         !action.exceptions.finalizer &&
         action.before.value < flow.events.size());
    const auto& event = flow.events[action.before.value];
    // Allocation failures, TDZ checks and getters escape to the caller
    // before the generator body can install a handler.
    Need(event.expression == ports.initializer && event.entry_evaluation &&
         event.effects &&
         (event.effects->exceptional ==
              analysis::ExceptionalCompletion::kImpossible ||
          allocation || captured || member));
    if (captured) {
      const auto& ref = std::get<SymbolExpr>(tree.expressions[ports.initializer.value].expression);
      Need(event.kind == FlowEventKind::kRead && event.read == ref.symbol);
    }
    const auto step = [&](FlowPoint from, FlowPoint to, bool can_throw) {
      Need(from.value < flow.events.size());
      std::size_t outgoing = 0;
      for (auto at = flow.events[from.value].outgoing; at; at = flow.edges[*at].outgoing)
        Need(*at < flow.edges.size() && ++outgoing <= 2);
      if (can_throw && outgoing == 2)
        edges(from, {{to, FlowCompletion::kNormal}, {flow.terminal, FlowCompletion::kThrow}});
      else
        edges(from, {{to, FlowCompletion::kNormal}});
    };
    const auto start = flow.expressions[ports.initializer.value];
    if (member) {
      const auto& access = std::get<MemberExpr>(tree.expressions[ports.initializer.value].expression);
      Need(access.base.value < flow.expressions.size() && access.base.value < flow.actions.size() &&
           flow.actions[access.base.value]);
      const auto& base = *flow.actions[access.base.value];
      edges(start, {{flow.expressions[access.base.value], FlowCompletion::kNormal}});
      const auto site = event.Property();
      Need(site && site->phase == FlowPropertyPhase::kReceiver &&
           site->reference.value < flow.properties.size());
      const auto& reference = flow.properties[site->reference.value];
      Need(reference.kind == FlowReferenceKind::kRead && reference.site == ports.initializer &&
           reference.base == access.base && base.normal == reference.acquisition &&
           reference.receiver == action.before && reference.normal == ports.missing &&
           reference.exceptions.thrown == flow.terminal && !reference.exceptions.finalizer);
      edges(reference.acquisition, {{reference.receiver, FlowCompletion::kNormal}});
      step(reference.receiver, reference.key_conversion, true);
      step(reference.key_conversion, reference.access, true);
      // An unknown getter can throw even when its receiver is valid.
      edges(reference.access, {{ports.missing, FlowCompletion::kNormal},
                               {flow.terminal, FlowCompletion::kThrow}});
    } else {
      if (start != action.before) edges(start, {{action.before, FlowCompletion::kNormal}});
      step(action.before, ports.missing, allocation || captured);
    }
    Need(ports.caller_exception == flow.terminal);
    const auto definition = flow.events[ports.initialized.value].definition;
    Need(definition && definition->value < flow.definitions.size() &&
         flow.definitions[definition->value].binding ==
             tree.parameters[ordinal].symbol &&
         flow.definitions[definition->value].kind ==
             FlowDefinitionKind::kParameter);
  };
  for (std::size_t i = 0; i < c.defaults.size(); ++i) {
    const auto& literal = c.defaults[i].fallback;
    check(c.defaults[i].ordinal,
          std::holds_alternative<PhasedEmptyObject>(literal) ||
              std::holds_alternative<PhasedEmptyArray>(literal),
          std::holds_alternative<SignatureCapture>(literal) || std::holds_alternative<PhasedModuleRead>(literal),
          std::holds_alternative<PhasedMemberRead>(literal), flow.parameter_defaults[i]);
  }
  if (c.length_marker)
    check(*c.length_marker, false, false, false, flow.parameter_defaults[0]);
}
}  // namespace abcd::source
