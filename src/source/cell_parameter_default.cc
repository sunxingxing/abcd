// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cell_parameter_default.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi_equations.h"
#include "../analysis/register_value_rule.h"
#include "operand_literal.h"
#include "primitive_value.h"
#include "abcd/source/source_tree.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
using namespace analysis;
using Error = CellParameterDefaultError;
struct CanonicalValue {
  ValueOperand operand;
  ValueId root;
};
bool IsSignatureImmediate(const ValueOperand& value) {
  if (const auto* special = std::get_if<SpecialValue>(&value)) {
    return *special == SpecialValue::kUndefined || *special == SpecialValue::kNull ||
        *special == SpecialValue::kTrue || *special == SpecialValue::kFalse;
  }
  return std::holds_alternative<analysis::IntegerLiteral>(value) ||
      std::holds_alternative<Float64Bits>(value);
}
std::optional<bool> LiteralPredicate(UnaryOperator op, const ValueOperand& value) {
  const auto literal = OperandLiteral(value);
  const auto* number = std::get_if<Float64Bits>(&value);
  if (!literal || (number && !analysis::detail::FloatNumberKinds(*number).IsNumber())) return {};
  switch (op) {
    case UnaryOperator::kToBoolean: return PrimitiveTruth(*literal, {});
    case UnaryOperator::kLogicalNot: return !PrimitiveTruth(*literal, {});
    case UnaryOperator::kFalseOrZero:
    case UnaryOperator::kTrueOrNonzeroNumber: {
      // Ark's branch predicates test exact tagged booleans/numbers.
      // In particular JNEZ takes NaN while ToBoolean does not.
      const bool nonzero = op == UnaryOperator::kTrueOrNonzeroNumber;
      if (const auto* boolean = std::get_if<BooleanLiteral>(&*literal))
        return boolean->value == nonzero;
      if (const auto* integer = std::get_if<source::IntegerLiteral>(&*literal))
        return (integer->value != 0) == nonzero;
      if (const auto* number = std::get_if<NumberLiteral>(&*literal))
        return (std::bit_cast<double>(number->bits) != 0) == nonzero;
      return false;
    }
    default: return {};
  }
}
std::optional<AggregateKind> EmptyAllocation(const ValueOp& op) {
  if (op.life != ValueLife::kLive || !op.result || op.use_count ||
      op.normal != LanguageEffect::kAllocation) return {};
  // The ISA can expose a caller allocation failure before the commit. The
  // common default proof checks that exit separately from the allocation kind.
  const bool allocation_only =
      (op.exceptional == ExceptionalCompletion::kImpossible && op.before_throw == LanguageEffect::kNone) ||
      (op.exceptional == ExceptionalCompletion::kMayThrow && op.before_throw == LanguageEffect::kAllocation);
  if (!allocation_only) return {};
  if (const auto* object = std::get_if<ValueObjectAllocation>(&op.operation); object && !object->literal)
    return AggregateKind::kObject;
  if (const auto* array = std::get_if<ValueArrayAllocation>(&op.operation); array && !array->literal)
    return AggregateKind::kArray;
  return {};
}
class Analysis {
 public:
  Analysis(const ValueProgram& g, const ValueEnvironments& e, const CellPlan& c,
      const ParameterPlan& p, SemanticBudget budget)
      : g_(g), e_(e), c_(c), p_(p), initial_(budget), left_(budget) {}
  CellParameterDefaultCost Cost() const { return {initial_.bytes-left_.bytes,initial_.work-left_.work}; }
  void Step(std::uint64_t n=1) { Require(n<=left_.work,Error::kWorkLimit); left_.work-=n; }
  void Charge(std::size_t n,std::size_t w) { Require(n<=left_.bytes/w,Error::kResourceLimit);left_.bytes-=n*w; }
  template<class T> void Size(std::vector<T>& v,std::size_t n) {
    Charge(n,sizeof(T));Step(n);v.resize(n);Charge(v.capacity()-n,sizeof(T));
  }
  template<class T> void Reserve(std::vector<T>& v,std::size_t n) {
    Charge(n,sizeof(T));v.reserve(n);Charge(v.capacity()-n,sizeof(T));
  }
  void Require(bool ok,Error error) const { if(!ok){auto f=failure_;f.kind=error;throw f;} }
  void At(OpId id) { failure_.location=OperationLocation(g_,id); }
  void Context(const CellParameterDefault& d, bool source = true) {
    failure_={};failure_.parameter=d.parameter;failure_.local=d.destination;
    if (source)
      if (const auto* capture = std::get_if<CellParameterCapture>(&d.source)) failure_.outer = capture->identity;
    At(d.branch);
  }
  void Index() {
    Require(g_.phases.empty(),Error::kCatchState);
    Require(p_.revision==g_.revision&&p_.cfg_revision==g_.cfg_revision,Error::kCorrespondence);
    const auto cells=VerifyCellPlan(g_,e_,c_,left_);
    if(const auto* error=std::get_if<CellError>(&cells))
      Require(false,*error==CellError::kResourceLimit?Error::kResourceLimit:*error==CellError::kWorkLimit?Error::kWorkLimit:Error::kCorrespondence);
    Step(std::get<std::uint64_t>(cells));
    auto flow=VerifyValueFlow(g_,left_);
    if(const auto* error=std::get_if<ValueAvailabilityError>(&flow))
      Require(false,*error==ValueAvailabilityError::kResourceLimit?Error::kResourceLimit:*error==ValueAvailabilityError::kWorkLimit?Error::kWorkLimit:Error::kCorrespondence);
    auto& f=std::get<ValueFlowProof>(flow);Charge(f.allocated_bytes,1);Step(f.work);dom_=std::move(f.dominators);
    Size(canonical_,g_.values.size());Size(colors_,g_.values.size());Reserve(path_,g_.values.size());
    // Copy identity is computed once even for reverse-numbered definitions.
    for(std::uint32_t i=0;i<g_.values.size();++i) {
      Step();if(colors_[i]==2)continue;ValueId v{i};path_.clear();CanonicalValue end{v,v};
      for(;;) {
        Step();Require(v.value<g_.values.size(),Error::kCorrespondence);
        if(colors_[v.value]==2){end=canonical_[v.value];break;}
        Require(colors_[v.value]!=1,Error::kCorrespondence);colors_[v.value]=1;path_.push_back(v);
        const auto* def=std::get_if<OpResult>(&g_.values[v.value].origin);
        if(!def||!std::holds_alternative<ValueCopy>(g_.ops[def->op.value].operation)||g_.ops[def->op.value].life!=ValueLife::kLive){end={v,v};break;}
        const auto& op=g_.ops[def->op.value];Require(op.use_count==1&&op.result==v&&Pure(op),Error::kCorrespondence);
        end={g_.uses[op.first_use.value].operand,v};
        if(const auto* next=std::get_if<ValueId>(&end.operand))v=*next;else break;
      }
      for(const auto x:path_){Step();canonical_[x.value]=end;colors_[x.value]=2;}
    }
    Size(guards_,g_.values.size());Size(guard_counts_,g_.values.size());Size(exit_,g_.ops.size());Size(role_,g_.ops.size());
    Size(region_,g_.blocks.size());Size(prefix_,g_.blocks.size());Size(walk_color_,g_.blocks.size());
    Reserve(stack_,g_.blocks.size());Size(compare_branch_,g_.ops.size());Size(load_compare_,g_.values.size());
    for(std::uint32_t i=0;i<g_.exceptional_exits.size();++i) {
      Step();const auto& x=g_.exceptional_exits[i];At(x.op);Require(!exit_[x.op.value],Error::kCatchState);
      exit_[x.op.value]=i;
    }
    for(std::uint32_t i=0;i<g_.ops.size();++i) {
      Step();const auto& op=g_.ops[i];if(op.life!=ValueLife::kLive)continue;At({i});
      if(std::holds_alternative<ValueGuard>(op.operation)) {
        const auto value=Operand({i},OperandRole::kGuardValue);
        if(const auto* id=std::get_if<ValueId>(&value)) {
          ++guard_counts_[id->value];if(!guards_[id->value])guards_[id->value]=OpId{i};
        }
      }
      if(const auto* binary=std::get_if<ValueBinary>(&op.operation); binary && (binary->op==BinaryOperator::kStrictEqual || binary->op==BinaryOperator::kStrictNotEqual)) {
        const auto a=Operand({i},OperandRole::kLeft),b=Operand({i},OperandRole::kRight);
        const auto value=Same(a,SpecialValue::kUndefined)?b:Same(b,SpecialValue::kUndefined)?a:ValueOperand{SpecialValue::kUndefined};
        if(const auto* id=std::get_if<ValueId>(&value)) { if(!load_compare_[id->value])load_compare_[id->value]=OpId{i}; }
      }
      if(std::holds_alternative<ValueBranch>(op.operation)) {
        const auto producer=Producer(Operand({i},OperandRole::kCondition));
        if(producer&&!compare_branch_[producer->value])compare_branch_[producer->value]=OpId{i};
      }
    }
    for (const auto& edge : g_.edges) {
      Step();
      Require(edge.kind != FlowEdgeKind::kException, Error::kCatchState);
    }
    auto post = BuildValuePostdominators(g_, {left_.bytes, left_.work});
    if(const auto* error=std::get_if<DominatorError>(&post))Require(false,*error==DominatorError::kResourceLimit?Error::kResourceLimit:*error==DominatorError::kWorkLimit?Error::kWorkLimit:Error::kCorrespondence);
    post_=std::get<DominatorTree>(std::move(post));Charge(post_.work.allocated_bytes,1);Step(post_.work.steps);
    failure_={};
  }
  std::vector<CellParameterDefault> Discover(std::uint32_t length) {
    std::vector<CellParameterDefault> out;Reserve(out,p_.formals.size());
    // Visit each cell access list once. No per-parameter method walk.
    for(std::uint32_t i=0;i<c_.cells.size();++i) {
      Step();const auto& cell=c_.cells[i];const auto* local=std::get_if<AllocatedCell>(&cell.storage);
      if(!local||cell.count<2)continue;
      const auto& first=c_.accesses[cell.first];if(first.kind!=CellAccessKind::kStore)continue;
      auto value=Operand(first.operation,OperandRole::kStoredValue);const auto* id=std::get_if<ValueId>(&value);
      if(!id)continue;const auto* def=std::get_if<EntryDefinition>(&g_.values[id->value].origin);
      const auto* param=def?std::get_if<ParameterEntry>(def):nullptr;if(!param||param->index<length)continue;
      CellParameterDefault d;d.parameter=param->index;d.entry=*id;d.local={i};d.destination={local->allocation,local->slot};d.initial_store=first.operation;
      const auto& second=c_.accesses[cell.first+1];d.test=second.operation;failure_={};failure_.parameter=d.parameter;failure_.local=d.destination;At(d.test);
      // Function.length identifies the first default. Later captured
      // formals may have ordinary reads or writes instead of a default.
      const bool first_default = d.parameter == length;
      if (second.kind != CellAccessKind::kLoad || !g_.ops[d.test.value].result) {
        Require(!first_default, Error::kLocalCell);
        continue;
      }
      const auto comparison=load_compare_[g_.ops[d.test.value].result->value];
      const auto decision = comparison ? compare_branch_[comparison->value] : std::nullopt;
      if (!decision) {
        Require(!first_default, Error::kParameterIdentity);
        continue;
      }
      d.comparison = *comparison;
      d.branch = *decision;
      At(d.branch);
      const auto join=post_.nodes[g_.ops[d.branch.value].block.value].parent;
      if (!join || join->value >= g_.blocks.size()) {
        Require(!first_default, Error::kBodyState);
        continue;
      }
      d.join = {join->value};
      const auto& branch=g_.ops[d.branch.value];const auto& block=g_.blocks[branch.block.value];Require(block.edge_count==2,Error::kParameterIdentity);
      const auto* binary=std::get_if<ValueBinary>(&g_.ops[d.comparison.value].operation);
      const auto* predicate=std::get_if<ValueBranch>(&branch.operation);
      Require(binary&&predicate,Error::kParameterIdentity);
      const bool positive=predicate->predicate==UnaryOperator::kTrueOrNonzeroNumber;
      Require(positive||predicate->predicate==UnaryOperator::kFalseOrZero,Error::kParameterIdentity);
      const bool missing_taken=(binary->op==BinaryOperator::kStrictEqual)==positive;
      for(std::uint32_t j=0;j<block.edge_count;++j){const EdgeId edge{block.first_edge.value+j};
        Require(g_.edges[edge.value].kind==FlowEdgeKind::kTaken||g_.edges[edge.value].kind==FlowEdgeKind::kFallthrough,Error::kParameterIdentity);
        ((g_.edges[edge.value].kind==FlowEdgeKind::kTaken)==missing_taken?d.missing:d.provided)=edge;}
      std::optional<OpId> fallback;
      for(std::uint32_t j=2;j<cell.count;++j){Step();const auto a=c_.accesses[cell.first+j];
        if(a.kind==CellAccessKind::kStore&&!dom_.Dominates({d.join.value},{g_.ops[a.operation.value].block.value})) {
          Require(!fallback,Error::kBodyState);fallback=a.operation;
        }}
      if (!fallback) {
        Require(!first_default, Error::kBodyState);
        continue;
      }
      d.fallback_store = *fallback;
      Require(out.size()<out.capacity(),Error::kParameterIdentity);out.push_back(d);
    }
    Step(out.size()*std::bit_width(out.size()+1));std::sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.parameter<b.parameter;});
    Require(!out.empty(),Error::kParameterIdentity);return out;
  }
  void ResolveSources(std::span<CellParameterDefault> defaults) {
    for (auto& d : defaults) {
      Step(); Context(d, false);
      const auto use=FindOperand(d.fallback_store,OperandRole::kStoredValue);
      const auto producer=Producer(Canon(g_.uses[use.value].operand));
      if(const auto literal=DefaultLiteral(d, use)) {
        d.source=*literal;
      } else if(producer&&std::holds_alternative<ValueFunctionCreation>(Op(*producer).operation)) {
        d.source=CellParameterFunction{*producer};
      } else if (const auto kind = producer ? EmptyAllocation(Op(*producer)) : std::nullopt) {
        d.source = CellParameterAllocation{*producer, *kind};
      } else {
        Require(producer.has_value(),Error::kOuterBinding);
        CellParameterCapture capture;capture.read=*producer;
        Require(c_.operations[capture.read.value].has_value(),Error::kOuterBinding);capture.cell=*c_.operations[capture.read.value];
        const auto* incoming=std::get_if<IncomingCell>(&c_.cells[capture.cell.value].storage);Require(incoming,Error::kOuterBinding);capture.identity={incoming->depth,incoming->slot};failure_.outer=capture.identity;
        Require(Op(capture.read).result&&guards_[Op(capture.read).result->value],Error::kGuard);capture.guard=*guards_[Op(capture.read).result->value];
        d.source=capture;
      }
    }
  }

  void VerifyRetained(const CellParameterDefault& d, std::uint32_t length) {
    Context(d, false);
    Require(d.parameter == length, Error::kParameterOrder);
    VerifyBoundary(d);
    const auto& local = c_.cells[d.local.value];
    Require(local.count >= 3 && c_.accesses[local.first].operation == d.initial_store &&
        c_.accesses[local.first + 1].operation == d.test, Error::kLocalCell);
    for (std::uint32_t i = 2; i < local.count; ++i) {
      Step(); const auto& access = c_.accesses[local.first + i];
      if (access.kind != CellAccessKind::kStore || access.operation == d.fallback_store) continue;
      Require(dom_.Dominates({d.join.value}, {Op(access.operation).block.value}), Error::kBodyState);
    }
    const auto store_block = Op(d.fallback_store).block;
    const auto missing = g_.edges[d.missing.value].target;
    Require(store_block != d.join && post_.Dominates({store_block.value}, {missing.value}),
        Error::kBodyState);
    bool initialized = false;
    Walk(missing, d.join, [&](WorkBlockId block) { initialized |= block == store_block; });
    Require(initialized, Error::kBodyState);
    Walk(g_.edges[d.provided.value].target, d.join, [&](WorkBlockId block) {
      Require(block != store_block, Error::kBodyState);
    });
  }

  void Verify(std::span<const CellParameterDefault> defaults,std::uint32_t length) {
    Require(!defaults.empty()&&defaults.front().parameter==length,Error::kParameterOrder);
    std::optional<WorkBlockId> last_effectful_default;
    for(std::size_t i=0;i<defaults.size();++i) {
      Step();const auto& d=defaults[i];Context(d);
      VerifyBoundary(d);
      const auto* capture=std::get_if<CellParameterCapture>(&d.source);
      const auto* literal=std::get_if<CellParameterLiteral>(&d.source);
      if (!literal) last_effectful_default = d.join;
      if(capture) {
        Require(capture->cell.value<c_.cells.size(),Error::kCorrespondence);
        Require(d.local!=capture->cell,Error::kAlias);
        const auto* outer=std::get_if<IncomingCell>(&c_.cells[capture->cell.value].storage);
        Require(outer&&outer->depth==capture->identity.depth&&outer->slot.value==capture->identity.slot.value,Error::kOuterBinding);
      }
      if(i)Require(defaults[i-1].parameter<d.parameter&&dom_.Dominates({defaults[i-1].join.value},{Op(d.branch).block.value}),Error::kParameterOrder);
      const auto& read = Op(d.Initializer());
      const auto& store = Op(d.fallback_store);
      if(d.Initializer()!=d.fallback_store)
        Require(read.result.has_value()&&Before(d.Initializer(),d.fallback_store),Error::kBodyState);
      const auto operand=FindOperand(d.fallback_store,OperandRole::kStoredValue);
      if(literal) {
        Require(DefaultLiteral(d, operand)==*literal&&!exit_[d.Initializer().value],Error::kCorrespondence);
      } else {
        Require(read.result&&Same(g_.uses[operand.value].operand,*read.result),Error::kBodyState);
      }
      if(capture) {
        const auto& guard=Op(capture->guard);
        Require(std::holds_alternative<ValueLexicalLoad>(read.operation)&&read.result&&c_.operations[capture->read.value]==capture->cell&&
            read.normal==(LanguageEffect::kLexicalRead|LanguageEffect::kEnvironmentRead)&&read.before_throw==LanguageEffect::kNone&&read.exceptional==ExceptionalCompletion::kImpossible,Error::kOuterBinding);
        Require(guard_counts_[read.result->value]==1,Error::kGuard);
        const auto* check=std::get_if<ValueGuard>(&guard.operation);
        Require(check&&check->name&&guard.normal==LanguageEffect::kGuard&&guard.before_throw==LanguageEffect::kGuard&&
            guard.exceptional==ExceptionalCompletion::kMayThrow&&Same(Operand(capture->guard,OperandRole::kGuardValue),*read.result)&&Before(capture->read,capture->guard)&&Before(capture->guard,d.fallback_store),Error::kGuard);
        At(capture->guard);Require(exit_[capture->guard.value].has_value(),Error::kCatchState);
        const auto& exit=g_.exceptional_exits[*exit_[capture->guard.value]];
        Require(!exit.handler&&exit.origin==guard.origin&&exit.before_throw==guard.before_throw,Error::kCatchState);
      } else if(!literal) {
        if (const auto* allocation = std::get_if<CellParameterAllocation>(&d.source)) {
          Require(EmptyAllocation(read) == allocation->kind, Error::kCorrespondence);
        } else {
          Require(std::holds_alternative<ValueFunctionCreation>(read.operation),Error::kCorrespondence);
        }
        // Preserve the original creation and its exception event. This relation
        // grants no permission to move it or discharge its closure captures.
        switch(read.exceptional) {
        case ExceptionalCompletion::kMayThrow: {
          Require(exit_[d.Initializer().value].has_value(),Error::kCatchState);
          const auto& exit=g_.exceptional_exits[*exit_[d.Initializer().value]];
          Require(!exit.handler&&exit.origin==read.origin&&exit.before_throw==read.before_throw,Error::kCatchState);
          break;
        }
        case ExceptionalCompletion::kImpossible:
          Require(!exit_[d.Initializer().value],Error::kCatchState);break;
        case ExceptionalCompletion::kAlwaysThrow:
          Require(false,Error::kBodyState);break;
        }
      }
      for(const auto [edge,missing]:{std::pair{d.missing,true},std::pair{d.provided,false}}) {
        const auto& e=g_.edges[edge.value];failure_.location.edge=edge;
        Walk(e.target,d.join,[&](WorkBlockId block){
          Require(!region_[block.value],Error::kParameterOrder);region_[block.value]=static_cast<std::uint32_t>(2*i+(missing?1:2));
        });
      }
      for(const auto id:{d.Initializer(),d.fallback_store})Require(region_[Op(id).block.value]==2*i+1,Error::kBodyState);
      Require(post_.Dominates({Op(d.Initializer()).block.value},{g_.edges[d.missing.value].target.value})&&
          post_.Dominates({store.block.value},{g_.edges[d.missing.value].target.value}),Error::kBodyState);
      if(capture) {
        Require(region_[Op(capture->guard).block.value]==2*i+1&&!role_[capture->guard.value],Error::kBodyState);
        role_[capture->guard.value]=static_cast<std::uint32_t>(i+1);
      }
      for(const auto id:{d.initial_store,d.test,d.comparison,d.branch,d.fallback_store}) {
        Require(!role_[id.value],Error::kCorrespondence);role_[id.value]=static_cast<std::uint32_t>(i+1);
      }
      if(d.Initializer()!=d.fallback_store) {
        Require(!role_[d.Initializer().value],Error::kCorrespondence);
        role_[d.Initializer().value]=static_cast<std::uint32_t>(i+1);
      }
    }
    // One walk of the entire initialization region. Every original event is
    // either a proved role or an unobservable private initialization; the body
    // boundary is the final normal join, not a bytecode offset or opcode pattern.
    const auto body=defaults.back().join;
    Walk({0},body,[&](WorkBlockId b){prefix_[b.value]=1;});
    for(std::uint32_t i=0;i<g_.ops.size();++i) {
      Step();const OpId id{i};const auto& op=g_.ops[i];if(op.life!=ValueLife::kLive)continue;At(id);
      if(!prefix_[op.block.value]){Require(!role_[i],Error::kBodyState);continue;}
      if(role_[i])continue;
      if(std::holds_alternative<ValueEnvironmentPush>(op.operation)) {
        Require(op.use_count==0&&(!exit_[i]||!g_.exceptional_exits[*exit_[i]].handler),Error::kPrefixObservation);continue;
      }
      if (std::holds_alternative<ValueFunctionCreation>(op.operation)) {
        Require(RetainedCreation(id, last_effectful_default), Error::kPrefixObservation);
        continue;
      }
      if(std::holds_alternative<ValueLexicalStore>(op.operation)) {
        const auto cell=c_.operations[i];Require(cell.has_value(),Error::kLocalCell);
        const auto& storage=c_.cells[cell->value];const auto* local=std::get_if<AllocatedCell>(&storage.storage);
        const auto input=FindOperand(id,OperandRole::kStoredValue);
        const auto value=Canon(g_.uses[input.value].operand);const auto* v=std::get_if<ValueId>(&value);
        const auto* entry=v?std::get_if<EntryDefinition>(&g_.values[v->value].origin):nullptr;
        const auto creation = Producer(value);
        // This write stays in the residual and must not become unconditional
        // when the default arms are projected away. Its input is independent
        // of native parameter evaluation.
        Require(!region_[op.block.value]&&local&&Before(local->allocation,id)&&
            storage.count&&c_.accesses[storage.first].operation==id&&
            op.normal==(LanguageEffect::kLexicalWrite|LanguageEffect::kEnvironmentRead)&&
            op.before_throw==LanguageEffect::kNone&&op.exceptional==ExceptionalCompletion::kImpossible&&
            ((entry&&!std::holds_alternative<UnknownEntry>(*entry)) || Literal(input) ||
             (creation && Before(*creation, id) && RetainedCreation(*creation, last_effectful_default))),
            Error::kPrefixObservation);
        continue;
      }
      Require(Pure(op),Error::kPrefixObservation);
      Require(!std::holds_alternative<ValueReturn>(op.operation)&&!std::holds_alternative<ValueThrow>(op.operation),Error::kBodyState);
    }
    // Canonical restricted-value uses are checked globally, including body and
    // phi users. Copies preserve identity but cannot hide an extra observation.
    std::vector<std::optional<std::uint32_t>> restricted;Size(restricted,g_.values.size());
    for(std::uint32_t i=0;i<defaults.size();++i){const auto& d=defaults[i];
      for(const auto v:{std::optional{d.entry},Op(d.test).result,Op(d.Initializer()).result,Op(d.comparison).result}) {
        if(!v)continue;
        Require(!restricted[v->value],Error::kAlias);restricted[v->value]=i;
      }}
    for(std::uint32_t i=0;i<g_.uses.size();++i) {
      Step();const auto& u=g_.uses[i];if(u.life!=ValueLife::kLive)continue;
      const auto* input=std::get_if<ValueId>(&u.operand);if(!input)continue;
      const auto v=canonical_[input->value].root;if(!restricted[v.value])continue;
      const auto& d=defaults[*restricted[v.value]];Context(d);failure_.use=UseId{i};
      const auto* owner=std::get_if<OpId>(&u.owner);Require(owner,Error::kPrefixObservation);At(*owner);
      if(std::holds_alternative<ValueCopy>(Op(*owner).operation)&&Pure(Op(*owner)))continue;
      bool allowed=false;
      if(v==d.entry)allowed=*owner==d.initial_store&&u.role==OperandRole::kStoredValue;
      else if(v==*Op(d.test).result)allowed=*owner==d.comparison;
      else if(v==*Op(d.comparison).result)allowed=*owner==d.branch&&u.role==OperandRole::kCondition;
      else {
        const auto* capture=std::get_if<CellParameterCapture>(&d.source);
        allowed=(capture&&*owner==capture->guard&&u.role==OperandRole::kGuardValue)||(*owner==d.fallback_store&&u.role==OperandRole::kStoredValue);
      }
      Require(allowed&&u.purpose==ReadPurpose::kOperand,Error::kPrefixObservation);
    }
    for(const auto& d:defaults) {
      Context(d);Require(prefix_[Op(d.destination.allocation).block.value]&&prefix_[Op(d.initial_store).block.value],Error::kLocalCell);
      const auto& local=c_.cells[d.local.value];
      for(std::uint32_t i=0;i<local.count;++i){Step();const auto a=c_.accesses[local.first+i];
        if(prefix_[Op(a.operation).block.value])Require(a.operation==d.initial_store||a.operation==d.test||a.operation==d.fallback_store,Error::kBodyState);
        else Require(dom_.Dominates({body.value},{Op(a.operation).block.value}),Error::kBodyState);
      }
    }
  }
 private:
  // Both a native initializer and a body-retained default start with the
  // original parameter, the same allocated cell and an exact missing edge.
  void VerifyBoundary(const CellParameterDefault& d) {
    Require(d.parameter < p_.formals.size() && p_.formals[d.parameter].entry == d.entry &&
        d.entry.value < g_.values.size(), Error::kParameterIdentity);
    const auto* entry = std::get_if<EntryDefinition>(&g_.values[d.entry.value].origin);
    const auto* formal = entry ? std::get_if<ParameterEntry>(entry) : nullptr;
    Require(formal && formal->index == d.parameter, Error::kParameterIdentity);
    Require(d.local.value < c_.cells.size(), Error::kCorrespondence);
    const auto* local = std::get_if<AllocatedCell>(&c_.cells[d.local.value].storage);
    Require(local && local->allocation == d.destination.allocation &&
        local->slot.value == d.destination.slot.value, Error::kLocalCell);
    const auto& branch = Op(d.branch);
    Require(d.join.value < g_.blocks.size() && post_.nodes[branch.block.value].parent == BlockId{d.join.value} &&
        dom_.Dominates({branch.block.value}, {d.join.value}), Error::kBodyState);
    const auto& init = Op(d.initial_store);
    const auto& test = Op(d.test);
    const auto& store = Op(d.fallback_store);
    constexpr auto store_effects = LanguageEffect::kLexicalWrite | LanguageEffect::kEnvironmentRead;
    Require(std::holds_alternative<ValueEnvironmentPush>(Op(d.destination.allocation).operation), Error::kLocalCell);
    Require(init.exceptional == ExceptionalCompletion::kImpossible && init.before_throw == LanguageEffect::kNone &&
        init.normal == store_effects && store.exceptional == ExceptionalCompletion::kImpossible &&
        store.before_throw == LanguageEffect::kNone && store.normal == store_effects, Error::kBodyState);
    Require(test.exceptional == ExceptionalCompletion::kImpossible && test.before_throw == LanguageEffect::kNone &&
        test.normal == (LanguageEffect::kLexicalRead | LanguageEffect::kEnvironmentRead), Error::kLocalCell);
    Require(std::holds_alternative<ValueLexicalStore>(init.operation) && c_.operations[d.initial_store.value] == d.local &&
        Same(Operand(d.initial_store, OperandRole::kStoredValue), d.entry) &&
        Before(d.destination.allocation, d.initial_store) && Before(d.initial_store, d.test), Error::kLocalCell);
    Require(std::holds_alternative<ValueLexicalLoad>(test.operation) && test.result &&
        c_.operations[d.test.value] == d.local, Error::kLocalCell);
    Require(std::holds_alternative<ValueLexicalStore>(store.operation) &&
        c_.operations[d.fallback_store.value] == d.local, Error::kBodyState);
    const auto& binary = Op(d.comparison);
    const auto* comparison = std::get_if<ValueBinary>(&binary.operation);
    Require(comparison && binary.result && Pure(binary) &&
        (comparison->op == BinaryOperator::kStrictEqual || comparison->op == BinaryOperator::kStrictNotEqual),
        Error::kParameterIdentity);
    const auto left = Operand(d.comparison, OperandRole::kLeft);
    const auto right = Operand(d.comparison, OperandRole::kRight);
    Require((Same(left, *test.result) && Same(right, SpecialValue::kUndefined)) ||
        (Same(right, *test.result) && Same(left, SpecialValue::kUndefined)), Error::kParameterIdentity);
    const auto* predicate = std::get_if<ValueBranch>(&branch.operation);
    Require(predicate && Pure(branch) && Same(Operand(d.branch, OperandRole::kCondition), *binary.result) &&
        Before(d.test, d.comparison) && Before(d.comparison, d.branch), Error::kParameterIdentity);
    Require(d.missing.value < g_.edges.size() && d.provided.value < g_.edges.size() && d.missing != d.provided,
        Error::kParameterIdentity);
    const bool positive = predicate->predicate == UnaryOperator::kTrueOrNonzeroNumber;
    Require(positive || predicate->predicate == UnaryOperator::kFalseOrZero, Error::kParameterIdentity);
    const bool taken = (comparison->op == BinaryOperator::kStrictEqual) == positive;
    const auto& missing = g_.edges[d.missing.value];
    const auto& provided = g_.edges[d.provided.value];
    Require(missing.source == branch.block && provided.source == branch.block &&
        missing.kind == (taken ? FlowEdgeKind::kTaken : FlowEdgeKind::kFallthrough) &&
        provided.kind == (taken ? FlowEdgeKind::kFallthrough : FlowEdgeKind::kTaken), Error::kParameterIdentity);
  }
  const ValueOp& Op(OpId id){Require(id.value<g_.ops.size(),Error::kCorrespondence);return g_.ops[id.value];}
  static bool Pure(const ValueOp& op){return op.normal==LanguageEffect::kNone&&op.before_throw==LanguageEffect::kNone&&op.exceptional==ExceptionalCompletion::kImpossible;}
  bool Before(OpId a,OpId b){const auto& x=Op(a);const auto& y=Op(b);return x.block==y.block?x.order<y.order:dom_.Dominates({x.block.value},{y.block.value});}
  bool RetainedCreation(OpId id, std::optional<WorkBlockId> last_effectful_default) {
    const auto& op = Op(id);
    const auto* creation = std::get_if<ValueFunctionCreation>(&op.operation);
    constexpr auto effects = LanguageEffect::kEnvironmentRead | LanguageEffect::kModuleRead |
        LanguageEffect::kHeapRead | LanguageEffect::kAllocation;
    // DEFINEFUNC captures the environment handle without observing cell
    // contents or running the child. Keep the original creation and its
    // effect order. Only inert defaults may move ahead of it.
    if (!creation || creation->home_object != HomeObjectInput::kCurrentFunction ||
        role_[id.value] || region_[op.block.value] || !op.result || op.use_count || op.normal != effects ||
        (last_effectful_default &&
         !dom_.Dominates({last_effectful_default->value}, {op.block.value}))) return false;
    if (op.exceptional == ExceptionalCompletion::kImpossible)
      return !exit_[id.value] && op.before_throw == LanguageEffect::kNone;
    if (op.exceptional != ExceptionalCompletion::kMayThrow || !exit_[id.value]) return false;
    const auto& exit = g_.exceptional_exits[*exit_[id.value]];
    return !exit.handler && exit.origin == op.origin && exit.before_throw == effects &&
        op.before_throw == effects;
  }
  ValueOperand Canon(const ValueOperand& v) const {const auto* id=std::get_if<ValueId>(&v);return id?canonical_[id->value].operand:v;}
  bool Same(const ValueOperand& a,const ValueOperand& b)const {
    const auto x=Canon(a),y=Canon(b);if(x.index()!=y.index())return false;
    if(const auto* v=std::get_if<ValueId>(&x))return *v==std::get<ValueId>(y);
    if(const auto* v=std::get_if<SpecialValue>(&x))return *v==std::get<SpecialValue>(y);
    if(const auto* v=std::get_if<analysis::IntegerLiteral>(&x))return v->value==std::get<analysis::IntegerLiteral>(y).value;
    return std::get<Float64Bits>(x).value==std::get<Float64Bits>(y).value;
  }
  UseId FindOperand(OpId id,OperandRole role) {
    const auto& op=Op(id);std::optional<UseId> result;
    for(std::uint32_t j=0;j<op.use_count;++j){Step();const UseId use{op.first_use.value+j};if(g_.uses[use.value].role==role){Require(!result,Error::kCorrespondence);result=use;}}
    Require(result.has_value(),Error::kCorrespondence);return *result;
  }
  ValueOperand Operand(OpId id,OperandRole role) {return Canon(g_.uses[FindOperand(id,role).value].operand);}
  std::optional<CellParameterLiteral> Literal(UseId use) {
    const auto& input=g_.uses[use.value];
    if(input.life!=ValueLife::kLive||input.purpose!=ReadPurpose::kOperand)return {};
    const auto* value=std::get_if<ValueId>(&input.operand);
    if(!value) {
      if(IsSignatureImmediate(input.operand))return CellParameterLiteral{{},use};
      return {};
    }
    const auto producer=Producer(canonical_[value->value].root);
    if(!producer)return {};
    if(const auto immediate=ImmediateCopyOperand(g_,*producer);immediate&&IsSignatureImmediate(*immediate))
      return CellParameterLiteral{producer,Op(*producer).first_use};
    const auto& op=Op(*producer);
    const auto* text=std::get_if<ValueString>(&op.operation);
    if(text&&text->kind==PoolTextKind::kString&&op.life==ValueLife::kLive&&Pure(op)&&!op.use_count&&
        op.result&&g_.values[op.result->value].domain.IsLanguage())
      return CellParameterLiteral{producer,text->string};
    return {};
  }
  std::optional<ValueOperand> FoldedOperand(ValueOperand operand) {
    path_.clear();
    std::optional<ValueOperand> result;
    for (;;) {
      Step();
      operand = Canon(operand);
      const auto* value = std::get_if<ValueId>(&operand);
      if (!value) { result = operand; break; }
      auto& cached = folded_values_[value->value];
      if (cached.generation == fold_generation_) { result = cached.value; break; }
      cached = {fold_generation_, {}};
      path_.push_back(*value);
      const auto* phi = std::get_if<PhiDefinition>(&g_.values[value->value].origin);
      if (!phi) break;
      const auto& arrival = folded_arrivals_[phi->block.value];
      if (arrival.generation != fold_generation_) break;
      if (phi_inputs_->ranges.empty()) break;
      const auto range = phi_inputs_->ranges[value->value];
      const auto inputs = std::span(phi_inputs_->inputs).subspan(range.first, range.count);
      const auto found = std::lower_bound(inputs.begin(), inputs.end(), arrival.edge,
          [&](const auto& input, EdgeId edge) { Step(); return input.edge < edge; });
      if (found == inputs.end() || found->edge != arrival.edge) break;
      operand = g_.uses[found->use.value].operand;
    }
    for (const auto value : path_) {
      Step();
      folded_values_[value.value].value = result;
    }
    return result;
  }
  std::optional<CellParameterLiteral> DefaultLiteral(const CellParameterDefault& d, UseId use) {
    if (const auto literal = Literal(use)) return literal;
    const auto operand = Canon(g_.uses[use.value].operand);
    const auto* value = std::get_if<ValueId>(&operand);
    if (!value) return {};
    const auto& origin = g_.values[value->value].origin;
    const auto* producer = std::get_if<OpResult>(&origin);
    if (!std::holds_alternative<PhiDefinition>(origin) &&
        !(producer && std::holds_alternative<ValueUnary>(Op(producer->op).operation))) return {};
    if (!phi_inputs_) {
      auto indexed = IndexPhiEquationInputs(g_, left_);
      if (const auto* error = std::get_if<ValueSimplifyError>(&indexed)) {
        Require(false, *error == ValueSimplifyError::kResourceLimit ? Error::kResourceLimit :
            *error == ValueSimplifyError::kWorkLimit ? Error::kWorkLimit : Error::kCorrespondence);
      }
      phi_inputs_ = std::get<PhiEquationInputs>(std::move(indexed));
      Step(phi_inputs_->work);
      Charge(phi_inputs_->allocated_bytes, 1);
      Size(folded_arrivals_, g_.blocks.size());
      Size(folded_values_, g_.values.size());
    }
    // Evaluate only the taken path of a closed initializer. The ordinary
    // prefix verifier still checks all arms for effects and escapes.
    Require(fold_generation_ != UINT32_MAX, Error::kWorkLimit);
    ++fold_generation_;
    auto incoming = d.missing;
    while (true) {
      Step();
      const auto target = g_.edges[incoming.value].target;
      if (target == d.join || folded_arrivals_[target.value].generation == fold_generation_) return {};
      folded_arrivals_[target.value] = {fold_generation_, incoming};
      const auto& block = g_.blocks[target.value];
      std::optional<bool> taken;
      for (std::uint32_t i = 0; i < block.op_count; ++i) {
        Step();
        const OpId id{block.first_op.value + i};
        if (id == d.fallback_store) {
          const auto result = FoldedOperand(g_.uses[use.value].operand);
          if (result && IsSignatureImmediate(*result)) return CellParameterLiteral{{}, *result};
          return {};
        }
        const auto& op = Op(id);
        if (op.life != ValueLife::kLive) continue;
        if (!Pure(op)) return {};
        if (const auto* branch = std::get_if<ValueBranch>(&op.operation)) {
          const auto input = FoldedOperand(Operand(id, OperandRole::kCondition));
          if (input) taken = LiteralPredicate(branch->predicate, *input);
          if (!taken) return {};
        } else if (const auto* unary = std::get_if<ValueUnary>(&op.operation); unary && op.result && op.use_count == 1) {
          const auto input = FoldedOperand(g_.uses[op.first_use.value].operand);
          const auto boolean = input ? LiteralPredicate(unary->op, *input) : std::nullopt;
          if (boolean) folded_values_[op.result->value] = {
              fold_generation_, ValueOperand{*boolean ? SpecialValue::kTrue : SpecialValue::kFalse}};
        }
      }
      if (block.edge_count == 1 && !taken) {
        incoming = block.first_edge;
      } else if (block.edge_count == 2 && taken) {
        const auto wanted = *taken ? FlowEdgeKind::kTaken : FlowEdgeKind::kFallthrough;
        const EdgeId second{block.first_edge.value + 1};
        incoming = g_.edges[block.first_edge.value].kind == wanted ? block.first_edge : second;
        if (g_.edges[incoming.value].kind != wanted) return {};
      } else return {};
    }
  }
  std::optional<OpId> Producer(const ValueOperand& v) const {const auto* id=std::get_if<ValueId>(&v);if(!id)return {};const auto* p=std::get_if<OpResult>(&g_.values[id->value].origin);return p?std::optional{p->op}:std::nullopt;}
  template<class Visit> void Walk(WorkBlockId start,WorkBlockId stop,Visit visit) {
    // Colors carry a generation, so disjoint regions cost their actual size.
    Require(generation_<=UINT32_MAX-2,Error::kResourceLimit);generation_+=2;stack_.clear();
    if(start==stop)return;stack_.push_back({start,0});walk_color_[start.value]=generation_;
    while(!stack_.empty()) {
      Step();auto& item=stack_.back();const auto& block=g_.blocks[item.first.value];
      Require(post_.Dominates({stop.value},{item.first.value}),Error::kBodyState);
      if(item.second==0)visit(item.first);
      if(item.second==block.edge_count){walk_color_[item.first.value]=generation_+1;stack_.pop_back();continue;}
      const auto target=g_.edges[block.first_edge.value+item.second++].target;if(target==stop)continue;
      Require(walk_color_[target.value]!=generation_,Error::kParameterOrder);
      if(walk_color_[target.value]==generation_+1)continue;
      walk_color_[target.value]=generation_;stack_.push_back({target,0});
    }
  }
  const ValueProgram& g_;const ValueEnvironments& e_;const CellPlan& c_;const ParameterPlan& p_;
  SemanticBudget initial_,left_;CellParameterDefaultFailure failure_;
  DominatorTree dom_,post_;
  struct FoldedValue { std::uint32_t generation = 0; std::optional<ValueOperand> value; };
  struct FoldedArrival { std::uint32_t generation = 0; EdgeId edge; };
  std::optional<PhiEquationInputs> phi_inputs_;
  std::vector<FoldedArrival> folded_arrivals_;
  std::vector<FoldedValue> folded_values_;
  std::uint32_t fold_generation_ = 0;
  std::vector<CanonicalValue> canonical_;std::vector<std::uint8_t> colors_,prefix_;
  std::vector<ValueId> path_;std::vector<std::optional<OpId>> guards_,compare_branch_,load_compare_;
  std::vector<std::optional<std::uint32_t>> exit_;
  std::vector<std::uint32_t> role_,region_,walk_color_,guard_counts_;
  std::vector<std::pair<WorkBlockId,std::uint32_t>> stack_;std::uint32_t generation_=0;
};
}
std::variant<CellParameterDefaultProof,CellParameterDefaultFailure> CellParameterDefaultProof::Build(
    const analysis::ValueProgram& g,const analysis::ValueEnvironments& e,const CellPlan& c,
    const ParameterPlan& p,std::uint32_t length,analysis::SemanticBudget budget,
    std::optional<RetainedCellParameterDefault>* retained) {
  if (retained) retained->reset();
  try {
    Analysis analysis(g,e,c,p,budget);
    analysis.Index();
    CellParameterDefaultProof proof;
    proof.defaults_ = analysis.Discover(length);
    try {
      analysis.ResolveSources(proof.defaults_);
      analysis.Verify(proof.defaults_, length);
    } catch (const CellParameterDefaultFailure& error) {
      if (!retained || error.kind == Error::kResourceLimit || error.kind == Error::kWorkLimit)
        return error;
      try {
        analysis.VerifyRetained(proof.defaults_.front(), length);
        *retained = RetainedCellParameterDefault(g, length, analysis.Cost());
      } catch (const CellParameterDefaultFailure& rejected) {
        if (rejected.kind == Error::kResourceLimit || rejected.kind == Error::kWorkLimit) return rejected;
      }
      return error;
    }
    proof.cost_ = analysis.Cost();
    proof.revision_ = g.revision;
    proof.cfg_revision_ = g.cfg_revision;
    if (retained) *retained = RetainedCellParameterDefault(g, length, proof.cost_);
    return proof;
  }
  catch(const CellParameterDefaultFailure& f){return f;}
  catch(const std::bad_alloc&){return CellParameterDefaultFailure{CellParameterDefaultError::kResourceLimit};}
  catch(const std::length_error&){return CellParameterDefaultFailure{CellParameterDefaultError::kResourceLimit};}
}
std::variant<CellParameterDefaultCost,CellParameterDefaultFailure> VerifyCellParameterDefaults(
    const analysis::ValueProgram& g,const analysis::ValueEnvironments& e,const CellPlan& c,
    const ParameterPlan& p,std::uint32_t length,std::span<const CellParameterDefault> defaults,analysis::SemanticBudget budget) {
  try {Analysis a(g,e,c,p,budget);a.Index();a.Verify(defaults,length);return a.Cost();}
  catch(const CellParameterDefaultFailure& f){return f;}
  catch(const std::bad_alloc&){return CellParameterDefaultFailure{CellParameterDefaultError::kResourceLimit};}
  catch(const std::length_error&){return CellParameterDefaultFailure{CellParameterDefaultError::kResourceLimit};}
}
CellParameterDefaultDiagnostic DiagnoseCellParameterDefaults(const analysis::ValueProgram& g,
    const analysis::ValueEnvironments& e,const CellPlan& c,const ParameterPlan& p,std::uint32_t length,
    abc::EntityOffset method,analysis::SemanticBudget budget) {
  CellParameterDefaultDiagnostic d;
  auto result=CellParameterDefaultProof::Build(g,e,c,p,length,budget);
  if(const auto* f=std::get_if<CellParameterDefaultFailure>(&result))d.evidence=*f;
  else {
    const auto& proof=std::get<CellParameterDefaultProof>(result);const auto cost=proof.Cost();
    budget.bytes-=cost.allocated_bytes;budget.work-=cost.work;
    const auto checked=VerifyCellParameterDefaults(g,e,c,p,length,proof.Defaults(),budget);
    if(const auto* f=std::get_if<CellParameterDefaultFailure>(&checked))d.evidence=*f;
    else {d.verified=true;d.count=static_cast<std::uint32_t>(proof.Defaults().size());const auto& item=proof.Defaults().front();
      d.evidence.parameter=item.parameter;d.evidence.local=item.destination;d.evidence.location=OperationLocation(g,item.branch,method);
      d.initial_store=OperationLocation(g,item.initial_store,method);d.test=OperationLocation(g,item.test,method);
      if(const auto* capture=std::get_if<CellParameterCapture>(&item.source)) {
        d.evidence.outer=capture->identity;d.read=OperationLocation(g,capture->read,method);d.guard=OperationLocation(g,capture->guard,method);
      } else if(std::holds_alternative<CellParameterLiteral>(item.source)) {
        d.literal=OperationLocation(g,item.Initializer(),method);
      } else d.creation=OperationLocation(g,item.Initializer(),method);
      d.fallback_store=OperationLocation(g,item.fallback_store,method);d.body=item.join;
    }
  }
  d.evidence.location.method=method;return d;
}
}
