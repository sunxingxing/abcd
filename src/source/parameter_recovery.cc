// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/method_analysis_context.h"
#include "phased_parameter_defaults.h"
#include "parameter_recovery.h"
#include "tree_flow.h"
#include <new>
#include <limits>
namespace abcd::source {
namespace {
constexpr auto kInvalid = TreeStructureError::kOwnership;
void Require(bool ok) { RequireTree(ok,kInvalid); }
template<class E> void Failure(E error, E resource, E work) {
  throw error==resource?TreeStructureError::kResourceLimit:error==work?TreeStructureError::kWorkLimit:kInvalid;
}
}
void VerifyParameterEntry(const RecoveryFlow& flow, FlowPoint argument) {
  // Both callable self and the enclosing class name are made available before
  // formal initialization. A default cannot skip a body effect or a branch.
  Require(argument.value < flow.events.size() && argument != flow.entry);
  auto point = flow.entry;
  for (std::size_t visited = 0; point != argument; ++visited) {
    Require(visited < flow.events.size() && point.value < flow.events.size());
    const auto& event = flow.events[point.value];
    if (point != flow.entry) {
      Require(event.kind == FlowEventKind::kDefinition && event.definition &&
          event.definition->value < flow.definitions.size());
      const auto& definition = flow.definitions[event.definition->value];
      Require(definition.point == point && (definition.kind == FlowDefinitionKind::kFunctionSelf ||
          definition.kind == FlowDefinitionKind::kClassInner));
    }
    Require(event.outgoing && *event.outgoing < flow.edges.size());
    const auto& edge = flow.edges[*event.outgoing];
    Require(edge.from == point && edge.completion == FlowCompletion::kNormal && !edge.outgoing);
    point = edge.to;
  }
}
std::vector<ParameterFlowBoundary> IndexParameterFlow(
    const FunctionTree& tree, const RecoveryFlow& flow) {
  std::vector<std::optional<std::uint32_t>> ordinals;
  std::vector<ParameterFlowBoundary> boundaries;
  ordinals.resize(tree.symbols.size());
  boundaries.resize(tree.parameters.size());
  for (std::uint32_t i = 0; i < tree.parameters.size(); ++i) {
    const auto symbol = tree.parameters[i].symbol;
    Require(symbol.value < ordinals.size() && !ordinals[symbol.value]);
    ordinals[symbol.value] = i;
  }
  for (const auto& definition : flow.definitions) {
    const bool rest = definition.kind == FlowDefinitionKind::kRestParameter;
    if (!rest && definition.kind != FlowDefinitionKind::kParameter) continue;
    Require(definition.binding.value < ordinals.size() && ordinals[definition.binding.value]);
    const auto i = *ordinals[definition.binding.value];
    auto& boundary = boundaries[i];
    Require(!boundary.commit && rest == tree.parameters[i].rest);
    boundary.commit = definition.point;
    if (!rest && !tree.parameters[i].initializer) boundary.start = definition.point;
  }
  for (const auto& port : flow.parameter_defaults) {
    Require(port.parameter.value < boundaries.size());
    auto& boundary = boundaries[port.parameter.value];
    const auto& parameter = tree.parameters[port.parameter.value];
    Require(!boundary.start && boundary.commit == port.initialized &&
        !parameter.rest && parameter.initializer == port.initializer);
    boundary.start = port.argument;
  }
  for (const auto& port : flow.invocation_values) {
    Require(port.parameter.value < boundaries.size() &&
        port.definition.value < flow.definitions.size() && port.creation.value < flow.events.size());
    auto& boundary = boundaries[port.parameter.value];
    const auto& parameter = tree.parameters[port.parameter.value];
    const auto& definition = flow.definitions[port.definition.value];
    const auto& creation = flow.events[port.creation.value];
    Require(!boundary.start && parameter.rest && !parameter.initializer &&
        definition.kind == FlowDefinitionKind::kRestParameter &&
        definition.binding == parameter.symbol && boundary.commit == definition.point &&
        creation.kind == FlowEventKind::kEvaluation && creation.entry_evaluation &&
        !creation.owner && !creation.definition && creation.effects);
    bool normal = false;
    bool thrown = false;
    for (auto at = creation.outgoing; at;) {
      Require(*at < flow.edges.size());
      const auto& edge = flow.edges[*at];
      Require(edge.from == port.creation);
      if (edge.completion == FlowCompletion::kNormal) {
        Require(!normal && edge.to == definition.point);
        normal = true;
      } else {
        Require(!thrown && edge.completion == FlowCompletion::kThrow && edge.to == flow.terminal);
        thrown = true;
      }
      at = edge.outgoing;
    }
    Require(normal && thrown == (creation.effects->exceptional == analysis::ExceptionalCompletion::kMayThrow));
    boundary.start = port.creation;
  }
  return boundaries;
}
void VerifyParameterDefaultInput(const FunctionTree& tree,
    const OriginalParameterDefaults& source) {
  Require(source.input && source.formal_count==tree.parameters.size());
  const auto& g=*source.input;
  const analysis::EnsureMethodAnalysis method_analysis(g);
  auto env=analysis::BuildValueEnvironments(g);
  const auto* environments=std::get_if<analysis::ValueEnvironments>(&env);
  if(!environments)Failure(std::get<analysis::ValueEnvironmentError>(env),analysis::ValueEnvironmentError::kResourceLimit,analysis::ValueEnvironmentError::kWorkLimit);
  auto cells=BuildCellPlan(g,*environments);const auto* cell=std::get_if<CellPlan>(&cells);
  if(!cell)Failure(std::get<CellError>(cells),CellError::kResourceLimit,CellError::kWorkLimit);
  auto parameters=BuildParameterPlan(g,source.formal_count);const auto* parameter=std::get_if<ParameterPlan>(&parameters);
  if(!parameter)Failure(std::get<ParameterPlanError>(parameters),ParameterPlanError::kResourceLimit,ParameterPlanError::kWorkLimit);
  std::vector<CellParameterDefault> proofs;proofs.resize(source.entries.size());
  std::optional<std::uint32_t> previous;
  for(std::size_t i=0;i<proofs.size();++i) {
    const auto& item=source.entries[i];proofs[i]=item.proof;
    const auto ordinal=item.proof.parameter;
    Require(ordinal<tree.parameters.size()&&(!previous||*previous<ordinal));previous=ordinal;
    const auto& p=tree.parameters[ordinal];
    Require(!p.rest&&p.symbol==item.parameter&&p.initializer==item.initializer);
    Require(item.initializer.value < tree.expressions.size());
    const auto& expression = tree.expressions[item.initializer.value].expression;
    std::visit([&](const auto& input) {
      using T = std::decay_t<decltype(input)>;
      if constexpr (std::is_same_v<T, SymbolId>) {
        Require(std::holds_alternative<CellParameterCapture>(item.proof.source));
        const auto* read = std::get_if<SymbolExpr>(&expression);
        Require(input != item.parameter && read && read->symbol == input &&
            input.value < tree.symbols.size() && tree.symbols[input.value].kind == BindingKind::kCapture);
      } else if constexpr (std::is_same_v<T, AggregateKind>) {
        const auto* allocation = std::get_if<CellParameterAllocation>(&item.proof.source);
        Require(allocation && allocation->kind == input && EmptyAggregateKind(expression) == input);
      } else if constexpr (std::is_same_v<T, OriginalParameterLiteral>) {
        const auto* literal = std::get_if<CellParameterLiteral>(&item.proof.source);
        const auto* syntax = std::get_if<TreeLiteral>(&expression);
        Require(literal && syntax);
        if (const auto* use = std::get_if<analysis::UseId>(&literal->value)) {
          Require(!input.text && use->value < g.uses.size() && SameLiteral(*syntax, g.uses[use->value].operand));
        } else if (const auto* folded = std::get_if<analysis::ValueOperand>(&literal->value)) {
          Require(!input.text && SameLiteral(*syntax, *folded));
        } else {
          const auto* text = std::get_if<TextId>(syntax);
          Require(input.text && text && text->value < tree.texts.size());
          Require(tree.texts[text->value] == *input.text);
        }
      } else {
        static_assert(std::is_same_v<T, OriginalParameterFunction>);
        Require(std::holds_alternative<CellParameterFunction>(item.proof.source));
        const auto* function = std::get_if<FunctionExpr>(&expression);
        Require(function && function->child == input.child && input.child != tree.owner &&
            function->captures.count == input.captures.size() &&
            function->captures.first <= tree.closure_captures.size() &&
            function->captures.count <= tree.closure_captures.size() - function->captures.first);
        for (std::size_t c = 0; c < input.captures.size(); ++c) {
          Require(input.captures[c].value < tree.symbols.size() &&
              tree.closure_captures[function->captures.first + c] == input.captures[c]);
        }
      }
    }, item.source);
  }
  std::size_t functions = 0;
  for (const auto& entry : source.entries) {
    functions += std::holds_alternative<OriginalParameterFunction>(entry.source);
  }
  Require(functions == source.creation_entries.size());
  std::optional<analysis::OpId> previous_creation;
  for (const auto index : source.creation_entries) {
    Require(index < source.entries.size());
    const auto& entry = source.entries[index];
    const auto* function = std::get_if<CellParameterFunction>(&entry.proof.source);
    Require(function && std::holds_alternative<OriginalParameterFunction>(entry.source) &&
        (!previous_creation || *previous_creation < function->creation));
    previous_creation = function->creation;
  }
  auto checked=VerifyCellParameterDefaults(g,*environments,*cell,*parameter,source.length,proofs);
  if(const auto* error=std::get_if<CellParameterDefaultFailure>(&checked))Failure(error->kind,CellParameterDefaultError::kResourceLimit,CellParameterDefaultError::kWorkLimit);
  const auto cost=std::get<CellParameterDefaultCost>(checked);
}
std::variant<DefaultSignatureProof,DefaultSignatureError> RetainParameterDefaults(
    const DefaultBody& body,const FunctionTree& tree,TreeFlow& flow,
    const DefaultSignatureContext& context) {
  try {
    auto signature=VerifyDefaultSignature(body,tree,&context);
    if(const auto* error=std::get_if<DefaultSignatureError>(&signature))return *error;
    const auto cost=std::get<DefaultSignatureProof>(signature);
    Require(body.CellParameters()&&flow.original&&flow.original.use_count()==1);
    OriginalParameterDefaults source;source.input=body.CellParameterOriginal();source.formal_count=body.FormalCount();source.length=body.Length();
    // The retained immutable input outlives DefaultBody; account its ownership
    // conservatively rather than borrowing a soon-to-be-destroyed arena.
    source.entries.resize(body.CellParameters()->Defaults().size());
    for(std::size_t i=0;i<source.entries.size();++i) {
      const auto& d=body.CellParameters()->Defaults()[i];const auto& p=tree.parameters[d.parameter];
      Require(p.initializer.has_value());
      auto& entry = source.entries[i]; entry.proof = d; entry.initializer = *p.initializer; entry.parameter = p.symbol;
      const auto& expression = tree.expressions[p.initializer->value].expression;
      std::visit([&](const auto& input) {
        using T = std::decay_t<decltype(input)>;
        if constexpr (std::is_same_v<T, CellParameterCapture>) {
          const auto* read = std::get_if<SymbolExpr>(&expression); Require(read);
          entry.source = read->symbol;
        } else if constexpr (std::is_same_v<T, CellParameterAllocation>) {
          Require(EmptyAggregateKind(expression) == input.kind);
          entry.source = input.kind;
        } else if constexpr (std::is_same_v<T, CellParameterLiteral>) {
          OriginalParameterLiteral retained;
          if (std::holds_alternative<abc::PoolIndex>(input.value)) {
            const auto* syntax = std::get_if<TreeLiteral>(&expression);
            const auto* text = syntax ? std::get_if<TextId>(syntax) : nullptr;
            Require(text && text->value < tree.texts.size());
            const auto& value = tree.texts[text->value];
            retained.text.emplace(value);
          }
          entry.source = std::move(retained);
        } else {
          static_assert(std::is_same_v<T, CellParameterFunction>);
          const auto* function = std::get_if<FunctionExpr>(&expression); Require(function);
          OriginalParameterFunction retained{function->child, {}};
          retained.captures.resize(function->captures.count);
          std::copy_n(tree.closure_captures.begin() + function->captures.first,
                      function->captures.count, retained.captures.begin());
          entry.source = std::move(retained);
        }
      }, d.source);
    }
    std::size_t count = 0;
    for (const auto& entry : source.entries) {
      count += std::holds_alternative<OriginalParameterFunction>(entry.source);
    }
    source.creation_entries.resize(count); std::size_t next = 0;
    for (std::size_t i = 0; i < source.entries.size(); ++i) {
      if (std::holds_alternative<OriginalParameterFunction>(source.entries[i].source))
        source.creation_entries[next++] = i;
    }
    std::sort(source.creation_entries.begin(), source.creation_entries.end(), [&](auto a, auto b) {
      return source.entries[a].proof.Initializer() < source.entries[b].proof.Initializer();
    });
    VerifyParameterDefaultInput(tree,source);
    // This owner was freshly made mutable by VerifyTreeSemantics and has not
    // escaped. Freeze it again before handing it to recovery projections.
    std::const_pointer_cast<OriginalFlow>(flow.original)->parameter_defaults=std::move(source);
    return DefaultSignatureProof{tree.value_revision,tree.cfg_revision,std::size_t{},std::uint64_t{}};
  }catch(TreeStructureError error){return error==TreeStructureError::kResourceLimit?DefaultSignatureError::kResourceLimit:error==TreeStructureError::kWorkLimit?DefaultSignatureError::kWorkLimit:DefaultSignatureError::kCellParameterRecovery;}
  catch(const std::bad_alloc&){return DefaultSignatureError::kResourceLimit;}
}
void VerifyParameterDefaultFlow(const FunctionTree& tree,const RecoveryFlow& flow) {
  if (tree.phased_defaults) { VerifyPhasedDefaultRecovery(tree, flow); return; }
  if (tree.parameter_expressions) {
    VerifyParameterExpressionFlow(tree, flow);
    return;
  }
  if(!flow.original||!flow.original->parameter_defaults){Require(flow.parameter_defaults.empty());return;}
  const auto& source=*flow.original->parameter_defaults;
  Require(flow.parameter_defaults.size()==source.entries.size());
  Require(flow.original->cells.has_value()&&source.input);
  Require(flow.original->value_revision.value==source.input->revision.value+1&&flow.original->cfg_revision.value==source.input->cfg_revision.value+1);
  std::vector<const OriginalCellBinding*> binding_cells;
  binding_cells.resize(tree.symbols.size());
  for(const auto& binding:flow.original->cells->bindings) {
    Require(binding.binding.value<binding_cells.size());
    // A source alias never proves distinct original cell identities.
    Require(!binding_cells[binding.binding.value]);binding_cells[binding.binding.value]=&binding;
  }
  const auto boundaries = IndexParameterFlow(tree, flow);
  // Exact outgoing sets prove branch exclusivity, no extra commits, and that
  // the missing-path read cannot enter a body handler. Use graph adjacency.
  const auto edges=[&](FlowPoint from,std::initializer_list<std::pair<FlowPoint,FlowCompletion>> expected) {
    Require(from.value<flow.events.size());std::size_t count=0;unsigned seen=0;
    for(auto at=flow.events[from.value].outgoing;at;at=flow.edges[*at].outgoing) {
      Require(*at<flow.edges.size()&&count<expected.size());const auto& edge=flow.edges[*at];Require(edge.from==from);bool found=false;unsigned ordinal=0;
      for(const auto& [to,kind]:expected){if(edge.to==to&&edge.completion==kind){Require(!(seen&(1U<<ordinal)));seen|=1U<<ordinal;found=true;}++ordinal;}
      Require(found);++count;
    }
    Require(count==expected.size());
  };
  using Capture = std::pair<FlowPoint, SymbolId>;
  std::vector<std::uint8_t> signature_actions;
  signature_actions.resize(flow.events.size());
  std::size_t capture_count = 0;
  for (const auto& entry : source.entries) {
    if (const auto* function = std::get_if<OriginalParameterFunction>(&entry.source)) {
      RequireTree(function->captures.size() <= std::numeric_limits<std::size_t>::max() - capture_count, TreeStructureError::kResourceLimit);
      capture_count += function->captures.size();
    }
  }
  std::vector<Capture> expected_captures, actual_captures;
  expected_captures.reserve(capture_count);
  actual_captures.reserve(capture_count);
  for(std::size_t i=0;i<source.entries.size();++i) {
    const auto& input=source.entries[i];const auto& port=flow.parameter_defaults[i];
    const auto* outer = std::get_if<SymbolId>(&input.source);
    const auto* function = std::get_if<OriginalParameterFunction>(&input.source);
    const auto* aggregate = std::get_if<AggregateKind>(&input.source);
    const bool literal = std::holds_alternative<OriginalParameterLiteral>(input.source);
    if (outer) {
      Require(outer->value < binding_cells.size() && binding_cells[outer->value]);
      const auto& storage = binding_cells[outer->value]->storage;
      const auto* depth = std::get_if<analysis::CapturedDepth>(&storage.environment);
      const auto* capture = std::get_if<CellParameterCapture>(&input.proof.source);
      Require(capture && depth && *depth == capture->identity.depth && storage.slot.value == capture->identity.slot.value);
    } else if (function) {
      Require(std::holds_alternative<CellParameterFunction>(input.proof.source));
    } else if (literal) {
      Require(std::holds_alternative<CellParameterLiteral>(input.proof.source));
    } else {
      const auto* allocation = std::get_if<CellParameterAllocation>(&input.proof.source);
      Require(aggregate && allocation && allocation->kind == *aggregate);
    }
    const FlowPoint points[]{port.argument,port.decision,port.provided,port.missing,port.initialized,port.caller_exception};
    for(std::size_t a=0;a<6;++a)for(std::size_t b=0;b<a;++b)Require(points[a]!=points[b]);
    Require(port.parameter.value==input.proof.parameter&&port.initializer==input.initializer&&port.caller_exception==flow.terminal);
    Require(port.initialized.value<flow.events.size()&&flow.events[port.initialized.value].definition.has_value());
    const auto definition=*flow.events[port.initialized.value].definition;
    Require(definition.value<flow.definitions.size()&&flow.definitions[definition.value].binding==input.parameter&&flow.definitions[definition.value].kind==FlowDefinitionKind::kParameter);
    Require(boundaries[port.parameter.value].commit==port.initialized);
    for(auto point:{port.argument,port.decision,port.provided,port.missing}) {
      Require(point.value<flow.events.size());const auto& e=flow.events[point.value];
      Require(e.kind==FlowEventKind::kControl&&!e.read&&!e.definition&&!e.expression&&!e.effects);
    }
    const auto ordinal=port.parameter.value;
    if(ordinal){Require(boundaries[ordinal-1].commit.has_value());edges(*boundaries[ordinal-1].commit,{{port.argument,FlowCompletion::kNormal}});}
    else VerifyParameterEntry(flow, port.argument);
    if(ordinal+1<boundaries.size()){Require(boundaries[ordinal+1].start.has_value());edges(port.initialized,{{*boundaries[ordinal+1].start,FlowCompletion::kNormal}});}
    else edges(port.initialized,{{flow.statements[tree.body.value],FlowCompletion::kNormal}});
    edges(port.argument,{{port.decision,FlowCompletion::kNormal}});
    edges(port.decision,{{port.provided,FlowCompletion::kNotTaken},{flow.expressions[input.initializer.value],FlowCompletion::kTaken}});
    edges(port.provided,{{port.initialized,FlowCompletion::kNormal}});
    edges(port.missing,{{port.initialized,FlowCompletion::kNormal}});
    Require(input.initializer.value<flow.actions.size()&&flow.actions[input.initializer.value]);
    const auto& action=*flow.actions[input.initializer.value];
    Require(action.before.value<flow.events.size());const auto& read_event=flow.events[action.before.value];
    Require(read_event.expression == input.initializer && read_event.entry_evaluation && !read_event.definition && !read_event.owner);
    if (outer) {
      Require(read_event.kind == FlowEventKind::kRead && read_event.read == *outer);
      Require(read_event.effects && read_event.effects->exceptional == analysis::ExceptionalCompletion::kMayThrow);
    } else {
      Require(read_event.kind == FlowEventKind::kEvaluation && !read_event.read);
      const auto& expression = tree.expressions[input.initializer.value].expression;
      const auto expected = NormalValueEffects(expression, {}, kSourceResourceFailures);
      Require(read_event.effects && read_event.effects->normal == expected.normal &&
          read_event.effects->before_throw == expected.before_throw && read_event.effects->exceptional == expected.exceptional &&
          read_event.effect == expected.Evaluation());
      Require(!signature_actions[action.before.value]); signature_actions[action.before.value] = 1;
      if (function) {
        const auto* created = std::get_if<FunctionExpr>(&expression);
        Require(created && created->child == function->child && created->captures.count == function->captures.size() &&
            created->captures.first <= tree.closure_captures.size() &&
            created->captures.count <= tree.closure_captures.size() - created->captures.first);
        for (std::size_t c = 0; c < function->captures.size(); ++c) {
          const auto symbol = function->captures[c];
          Require(tree.closure_captures[created->captures.first + c] == symbol && expected_captures.size() < expected_captures.capacity());
          expected_captures.emplace_back(action.before, symbol);
        }
      } else if (aggregate) {
        Require(EmptyAggregateKind(expression) == *aggregate);
      } else {
        Require(literal && std::holds_alternative<TreeLiteral>(expression));
      }
    }
    Require(action.normal==port.missing&&action.exceptions.thrown==flow.terminal&&!action.exceptions.finalizer);
    const auto start=flow.expressions[input.initializer.value];
    if(start!=action.before)edges(start,{{action.before,FlowCompletion::kNormal}});
    if (literal) {
      edges(action.before,{{port.missing,FlowCompletion::kNormal}});
    } else {
      // Required actions retain the conservative throw edge independently of
      // the source contract's resource-failure exclusions.
      edges(action.before,{{port.missing,FlowCompletion::kNormal},{flow.terminal,FlowCompletion::kThrow}});
    }
  }
  // FunctionExpr carries an exhaustive capture range. Unrelated class-body
  // capability gaps do not weaken this per-creation identity check.
  for (const auto& capture : flow.unit_captures) {
    Require(capture.point.value < signature_actions.size());
    if (!signature_actions[capture.point.value]) continue;
    Require(actual_captures.size() < capture_count);
    actual_captures.emplace_back(capture.point, capture.binding);
  }
  Require(actual_captures.size() == expected_captures.size());
  const auto less = [&](const auto& a, const auto& b) { return a < b; };
  std::sort(expected_captures.begin(), expected_captures.end(), less);
  std::sort(actual_captures.begin(), actual_captures.end(), less);
  for (std::size_t i = 0; i < expected_captures.size(); ++i) {
    Require(expected_captures[i] == actual_captures[i]);
  }
}
}
