// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "live_binding_boundaries.h"
#include "point_binding_index.h"
#include "primitive_value.h"
#include "recovery_scratch.h"
#include <bit>
#include <limits>
#include <algorithm>
#include <stdexcept>
namespace abcd::source {
namespace {
std::variant<FlowConstants,TreeStructureError> SolveConstants(
    const LiveBindingBoundaries&,std::span<const FlowDefinitionValue>,
    FlowValueEquations,std::span<const TreeLiteral>,std::span<const std::u16string>);
}
FlowValueEquation FlowValueEquations::operator[](std::size_t i) const {
  RequireTree(i<base.size(),TreeStructureError::kOwnership);
  if(!transports.empty()&&transports[i])return FlowPrimitiveReference{transports[i]->replacement};
  if(!replacements.empty()&&replacements[i])return FlowExpressionValue{*replacements[i]};
  if(!read_values.empty()&&read_values[i])return FlowPrimitiveReference{*read_values[i]};
  if(!read_sources.empty()&&read_sources[i])return FlowBindingValue{*read_sources[i]};
  auto equation=base[i];
  if(const auto* read=std::get_if<FlowBindingValue>(&equation);read&&!bindings.empty()) {
    RequireTree(read->binding.value<bindings.size(),TreeStructureError::kOwnership);
    equation=bindings[read->binding.value];
  }
  if(const auto* read=std::get_if<FlowBindingValue>(&equation);read&&!invariants.empty()) {
    RequireTree(read->binding.value<invariants.size(),TreeStructureError::kOwnership);
    if(const auto& known=invariants[read->binding.value];known&&known->literal)return FlowPrimitiveReference{*known->literal};
  }
  return equation;
}
std::variant<FlowConstants,TreeStructureError> AnalyzeFlowConstants(
    const RecoveryFlow& flow,const FlowLiveness& live,std::span<const FlowDefinitionValue> values) {
  return AnalyzeFlowConstants(flow,live,values,FlowValueEquations{},{},{});
}
std::variant<FlowConstants,TreeStructureError> AnalyzeFlowConstants(
    const RecoveryFlow& flow,const FlowLiveness& live,std::span<const FlowDefinitionValue> values,
    std::span<const FlowValueEquation> expressions,std::span<const TreeLiteral> primitives,
    std::span<const std::u16string> texts) {
  return AnalyzeFlowConstants(flow,live,values,FlowValueEquations{expressions,{},{}},primitives,texts);
}
std::variant<FlowConstants,TreeStructureError> AnalyzeFlowConstants(
    const RecoveryFlow& flow,const FlowLiveness& live,std::span<const FlowDefinitionValue> values,
    FlowValueEquations expressions,std::span<const TreeLiteral> primitives,
    std::span<const std::u16string> texts) {
  try {
    return AnalyzeFlowConstants(CollectLiveBindingBoundaries(flow, live), values, expressions, primitives, texts);
  } catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
std::variant<FlowConstants,TreeStructureError> AnalyzeFlowConstants(
    const LiveBindingBoundaries& boundaries, std::span<const FlowDefinitionValue> values,
    FlowValueEquations expressions, std::span<const TreeLiteral> primitives,
    std::span<const std::u16string> texts) {
  const auto& flow = boundaries.flow;
  if(expressions.completed_reads.empty())return SolveConstants(boundaries,values,expressions,primitives,texts);
  try {
    RequireTree(expressions.completed_reads.size()==expressions.size(),TreeStructureError::kOwnership);
    // Freeze binding invariants before contextual refinement. They prove all
    // retained definitions/entry demand and survive conservative unreachable
    // incoming facts. A provisional contextual value must never erase that
    // independent stronger proof. Both domains consume the same equations.
    auto initial=SolveConstants(boundaries,values,
        {expressions.base,expressions.replacements,expressions.bindings,{},expressions.read_values,{},expressions.transports,expressions.read_sources},primitives,texts);
    if(const auto* error=std::get_if<TreeStructureError>(&initial))throw *error;
    auto invariant=std::get<FlowConstants>(std::move(initial));
    const FlowValueEquations refined{expressions.base,expressions.replacements,expressions.bindings,
        expressions.completed_reads,expressions.read_values,invariant.values,expressions.transports,expressions.read_sources};
    bool candidate=false;
    for(const auto& reference:flow.references) {
      const auto* id=std::get_if<ExprId>(&reference.site);
      if(reference.kind!=FlowReferenceKind::kRead||!id)continue;
      RequireTree(id->value<refined.size()&&reference.binding.value<flow.bindings.size(),TreeStructureError::kOwnership);
      candidate|=expressions.completed_reads[id->value]&&flow.bindings[reference.binding.value].exposure==FlowBindingExposure::kPrivate&&
          std::holds_alternative<FlowBindingValue>(refined[id->value]);
    }
    if(!candidate){return invariant;}
    auto analyzed=SolveConstants(boundaries,values,refined,primitives,texts);
    if(const auto* error=std::get_if<TreeStructureError>(&analyzed))throw *error;
    auto result=std::get<FlowConstants>(std::move(analyzed));
    for(std::size_t i=0;i<result.values.size();++i){if(invariant.values[i])result.values[i]=invariant.values[i];}
    // All-read substitution requires the independent all-definition invariant;
    // contextual primitive/symbolic reads remain occurrence-specific values.
    result.bindings=std::move(invariant.bindings);
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
namespace {
std::variant<FlowConstants,TreeStructureError> SolveConstants(
    const LiveBindingBoundaries& boundaries,std::span<const FlowDefinitionValue> values,
    FlowValueEquations expressions,std::span<const TreeLiteral> primitives,
    std::span<const std::u16string> texts) {
  const auto& flow = boundaries.flow;
  const auto& live = boundaries.live;
  try {
    RequireTree(live.reachable.empty()||live.reachable.size()==flow.events.size(),TreeStructureError::kOwnership);
    const auto reachable=[&](FlowPoint point){
      if(live.reachable.empty())return true;
      RequireTree(point.value<live.reachable.size(),TreeStructureError::kTarget);return live.reachable[point.value]!=0;
    };
    RequireTree(values.size()==flow.definitions.size()&&live.live_definitions.size()==values.size(),TreeStructureError::kOwnership);
    RequireTree(expressions.replacements.empty()||expressions.replacements.size()==expressions.size(),TreeStructureError::kOwnership);
    RequireTree(expressions.completed_reads.empty()||expressions.completed_reads.size()==expressions.size(),TreeStructureError::kOwnership);
    RequireTree(expressions.read_values.empty()||expressions.read_values.size()==expressions.size(),TreeStructureError::kOwnership);
    RequireTree(expressions.read_sources.empty()||expressions.read_sources.size()==expressions.size(),TreeStructureError::kOwnership);
    RequireTree(expressions.transports.empty()||expressions.transports.size()==expressions.size(),TreeStructureError::kOwnership);
    struct ValueId {std::uint32_t value;};
    struct Dependency {ValueId target; FlowLink next;};
    enum class ValueKind : std::uint8_t {kUnresolved,kPrimitive,kBinding,kUnknown};
    // Terminal values need no mutable node, and binding reads use their binding
    // node directly. This contracts identities without discarding any operand.
    // A primitive and a binding never coexist. Store one identity alongside
    // the tag, with an independent presence bit for unnumbered literals.
    struct Value {
      const TreeLiteral* primitive = nullptr;
      std::uint32_t identity = 0;
      ValueKind kind = ValueKind::kUnresolved;
      bool numbered = false;
      Value() = default;
      Value(ValueKind tag, const TreeLiteral* data, std::optional<PrimitiveId> id)
          : primitive(data), identity(id ? id->value : 0), kind(tag), numbered(id.has_value()) {}
      explicit Value(SymbolId symbol) : identity(symbol.value), kind(ValueKind::kBinding), numbered(true) {}
      std::optional<PrimitiveId> Literal() const {
        if (numbered && kind == ValueKind::kPrimitive) return PrimitiveId{identity};
        return {};
      }
    };
    const auto bindings=flow.bindings.size();
    PhaseArena scratch;
    std::pmr::vector<std::uint8_t> stable(&scratch);stable.resize(bindings);
    for(std::size_t i=0;i<bindings;++i){const auto& source=flow.bindings[i];
      if(source.stable_entry)RequireTree(source.kind==BindingKind::kParameter||source.kind==BindingKind::kFunctionSelf,TreeStructureError::kBinding);
      stable[i]=source.stable_entry;}
    // A stable entry identity is grounded only while every retained definition
    // is its entry initialization. A body write, even dead or unreachable, may
    // change a binding-valued result and defeats this all-definition invariant.
    for(const auto& definition:flow.definitions){RequireTree(definition.binding.value<bindings,TreeStructureError::kBinding);
      if(definition.kind!=FlowDefinitionKind::kParameter&&definition.kind!=FlowDefinitionKind::kRestParameter&&definition.kind!=FlowDefinitionKind::kFunctionSelf)stable[definition.binding.value]=0;}
    for(const auto& reference:flow.references){RequireTree(reference.binding.value<bindings,TreeStructureError::kBinding);
      if(reference.kind==FlowReferenceKind::kWrite)stable[reference.binding.value]=0;}

    RequireTree(expressions.size()<=std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
    const auto transfer=[](const FlowValueEquation& equation){return !std::holds_alternative<UnknownFlowValue>(equation)&&!std::holds_alternative<FlowPrimitiveReference>(equation)&&!std::holds_alternative<FlowBindingValue>(equation);};
    const auto binding=[&](SymbolId id){RequireTree(id.value<bindings,TreeStructureError::kOwnership);return ValueId{id.value};};
    std::pmr::vector<std::optional<ValueId>> expression_nodes(&scratch);std::pmr::vector<ExprId> equations(&scratch);
    expression_nodes.resize(expressions.size());
    constexpr auto max_nodes = std::numeric_limits<std::uint32_t>::max();
    RequireTree(bindings <= max_nodes, TreeStructureError::kResourceLimit);
    for(std::size_t i=0;i<expressions.size();++i) {
      const auto equation=expressions[i];
      if(const auto* literal=std::get_if<FlowPrimitiveReference>(&equation))
        RequireTree(literal->primitive.value<primitives.size(),TreeStructureError::kOwnership);
      if(const auto* read=std::get_if<FlowBindingValue>(&equation))expression_nodes[i]=binding(read->binding);
      if(!transfer(equation))continue;
      RequireTree(equations.size() < max_nodes - bindings, TreeStructureError::kResourceLimit);
      expression_nodes[i]=ValueId{static_cast<std::uint32_t>(bindings+equations.size())};
      equations.push_back({static_cast<std::uint32_t>(i)});
    }
    const auto fact_begin = bindings + equations.size();
    // Specialize normal values at actual completed private reads. Their sparse
    // incoming liveness facts are shared by every consumer; no read x definition
    // product is materialized. Observable cells keep invariant/unknown values.
    std::pmr::vector<std::uint8_t> has_value_source(&scratch);
    has_value_source.resize(bindings);
    std::copy(stable.begin(),stable.end(),has_value_source.begin());
    for(std::size_t i=0;i<values.size();++i) {
      // These definitions cannot seed a known value at any occurrence.
      // Keep every potentially grounded copy, choice and captured value.
      if(std::holds_alternative<UnknownFlowValue>(values[i]))continue;
      if(const auto* source=std::get_if<FlowExpressionValue>(&values[i])) {
        if(source->expression.value<expressions.size()&&
            std::holds_alternative<UnknownFlowValue>(expressions[source->expression.value]))continue;
      }
      has_value_source[flow.definitions[i].binding.value]=1;
    }
    const auto read_site=[&](const FlowReference& reference)->std::optional<ExprId> {
      if(expressions.completed_reads.empty()||reference.kind!=FlowReferenceKind::kRead||!reachable(reference.point))return {};
      const auto* id=std::get_if<ExprId>(&reference.site);if(!id)return {};
      RequireTree(id->value<expressions.size()&&reference.binding.value<bindings,TreeStructureError::kOwnership);
      const auto equation=expressions[id->value];const auto* read=std::get_if<FlowBindingValue>(&equation);
      if(!read||!expressions.completed_reads[id->value]||flow.bindings[reference.binding.value].exposure!=FlowBindingExposure::kPrivate)return {};
      RequireTree(read->binding==reference.binding,TreeStructureError::kOwnership);
      return has_value_source[reference.binding.value] ? std::optional{*id} : std::nullopt;
    };
    std::pmr::vector<std::uint8_t> read_bindings(&scratch);read_bindings.resize(bindings);
    struct CompletedRead { ExprId id; LiveBinding source; };
    std::pmr::vector<CompletedRead> reads(&scratch);
    if (!expressions.completed_reads.empty()) {
      for (const auto& reference : flow.references) {
        if (const auto id = read_site(reference)) {
          reads.push_back({*id, {reference.point, reference.binding}});
          read_bindings[reference.binding.value] = 1;
        }
      }
    }
    bool occurrence_values = !reads.empty();
    for(const auto& definition:flow.definitions) {
      if(!definition.input)continue;
      RequireTree(definition.input->binding.value<bindings&&definition.input->point.value<flow.events.size(),TreeStructureError::kOwnership);
      if(has_value_source[definition.input->binding.value]&&
          flow.bindings[definition.input->binding.value].exposure==FlowBindingExposure::kPrivate) {
        read_bindings[definition.input->binding.value]=1;occurrence_values=true;
      }
    }
    const auto live_facts = live.live_in.View();
    constexpr auto word_bits = std::numeric_limits<std::uint64_t>::digits;
    struct FactWord { std::uint64_t mask = 0; std::uint32_t before = 0; };
    std::pmr::vector<FactWord> selected_facts(&scratch);
    std::pmr::vector<std::uint32_t> fact_ids(&scratch);
    std::size_t fact_count = 0;
    const auto selected = [&](LiveBinding fact) { return read_bindings[fact.binding.value] && reachable(fact.point); };
    if(occurrence_values) {
      RequireTree(live_facts.size() <= std::numeric_limits<std::uint32_t>::max(), TreeStructureError::kResourceLimit);
      std::optional<LiveBinding> previous;
      for(const auto& fact:live.live_in) {
        RequireTree(fact.binding.value<bindings&&fact.point.value<flow.events.size()&&(!previous||*previous<fact),TreeStructureError::kOwnership);
        previous = fact;
        fact_count += selected(fact);
      }
      const auto words = live_facts.size() / word_bits + (live_facts.size() % word_bits != 0);
      // A dense selection shares the original fact numbers. The word
      // prefix maps them to lattice numbers without copying selected IDs.
      if (fact_count && std::uint64_t{words} * sizeof(FactWord) <=
              std::uint64_t{fact_count} * sizeof(std::uint32_t))
        selected_facts.resize(words);
      else fact_ids.resize(fact_count);
      if (fact_count) {
        std::uint32_t next = 0, i = 0;
        for (const auto fact : live.live_in) {
          if (selected_facts.empty()) {
            if (selected(fact)) fact_ids[next++] = i;
          } else {
            auto& word = selected_facts[i / word_bits];
            const auto bit = i % word_bits;
            if (bit == 0) word.before = next;
            if (selected(fact)) { word.mask |= std::uint64_t{1} << bit; ++next; }
          }
          ++i;
        }
      }
    }
    const PointBindingIndex facts_by_point(std::span<const std::uint32_t>{fact_ids},
        flow.events.size(), bindings, [&](std::uint32_t id) { return live_facts[id]; }, &scratch);
    const auto find_fact = [&](LiveBinding fact) -> std::optional<std::size_t> {
      if (selected_facts.empty()) return facts_by_point.Find(fact);
      const auto found = live_facts.Find(fact, [&](LiveBinding left, LiveBinding right) {
        return left < right;
      });
      if (!found) return {};
      const auto& word = selected_facts[*found / word_bits];
      const auto bit = std::uint64_t{1} << (*found % word_bits);
      if (!(word.mask & bit)) return {};
      return word.before + std::popcount(word.mask & (bit - 1));
    };
    const auto visit_facts = [&](const auto& visit) {
      if (selected_facts.empty()) {
        for (std::uint32_t i = 0; i < fact_ids.size(); ++i) visit(i, fact_ids[i]);
        return;
      }
      for (std::size_t i = 0; i < selected_facts.size(); ++i) {
        const auto& word = selected_facts[i];
        auto id = word.before;
        for (auto bits = word.mask; bits; bits &= bits - 1)
          visit(id++, i * word_bits + std::countr_zero(bits));
      }
    };
    // A single preserved incoming value with no definition is an equality.
    // Contract those edges before allocating lattice states and dependencies.
    // A join, a storage reset, a definition and the entry keep their own
    // equation. An unseeded cycle keeps one equation so it still becomes
    // unknown at the same fixed point.
    constexpr auto representative_bit = std::uint32_t{1} << (std::numeric_limits<std::uint32_t>::digits - 1);
    RequireTree(fact_count < representative_bit, TreeStructureError::kResourceLimit);
    std::pmr::vector<std::uint32_t> fact_states(&scratch);
    fact_states.resize(fact_count);
    for (std::uint32_t i = 0; i < fact_states.size(); ++i) { fact_states[i] = i; }
    const auto representative = [&](std::uint32_t at) {
      auto root = at;
      while (fact_states[root] != root) { root = fact_states[root]; }
      while (at != root) {
        const auto next = fact_states[at];
        fact_states[at] = root;
        at = next;
      }
      return root;
    };
    visit_facts([&](std::uint32_t i, std::size_t live_id) {
      const auto fact = live_facts[live_id];
      if (fact.point == flow.entry) return;
      const FlowEdge* incoming = nullptr;
      for (auto link = flow.events[fact.point.value].incoming; link; link = flow.edges[*link].incoming) {
        const auto& edge = flow.edges[*link];
        if (!reachable(edge.from)) continue;
        if (incoming) { incoming = nullptr; break; }
        incoming = &edge;
      }
      if (!incoming) return;
      const auto defined = flow.events[incoming->from.value].definition;
      if ((defined && flow.definitions[defined->value].binding == fact.binding) ||
          flow.TransferBinding(fact.binding, *incoming) != FlowUnitTransfer::kPreserved) return;
      if (const auto source = find_fact({incoming->from, fact.binding}))
        fact_states[i] = representative(static_cast<std::uint32_t>(*source));
    });
    for (std::uint32_t i = 0; i < fact_states.size(); ++i) {
      fact_states[i] = representative(i);
    }
    std::uint32_t state_count = 0;
    for (std::uint32_t i = 0; i < fact_states.size(); ++i) {
      if (fact_states[i] == i) fact_states[i] = representative_bit | state_count++;
    }
    for (auto& state : fact_states) {
      if (!(state & representative_bit)) state = fact_states[state] & ~representative_bit;
    }
    const auto read_begin=fact_begin+state_count;std::size_t size=read_begin;
    RequireTree(read_begin>=fact_begin&&read_begin<=std::numeric_limits<std::uint32_t>::max(),TreeStructureError::kResourceLimit);
    for (const auto& read : reads) {
      auto& node = expression_nodes[read.id.value];
      RequireTree(node.has_value(), TreeStructureError::kOwnership);
      if (node->value < bindings) {
        RequireTree(size < max_nodes, TreeStructureError::kResourceLimit);
        node = ValueId{static_cast<std::uint32_t>(size++)};
      } else RequireTree(node->value >= read_begin, TreeStructureError::kOwnership);
    }
    const auto fact_node=[&](LiveBinding fact)->std::optional<ValueId> {
      const auto found = find_fact(fact);
      if (!found) return {};
      return ValueId{static_cast<std::uint32_t>(fact_begin + (fact_states[*found] & ~representative_bit))};
    };
    const auto fact_inputs=[&](std::size_t id,const auto& node,const auto& definition) {
      const auto fact=live_facts[id];const auto& event=flow.events[fact.point.value];
      if(fact.point==flow.entry||!event.incoming)node(std::optional<ValueId>{});
      const auto transfer = flow.TransferForBinding(fact.binding);
      for(auto edge=event.incoming;edge;edge=flow.edges[*edge].incoming) {
        const auto predecessor=flow.edges[*edge].from;if(!reachable(predecessor))continue;const auto defined=flow.events[predecessor.value].definition;
        if(transfer(flow.edges[*edge])!=FlowUnitTransfer::kPreserved)node(std::optional<ValueId>{});
        else if(defined&&flow.definitions[defined->value].binding==fact.binding)definition(values[defined->value]);
        else node(fact_node({predecessor,fact.binding}));
      }
    };
    const auto expression=[&](ExprId id){RequireTree(id.value<expressions.size(),TreeStructureError::kOwnership);return expression_nodes[id.value];};
    const auto retained=[&](std::size_t i){return (flow.definitions[i].kind!=FlowDefinitionKind::kUndefined&&flow.definitions[i].kind!=FlowDefinitionKind::kIterationCopy)||live.live_definitions[i];};
    std::pmr::vector<Value> states(&scratch);std::pmr::vector<FlowLink> heads(&scratch);
    std::pmr::vector<std::uint8_t> queued(&scratch);std::pmr::vector<ValueId> pending(&scratch);std::pmr::vector<Dependency> dependencies(&scratch);
    states.resize(size);heads.resize(size);queued.resize(size);pending.reserve(size);
    const auto inputs=[&](const auto& equation,const auto& visit) {
      std::visit([&](const auto& value) {
        using T=std::decay_t<decltype(value)>;
        if constexpr(std::is_same_v<T,FlowBindingValue>)visit(std::optional{binding(value.binding)});
        else if constexpr(std::is_same_v<T,FlowCapturedValue>)visit(fact_node({value.point,value.binding}));
        else if constexpr(std::is_same_v<T,FlowExpressionValue>)visit(expression(value.expression));
        else if constexpr(std::is_same_v<T,FlowChoiceValue>){visit(expression(value.condition));visit(expression(value.consequent));visit(expression(value.alternate));}
        else if constexpr(std::is_same_v<T,FlowLogicalValue>){visit(expression(value.left));visit(expression(value.right));}
        else static_assert(std::is_same_v<T,UnknownFlowValue>||std::is_same_v<T,FlowPrimitiveReference>||std::is_same_v<T,FlowPrimitiveValue>);
      },equation);
    };
    // Links are indices, so growth cannot invalidate the worklist. Build
    // them in one pass without repeating predecessor and captured-fact lookups.
    dependencies.reserve(size);
    const auto depend = [&](ValueId source, ValueId target) {
      RequireTree(dependencies.size() < max_nodes, TreeStructureError::kResourceLimit);
      const FlowLink id{dependencies.size()};
      dependencies.push_back({target, heads[source.value]});
      heads[source.value] = id;
    };
    const Value unknown{ValueKind::kUnknown,nullptr,{}};
    const auto read_expression=[&](ExprId id) {
      if(const auto source=expression(id))return states[source->value];
      const auto equation=expressions[id.value];
      if(const auto* literal=std::get_if<FlowPrimitiveReference>(&equation))
        return Value{ValueKind::kPrimitive,&primitives[literal->primitive.value],literal->primitive};
      return unknown;
    };
    const auto primitive=[](const FlowPrimitiveValue& value){return Value{ValueKind::kPrimitive,&value.value,value.literal};};
    const auto join=[&](Value a,const Value& b) {
      if(a.kind==ValueKind::kUnknown||b.kind==ValueKind::kUnresolved)return a;
      if(b.kind==ValueKind::kUnknown)return unknown;
      if(a.kind==ValueKind::kUnresolved)return b;
      if(a.kind!=b.kind)return unknown;
      if(a.kind==ValueKind::kBinding)return a.identity==b.identity?a:unknown;
      if(!SamePrimitiveValue(*a.primitive,*b.primitive))return unknown;
      if (!a.numbered && b.numbered) { a.identity = b.identity; a.numbered = true; }
      return a;
    };
    const auto update=[&](ValueId id,const Value& value) {
      auto& current=states[id.value];const auto merged=join(current,value);
      if (merged.kind == current.kind && merged.numbered == current.numbered &&
          merged.identity == current.identity) return;
      current=merged;if(!queued[id.value]){queued[id.value]=1;pending.push_back(id);}
    };
    const auto connect_value=[&](const FlowDefinitionValue& value,ValueId target) {
      std::visit([&](const auto& source) {
        using T=std::decay_t<decltype(source)>;
        if constexpr(std::is_same_v<T,FlowBindingValue>)depend(binding(source.binding),target);
        else if constexpr(std::is_same_v<T,FlowCapturedValue>){if(const auto id=fact_node({source.point,source.binding}))depend(*id,target);else update(target,unknown);}
        else if constexpr(std::is_same_v<T,FlowExpressionValue>){if(const auto id=expression(source.expression))depend(*id,target);else update(target,read_expression(source.expression));}
        else if constexpr(std::is_same_v<T,FlowPrimitiveValue>)update(target,primitive(source));
        else {static_assert(std::is_same_v<T,UnknownFlowValue>);update(target,unknown);}
      },value);
    };
    for(std::size_t i=0;i<bindings;++i){if(stable[i])update(binding({static_cast<std::uint32_t>(i)}),Value(SymbolId{static_cast<std::uint32_t>(i)}));}
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (!retained(i)) continue;
      const auto target = binding(flow.definitions[i].binding);
      if (stable[target.value]) inputs(values[i], [](auto) {});  // Validate even unused operands.
      else connect_value(values[i], target);
    }
    visit_facts([&](std::uint32_t i, std::size_t live_id) {
      if(!(fact_states[i]&representative_bit))return;
      const ValueId target{static_cast<std::uint32_t>(fact_begin+(fact_states[i]&~representative_bit))};
      fact_inputs(live_id,[&](std::optional<ValueId> source){if(source)depend(*source,target);else update(target,unknown);},
          [&](const FlowDefinitionValue& value){connect_value(value,target);});
    });
    for (const auto& read : reads) {
      const auto target = *expression(read.id);
      if (const auto source = fact_node(read.source)) depend(*source, target);
      else update(target, unknown);
    }
    for(const auto id:equations) {
      const auto target=*expression(id);
      inputs(expressions[id.value],[&](std::optional<ValueId> source){if(source)depend(*source,target);});
    }
    for (std::size_t i = 0; i < bindings; ++i) {
      if (!stable[i] && (flow.bindings[i].exposure != FlowBindingExposure::kPrivate || boundaries.external[i]))
        update(binding({static_cast<std::uint32_t>(i)}), unknown);
    }
    const auto truth=[&](const TreeLiteral& value){if(const auto* text=std::get_if<TextId>(&value))RequireTree(text->value<texts.size(),TreeStructureError::kOwnership);return PrimitiveTruth(value,texts);};
    const auto evaluate=[&](ValueId id) {
      return std::visit([&](const auto& value)->Value {
        using T=std::decay_t<decltype(value)>;
        if constexpr(std::is_same_v<T,FlowBindingValue>)return states[binding(value.binding).value];
        else if constexpr(std::is_same_v<T,FlowExpressionValue>)return read_expression(value.expression);
        else if constexpr(std::is_same_v<T,FlowChoiceValue>) {
          const auto condition=read_expression(value.condition);
          const auto a=read_expression(value.consequent),b=read_expression(value.alternate);
          if(condition.kind==ValueKind::kPrimitive)return truth(*condition.primitive)?a:b;
          // Equal known arms ground the result independently of the predicate.
          if(condition.kind==ValueKind::kUnresolved) {
            if (a.kind != ValueKind::kUnresolved && a.kind != ValueKind::kUnknown && a.kind == b.kind) {
              const auto merged = join(a, b);
              if (merged.kind != ValueKind::kUnknown) return merged;
            }
            return {};
          }
          return join(a,b);
        }else if constexpr(std::is_same_v<T,FlowLogicalValue>) {
          const auto left=read_expression(value.left);
          if(left.kind==ValueKind::kBinding)return join(left,read_expression(value.right));
          if(left.kind!=ValueKind::kPrimitive)return left;
          bool right=false;
          switch(value.operation) {
            case TreeLogical::kAnd:right=truth(*left.primitive);break;
            case TreeLogical::kOr:right=!truth(*left.primitive);break;
            case TreeLogical::kNullish:right=PrimitiveNullish(*left.primitive);break;
          }
          return right?read_expression(value.right):left;
        }else if constexpr(std::is_same_v<T,FlowPrimitiveReference>)return {ValueKind::kPrimitive,&primitives[value.primitive.value],value.primitive};
        else {static_assert(std::is_same_v<T,UnknownFlowValue>);return unknown;}
      },expressions[equations[id.value-bindings].value]);
    };
    // Initialize transfers with terminal operands that have no dependency node.
    // A selected known arm still supplies its value despite an unknown sibling.
    for(std::size_t i=bindings;i<fact_begin;++i){const ValueId id{static_cast<std::uint32_t>(i)};update(id,evaluate(id));}
    // Flat constant lattice (Wegman/Zadeck value propagation), without changing
    // executable edges. Each node advances bottom->known->unknown at most;
    // a printable identity adds at most one notification. Incremental joins
    // avoid rescanning all definitions when one dependency changes.
    const auto solve=[&] {
      while (!pending.empty()) {
        const auto source = pending.back();
        pending.pop_back();
        queued[source.value] = 0;
        for(auto edge=heads[source.value];edge;edge=dependencies[*edge].next) {
          const auto target=dependencies[*edge].target;
          update(target,target.value<bindings||target.value>=fact_begin?states[source.value]:evaluate(target));
        }
      }
    };
    solve();
    // Missing sources poison even a provisionally grounded dependent. Unseeded
    // cycles cannot silently contribute an ignored bottom to a value join.
    for(std::size_t i=0;i<bindings;++i){if(states[i].kind==ValueKind::kUnresolved)update({static_cast<std::uint32_t>(i)},unknown);}
    solve();
    for(std::size_t i=bindings;i<size;++i){if(states[i].kind==ValueKind::kUnresolved)update({static_cast<std::uint32_t>(i)},unknown);}
    solve();
    FlowConstants result;result.values.resize(bindings);result.bindings.resize(bindings);
    // Preserve expression order and emit each read once even for shared sites.
    if (!reads.empty()) {
      for (std::size_t i = 0; i < expression_nodes.size(); ++i) {
        const auto node = expression_nodes[i];
        if (!node || node->value < read_begin) continue;
        const auto& state = states[node->value];
        const ExprId id{static_cast<std::uint32_t>(i)};
        if (state.kind == ValueKind::kPrimitive && state.numbered)
          result.reads.push_back({id, PrimitiveId{state.identity}});
        else if (state.kind == ValueKind::kBinding)
          result.binding_reads.push_back({id, SymbolId{state.identity}});
      }
    }
    for(std::size_t i=0;i<bindings;++i){if(states[i].kind==ValueKind::kPrimitive)result.values[i]=FlowPrimitiveValue{*states[i].primitive,states[i].Literal()};
      else if(states[i].kind==ValueKind::kBinding)result.bindings[i]=SymbolId{states[i].identity};}
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}
}
