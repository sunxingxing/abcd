// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "normalized_raw_semantics.h"
#include "abcd/analysis/completion_relation.h"
#include "abcd/analysis/close_outcome_relation.h"
#include "abcd/analysis/coroutine.h"
#include "completion_relation_inputs.h"
#include "completion_values.h"
#include <algorithm>
#include <bit>
#include <deque>
#include <set>
#include <stdexcept>
#include <tuple>

namespace abcd::analysis {
namespace {
DominatorTree BuildEntryDominance(const ExceptionFlow& flow, RawEventArena& arena) {
  auto built = BuildExceptionDominators(flow, {}, {arena.Available(), arena.RemainingWork()});
  if (const auto* error = std::get_if<DominatorError>(&built)) {
    if (*error == DominatorError::kResourceLimit) throw RawEventFailure{RawEventError::kResourceLimit};
    if (*error == DominatorError::kWorkLimit) throw RawEventFailure{RawEventError::kWorkLimit};
    throw RawEventFailure{RawEventError::kCorrespondence};
  }
  auto& tree = std::get<DominatorTree>(built);
  arena.Observe(tree.work.allocated_bytes);
  arena.Step(tree.work.steps);
  return std::move(tree);
}
}  // namespace

namespace {
using Value = detail::CompletionValue;
using Constant = detail::CompletionConstant;
constexpr auto kPhases = RawEventGraph::kPhases;
// Resource admission only: relational contexts can be dense. Admitted sparse
// states remain linear in graph/SSA/boundary input; exhaustion proves nothing.
constexpr std::size_t kStatesPerInput = 8;
constexpr std::uint64_t kWorkPerInput = 4096;
[[noreturn]] void Fail(CompletionRelationError kind,
    std::optional<ExceptionNodeId> node={}, std::optional<SsaValueId> value={}) {
  throw CompletionRelationFailure{kind,{},node,{},value};
}
std::uint32_t PhaseOffset(ExceptionPhase phase) {
  switch(phase) {
    case ExceptionPhase::kBefore:return 0;
    case ExceptionPhase::kCommit:return 1;
    case ExceptionPhase::kCatch:return 2;
  }
  Fail(CompletionRelationError::kInput);
}
struct PhiKey {
  std::uint32_t node,source;
  std::uint8_t successor;
  SsaValueId phi;
  auto operator<=>(const PhiKey&) const = default;
};
struct PhiArm {
  PhiKey key;
  SsaValueId value;
};
struct NoOutcome { auto operator<=>(const NoOutcome&) const = default; };
enum class OutcomeStage : std::uint8_t { kEntry, kRead, kCalled, kAwaiting, kAwaited, kFinished, kFailed, kUnproved };
struct CapturedCloseAwait {
  ExceptionNodeId suspend, resume, mode, branch, reject, continuation;
  ScalarSlot input;
};
struct OutcomeTrace {
  CloseOutcome outcome{CloseOutcomeKind::kUnproved,{},{},CloseOutcomeGap::kNotObserved};
  std::optional<ExceptionNodeId> sentinel;
  OutcomeStage stage = OutcomeStage::kEntry;
  auto operator<=>(const OutcomeTrace&) const = default;
};
struct CapturedReturnTrace : OutcomeTrace {
  std::optional<CompletionEdge> close_exit;
  std::optional<CompletionExit> raised;
  CompletionPayload exception;
  std::uint32_t steps = 0;
  auto operator<=>(const CapturedReturnTrace&) const = default;
};
struct TerminalTrace {
  std::uint32_t steps = 0;
  bool popped = false;
  auto operator<=>(const TerminalTrace&) const = default;
};
template<class Trace> struct RelationState {
  std::uint32_t node,entry,environment;
  [[no_unique_address]] Trace trace;
  auto operator<=>(const RelationState&) const = default;
};
enum class ObservedValue : std::uint8_t { kNone, kReturnMethod, kReturnResult, kAwaitedResult };
struct NullishPredicate {
  bool when_nullish=true, when_present=false;
  auto operator<=>(const NullishPredicate&) const = default;
};
struct OutcomeValue : Value {
  ObservedValue observed = ObservedValue::kNone;
  std::optional<NullishPredicate> test;
  bool sentinel_test=false;
  bool non_hole=false;
  OutcomeValue() = default;
  OutcomeValue(detail::CompletionValue v):detail::CompletionValue(std::move(v)) {}
  OutcomeValue(CompletionPayload p):detail::CompletionValue{std::move(p)} {}
  auto operator<=>(const OutcomeValue&) const = default;
};
Value Literal(const ScalarValue& scalar) {
  Value value;
  if (const auto* i=std::get_if<IntegerLiteral>(&scalar)) {
    value.constant=Constant::kInteger;value.integer=i->value;
  } else if (const auto* special=std::get_if<SpecialValue>(&scalar)) {
    switch(*special) {
      case SpecialValue::kUndefined:value.constant=Constant::kUndefined;break;
      case SpecialValue::kNull:value.constant=Constant::kNull;break;
      case SpecialValue::kFalse:value.constant=Constant::kFalse;break;
      case SpecialValue::kTrue:value.constant=Constant::kTrue;break;
      case SpecialValue::kNaN:case SpecialValue::kInfinity:break;
    }
  }
  return value;
}
std::optional<bool> Truth(const Value& v,UnaryOperator op) {
  if (v.constant==Constant::kUnknown || v.constant==Constant::kHole) return {};
  const bool truth=v.constant==Constant::kTrue || (v.constant==Constant::kInteger && v.integer!=0);
  switch(op) {
    case UnaryOperator::kLogicalNot:return !truth;
    case UnaryOperator::kToBoolean:return truth;
    // JEQZ/JNEZ are exact boolean/number predicates, not complements on all
    // tagged values (branch_condition.cc). No object coercion is performed.
    case UnaryOperator::kFalseOrZero:
      return v.constant==Constant::kFalse || (v.constant==Constant::kInteger && v.integer==0);
    case UnaryOperator::kTrueOrNonzeroNumber:
      return v.constant==Constant::kTrue || (v.constant==Constant::kInteger && v.integer!=0);
    default:return {};
  }
}
std::optional<bool> Equal(const Value& a,const Value& b,bool strict) {
  if(a.constant==Constant::kUnknown || b.constant==Constant::kUnknown) return {};
  if(a.constant==Constant::kHole || b.constant==Constant::kHole) return {};
  if(a.constant==b.constant)
    return a.constant==Constant::kInteger ? a.integer==b.integer : true;
  if(strict) return false;
  if((a.constant==Constant::kNull && b.constant==Constant::kUndefined) ||
     (b.constant==Constant::kNull && a.constant==Constant::kUndefined)) return true;
  // Other loose coercions remain unknown; this is an abstract transfer, not
  // a scalar-operation admission whitelist or execution of user conversions.
  return {};
}
}  // namespace

// Match raw instruction phases and physical edges to the immutable flow once.
// The base SSA value is shared by both domains. Outcome observations are
// introduced only by a query's own transfer state.
struct CompletionRelationInputs::Index {
  Index(const abc::MethodBody& body, const ExceptionFlow& flow, const ExceptionSsa& ssa,
        std::span<const RawEventNode> nodes, RawEventArena& arena_)
      : flow_(flow), ssa_(ssa), raw_to_flow_(arena_.Resource()), flow_to_raw_(arena_.Resource()),
        outgoing_(arena_.Resource()), phi_count_(arena_.Resource()), fallback_(arena_.Resource()),
        phi_index_(arena_.Resource()) {
    for (const auto size : {nodes.size(), flow.nodes.size(), ssa.Values().size(), ssa.AllInputs().size()})
      if (size > UINT32_MAX) Fail(CompletionRelationError::kResourceLimit);
    if(flow.instructions.size()!=body.instructions.size()) Fail(CompletionRelationError::kInput);
    raw_to_flow_.resize(nodes.size());flow_to_raw_.resize(flow.nodes.size());
    outgoing_.resize(nodes.size());
    phi_count_.resize(flow.nodes.size());
    fallback_.resize(ssa.Values().size());
    for(std::uint32_t n=0;n<flow.nodes.size();++n) {
      arena_.Step();const auto& node=flow.nodes[n];
      if(node.instruction.value>=flow.instructions.size() || node.successor_count>node.successors.size())
        Fail(CompletionRelationError::kInput,ExceptionNodeId{n});
      const auto r=node.instruction.value*kPhases+PhaseOffset(node.phase);
      if(r>=raw_to_flow_.size() || raw_to_flow_[r]) Fail(CompletionRelationError::kInput,ExceptionNodeId{n});
      if(flow.instructions[node.instruction.value].pc!=body.instructions[node.instruction.value].offset)
        Fail(CompletionRelationError::kInput,ExceptionNodeId{n});
      raw_to_flow_[r]=ExceptionNodeId{n};flow_to_raw_[n]=r;
    }
    for(std::uint32_t r=0;r<nodes.size();++r) {
      arena_.Step();const auto& node=nodes[r];
      if(node.phase==RawEventPhase::kCallerExit || (node.phase==RawEventPhase::kCatch && !raw_to_flow_[r])) continue;
      if(!raw_to_flow_[r]) Fail(CompletionRelationError::kInput);
      const auto id=*raw_to_flow_[r];const auto& original=flow.nodes[id.value];
      std::array<bool,kMaxNormalSuccessors> matched{};
      for(std::uint8_t j=0;j<node.count;++j) {
        arena_.Step(); const auto target=node.next[j];
        if(nodes[target].phase==RawEventPhase::kCallerExit) {
          const auto& op=flow.instructions[original.instruction.value].operation;
          if(!((original.phase==ExceptionPhase::kBefore && original.exception && !original.exception->target) ||
              (original.phase==ExceptionPhase::kCommit && std::holds_alternative<ReturnOperation>(op))))
            Fail(CompletionRelationError::kInput,id);
          outgoing_[r][j]=CompletionCallerExit{id};continue;
        }
        bool found=false;
        for(std::uint8_t e=0;e<original.successor_count;++e) {
          arena_.Step();const auto& edge=original.successors[e];
          if(edge.target.value>=flow_to_raw_.size()) Fail(CompletionRelationError::kInput,id);
          if(!matched[e] && flow_to_raw_[edge.target.value]==target) {
            matched[e]=true;outgoing_[r][j]=CompletionEdge{id,e};found=true;break;
          }
        }
        if(!found) Fail(CompletionRelationError::kInput,id);
      }
      for(std::uint8_t e=0;e<original.successor_count;++e)
        if(!matched[e]) Fail(CompletionRelationError::kInput,id);
    }
    IndexValues(arena_);
  }
  SsaValueId Read(InstructionId instruction,const ScalarSlot& slot,RawEventArena& arena_) const {
    if(instruction.value>=flow_.instructions.size()) Fail(CompletionRelationError::kInput);
    const auto before=raw_to_flow_[instruction.value*kPhases];
    if(!before) Fail(CompletionRelationError::kInput);
    const auto& effects=flow_.instructions[instruction.value].effects.normal_registers;
    const auto reads=ssa_.Reads(*before);
    if(effects.read_count>effects.reads.size()) Fail(CompletionRelationError::kInput,*before);
    for(std::size_t i=0;i<effects.read_count;++i) {
      arena_.Step();
      const bool same=slot.index()==effects.reads[i].index() &&
          (std::holds_alternative<Accumulator>(slot) || std::get<abc::RegisterId>(slot)==std::get<abc::RegisterId>(effects.reads[i]));
      if(same) {
        if(i>=reads.size() || reads[i].ordinal!=i || reads[i].value.value>=ssa_.Values().size())
          Fail(CompletionRelationError::kInput,*before);
        return reads[i].value;
      }
    }
    Fail(CompletionRelationError::kInput,*before);
  }
  void IndexValues(RawEventArena& arena_) {
    std::pmr::vector<std::optional<SsaValueId>> input(ssa_.Values().size(),{},arena_.Resource());
    for(std::uint32_t v=0;v<ssa_.Values().size();++v) {
      arena_.Step();fallback_[v].payload=SsaValueId{v};
      if(const auto* phi=std::get_if<PhiValue>(&ssa_.Values()[v].origin)) {
        if(phi->block.value>=phi_count_.size()) Fail(CompletionRelationError::kInput);
        ++phi_count_[phi->block.value];
      }
      if(const auto* source=std::get_if<InstructionValue>(&ssa_.Values()[v].origin)) {
        if(source->instruction.value>=flow_.nodes.size()) Fail(CompletionRelationError::kInput);
        const auto& n=flow_.nodes[source->instruction.value];
        if(n.phase==ExceptionPhase::kCatch) continue;
        if(n.phase!=ExceptionPhase::kCommit) Fail(CompletionRelationError::kInput);
        const auto& op=flow_.instructions[n.instruction.value].operation;
        if(std::holds_alternative<LoadHole>(op)) fallback_[v].constant=Constant::kHole;
        const auto* assignment=std::get_if<ScalarAssignment>(&op);
        if(!assignment)continue;
        const auto* scalar=std::get_if<ScalarValue>(&assignment->expression);
        const auto* unary=std::get_if<UnaryExpression>(&assignment->expression);
        const auto* operand=scalar?scalar:unary?&unary->input:nullptr;
        if(!operand)continue;
        if(const auto* reg=std::get_if<abc::RegisterId>(operand))input[v]=Read(n.instruction,*reg,arena_);
        else if(std::holds_alternative<Accumulator>(*operand))input[v]=Read(n.instruction,Accumulator{},arena_);
        else if(scalar) {fallback_[v]=Literal(*scalar);fallback_[v].payload=SsaValueId{v};}
        else if(const auto truth=Truth(Literal(*operand),unary->op))
          fallback_[v].constant=*truth?Constant::kTrue:Constant::kFalse;
      }
    }
    std::pmr::vector<std::uint8_t> color(input.size(),0,arena_.Resource());
    std::pmr::vector<std::uint32_t> stack(arena_.Resource());
    for(std::uint32_t v=0;v<input.size();++v) {
      auto next=v;
      while(color[next]==0) {
        arena_.Step();color[next]=1;stack.push_back(next);
        if(!input[next]) break;
        next=input[next]->value;
      }
      if(input[stack.empty()?v:stack.back()] && color[next]==1) Fail(CompletionRelationError::kInput);
      while(!stack.empty()) {
        arena_.Step();const auto id=stack.back();stack.pop_back();
        if(input[id]) {
          const auto& source=fallback_[input[id]->value];
          const auto& origin=std::get<InstructionValue>(ssa_.Values()[id].origin);
          const auto& node=flow_.nodes[origin.instruction.value];
          const auto& op=std::get<ScalarAssignment>(flow_.instructions[node.instruction.value].operation);
          // An entry may start after the guard operand was computed. Use the
          // same typed truth rule as replay without borrowing analysis flags.
          // Unary results retain their own SSA identity.
          if(const auto* unary=std::get_if<UnaryExpression>(&op.expression)) {
            if(const auto truth=Truth(source,unary->op))
              fallback_[id].constant=*truth?Constant::kTrue:Constant::kFalse;
          } else fallback_[id]=source;
        }
        color[id]=2;
      }
    }
    phi_index_.reserve(ssa_.AllInputs().size());
    for(const auto& arm:ssa_.AllInputs()) {
      arena_.Step();if(arm.phi.value>=ssa_.Values().size() || arm.value.value>=ssa_.Values().size())
        Fail(CompletionRelationError::kInput);
      const auto* phi=std::get_if<PhiValue>(&ssa_.Values()[arm.phi.value].origin);
      if(!phi || phi->block.value>=flow_.nodes.size()) Fail(CompletionRelationError::kPhi,{},arm.phi);
      if(const auto* e=std::get_if<SsaEdge>(&arm.edge)) {
        if(e->source.value>=flow_.nodes.size()) Fail(CompletionRelationError::kPhi,{},arm.phi);
        phi_index_.push_back({{phi->block.value,e->source.value,e->successor,arm.phi},arm.value});
      }
    }
    // Inputs are immutable after indexing. Keep the exact physical-edge keys
    // in one sorted array for both worklist orders, with no per-arm allocation.
    const auto less = [&arena_](const PhiArm& a, const PhiArm& b) {
      arena_.Step();
      return a.key < b.key;
    };
    std::sort(phi_index_.begin(), phi_index_.end(), less);
    const auto duplicate = std::adjacent_find(phi_index_.begin(), phi_index_.end(),
        [&arena_](const PhiArm& a, const PhiArm& b) {
          arena_.Step();
          return a.key == b.key;
        });
    if (duplicate != phi_index_.end()) Fail(CompletionRelationError::kPhi, {}, duplicate->key.phi);
  }
  const ExceptionFlow& flow_;
  const ExceptionSsa& ssa_;
  std::pmr::vector<std::optional<ExceptionNodeId>> raw_to_flow_;
  std::pmr::vector<std::uint32_t> flow_to_raw_;
  std::pmr::vector<std::array<std::optional<CompletionExit>, std::tuple_size_v<decltype(RawEventNode::next)>>> outgoing_;
  std::pmr::vector<std::uint32_t> phi_count_;
  std::pmr::vector<detail::CompletionValue> fallback_;
  std::pmr::vector<PhiArm> phi_index_;
};

CompletionRelationInputs::CompletionRelationInputs(const abc::MethodBody& body,
    abc::ProfileId profile, std::uint64_t frame, const ExceptionFlow& flow,
    const ExceptionSsa& ssa, CompletionReplay replay,
    std::optional<ExternalExceptionPolicy> policy,
    SemanticBudget budget)
    : body_(body), profile_(profile), frame_(frame), flow_(flow), ssa_(ssa),
      replay_(replay), policy_(policy), grant_(budget.bytes),
      arena_(budget), raw_(body, arena_), catches_(arena_.Resource()) {
  detail::BuildCorrespondingRawEvents(raw_, profile, frame, flow, replay, body);
  if (policy) catches_ = DeriveCatchPayloadDomains(flow, ssa, *policy, arena_);
  entry_dominance_ = BuildEntryDominance(flow, arena_);
  arena_.Retain(entry_dominance_.nodes.capacity() * sizeof(DominatorNode));
  arena_.Retain(sizeof(Index));
  index_ = std::make_unique<Index>(body, flow, ssa, raw_.Nodes(), arena_);
}
CompletionRelationInputs::~CompletionRelationInputs() = default;
bool CompletionRelationInputs::Matches(const abc::MethodBody& body, abc::ProfileId profile,
    std::uint64_t frame, const ExceptionFlow& flow, const ExceptionSsa& ssa,
    CompletionReplay replay, std::optional<ExternalExceptionPolicy> policy) const {
  return &body == &body_ && profile == profile_ && frame == frame_ &&
      &flow == &flow_ && &ssa == &ssa_ && replay == replay_ && (!policy || policy == policy_);
}

namespace {
template<bool Outcomes, bool Terminal = false, bool ReplayReturn = false> class Relation {
  static_assert(!Outcomes || !Terminal);
  static_assert(!ReplayReturn || Outcomes);
  using Value = std::conditional_t<Outcomes,OutcomeValue,detail::CompletionValue>;
  using Trace = std::conditional_t<Outcomes, std::conditional_t<ReplayReturn, CapturedReturnTrace, OutcomeTrace>,
      std::conditional_t<Terminal, TerminalTrace, NoOutcome>>;
  using State = RelationState<Trace>;
  using Leaving = std::conditional_t<Outcomes,CloseOutcomeLeaving,CompletionLeaving>;
  using Result = std::conditional_t<Outcomes,CloseOutcomeRelation,CompletionRelation>;
 public:
  Relation(const abc::MethodBody& body,abc::ProfileId profile,std::uint64_t frame,
      const ExceptionFlow& flow,const ExceptionSsa& ssa,
      std::span<const CompletionEntry> entries,std::span<const CompletionExit> exits,
      CompletionRelationBudget budget,CloseOutcomeQuery query={},
      const CompletionRelationInputs* shared = nullptr)
      : flow_(flow),ssa_(ssa),entries_(entries),arena_(budget.resources),raw_(body,arena_),
        values_(std::in_place,arena_,ssa.Values().size()),
        exits_(detail::CompletionLess<CompletionExit>{&arena_},arena_.Resource()),
        seen_(detail::CompletionLess<State>{&arena_},arena_.Resource()),
        queue_(arena_.Resource()),leaving_(detail::CompletionLess<Leaving>{&arena_},arena_.Resource()),
        comparisons_(detail::CompletionLess<NonThrowingComparison>{&arena_},arena_.Resource()),
        owned_payloads_(arena_.Resource()),
        events_(detail::CompletionLess<ExceptionNodeId>{&arena_},arena_.Resource()),query_(query),
        forwarded_(detail::CompletionLess<CloseForwardedRejection>{&arena_},arena_.Resource()),
        return_members_(detail::CompletionLess<ExceptionNodeId>{&arena_}, arena_.Resource()) {
    for(const auto size:{body.instructions.size(),flow.nodes.size(),ssa.Values().size(),
        ssa.AllInputs().size(),entries.size(),exits.size()})
      if(size>UINT32_MAX) Fail(CompletionRelationError::kResourceLimit);
    const auto input=std::uint64_t(body.instructions.size())*kPhases+flow.nodes.size()+
        ssa.Values().size()+ssa.AllInputs().size()+entries.size()+exits.size()+1;
    if(input>UINT32_MAX/kStatesPerInput || entries.size()>UINT32_MAX) Fail(CompletionRelationError::kResourceLimit);
    limit_=std::min(budget.states,static_cast<std::size_t>(input)*kStatesPerInput);
    work_limit_=std::min(budget.resources.work,kWorkPerInput*input*(1+std::bit_width(input)));
    arena_.LimitWork(work_limit_);
    if (shared) {
      const auto policy = Outcomes ? std::optional{query.exceptions} : std::nullopt;
      if (!shared->Matches(body, profile, frame, flow, ssa, budget.replay, policy))
        Fail(CompletionRelationError::kInput);
      nodes_ = shared->Nodes();
      index_ = &shared->Indexed();
    } else {
      detail::BuildCorrespondingRawEvents(raw_, profile, frame, flow, budget.replay, body);
      nodes_ = raw_.Nodes();
      owned_index_.emplace(body, flow, ssa, nodes_, arena_);
      index_ = &*owned_index_;
    }
    for(const auto& exit:exits) {
      arena_.Step();(void)Edge(exit);
      if(!exits_.insert(exit).second) Fail(CompletionRelationError::kExit);
    }
    for(const auto& e:entries_) {
      arena_.Step();(void)Edge(CompletionExit{e.edge});CheckPending(e.pending);
      if(e.binding && e.binding->value>=ssa_.Values().size()) Fail(CompletionRelationError::kPayload,{},e.binding);
    }
    AvailableEntries(shared ? &shared->EntryDominance() : nullptr);
    if constexpr(Outcomes) {
      if (shared) catch_payloads_ = shared->CatchPayloads();
      else {
        owned_payloads_ = DeriveCatchPayloadDomains(flow_, ssa_, query_.exceptions, arena_);
        catch_payloads_ = owned_payloads_;
      }
      if(query_.read.value>=flow_.nodes.size() || query_.call.value>=flow_.nodes.size())Fail(CompletionRelationError::kInput);
      const auto& read=flow_.nodes[query_.read.value];const auto& call=flow_.nodes[query_.call.value];
      if(read.phase!=ExceptionPhase::kBefore || call.phase!=ExceptionPhase::kBefore ||
          !std::holds_alternative<NamedRead>(flow_.instructions[read.instruction.value].operation) ||
          !std::holds_alternative<ReceiverCall>(flow_.instructions[call.instruction.value].operation))
        Fail(CompletionRelationError::kInput);
      if (query_.captured_await) {
        if (budget.replay != CompletionReplay::kCapture || !query_.await)
          Fail(CompletionRelationError::kInput, query_.await);
        captured_await_ = BindCapturedAwait(body, frame, *query_.captured_await, *query_.await);
      } else if (query_.await) {
        if (query_.await->value >= flow_.nodes.size()) Fail(CompletionRelationError::kInput, query_.await);
        const auto& await = flow_.nodes[query_.await->value];
        if (await.phase != ExceptionPhase::kBefore ||
            !std::holds_alternative<AwaitValue>(flow_.instructions[await.instruction.value].operation))
          Fail(CompletionRelationError::kInput, query_.await);
      }
      if constexpr (ReplayReturn) {
        if (budget.replay != CompletionReplay::kCapture) Fail(CompletionRelationError::kInput);
        BindCapturedReturn(body, frame);
      }
      if (const auto bypass = query_.guard_bypass) {
        (void)Edge(CompletionExit{*bypass});
        const auto& branch = flow_.nodes[bypass->source.value];
        const auto kind = branch.successors[bypass->successor].kind;
        if (branch.phase != ExceptionPhase::kCommit ||
            !std::holds_alternative<BranchOperation>(flow_.instructions[branch.instruction.value].operation) ||
            (kind != ExceptionArcKind::kTaken && kind != ExceptionArcKind::kFallthrough))
          Fail(CompletionRelationError::kInput, bypass->source);
      }
    }
  }
  CompletionRelationCost Verify(const Result& supplied) {
    const auto expected=Run(true);
    if(expected.arrivals.size()!=supplied.arrivals.size() || expected.leaving.size()!=supplied.leaving.size())
      Fail(CompletionRelationError::kCorrespondence);
    if constexpr(Outcomes) {
      if(expected.forwarded.size()!=supplied.forwarded.size())Fail(CompletionRelationError::kCorrespondence);
      for (std::size_t i = 0; i < expected.forwarded.size(); ++i) {
        arena_.Step();
        if (expected.forwarded[i] != supplied.forwarded[i]) Fail(CompletionRelationError::kCorrespondence);
      }
      if (expected.return_members.size() != supplied.return_members.size())
        Fail(CompletionRelationError::kCorrespondence);
      for (std::size_t i = 0; i < expected.return_members.size(); ++i) {
        arena_.Step();
        if (expected.return_members[i] != supplied.return_members[i]) Fail(CompletionRelationError::kCorrespondence);
      }
      if(expected.events.size()!=supplied.events.size())Fail(CompletionRelationError::kCorrespondence);
      for(std::size_t i=0;i<expected.events.size();++i) {
        arena_.Step();if(expected.events[i]!=supplied.events[i])Fail(CompletionRelationError::kCorrespondence);
      }
      if(expected.catch_payloads.size()!=supplied.catch_payloads.size())Fail(CompletionRelationError::kCorrespondence);
      for(std::size_t i=0;i<expected.catch_payloads.size();++i) {
        arena_.Step();if(expected.catch_payloads[i]!=supplied.catch_payloads[i])Fail(CompletionRelationError::kCorrespondence);
      }
      if(expected.comparisons.size()!=supplied.comparisons.size())Fail(CompletionRelationError::kCorrespondence);
      for(std::size_t i=0;i<expected.comparisons.size();++i) {
        arena_.Step();if(expected.comparisons[i]!=supplied.comparisons[i])Fail(CompletionRelationError::kCorrespondence);
      }
    }
    for(std::size_t i=0;i<expected.arrivals.size();++i) {
      arena_.Step();if(expected.arrivals[i]!=supplied.arrivals[i]) Fail(CompletionRelationError::kCorrespondence);
    }
    for(std::size_t i=0;i<expected.leaving.size();++i) {
      arena_.Step();if(expected.leaving[i]!=supplied.leaving[i]) Fail(CompletionRelationError::kCorrespondence);
    }
    return {arena_.Peak(),state_count_,arena_.Work()};
  }
  Result Run(bool reverse) {
    try { return RunImpl(reverse); }
    catch(CompletionRelationFailure failure) {
      if(!failure.entry) failure.entry=current_;
      throw failure;
    }
  }
  Result RunImpl(bool reverse) {
    // No transition changes its original entry. Keep output correlations
    // and the single cumulative state/work limits, but release explored
    // states and dynamic SSA environments before solving the next entry.
    for (std::uint32_t ordinal = 0; ordinal < entries_.size(); ++ordinal) {
      const auto e = reverse ? static_cast<std::uint32_t>(entries_.size() - 1) - ordinal : ordinal;
      arena_.Step();current_=e;
      auto root=std::uint32_t{0};const auto& entry=entries_[e];
      if(const auto* id=std::get_if<SsaValueId>(&entry.pending.payload)) {
        auto v=index_->fallback_[id->value];const auto canonical=std::get_if<SsaValueId>(&v.payload);
        const auto base=canonical?*canonical:*id;v.payload=entry.pending.payload;
        root=values_->Set(root,base,v);root=values_->Set(root,*id,v);
      }
      if(entry.binding) {
        auto value=index_->fallback_[entry.binding->value];
        const auto* canonical=std::get_if<SsaValueId>(&value.payload);
        const auto base=canonical?*canonical:*entry.binding;
        value.payload=entry.pending.payload;
        root=values_->Set(root,base,value);root=values_->Set(root,*entry.binding,value);
      }
      const auto arc=Edge(CompletionExit{entry.edge});
      State initial{arc.first,e,root};
      if constexpr (Terminal) {
        if (!IsException(CompletionExit{entry.edge})) Fail(CompletionRelationError::kEntry, entry.edge.source);
        terminal_payload_ = Exception(initial).payload;
      }
      if constexpr(Outcomes) ObserveGuardBypass(initial,CompletionExit{entry.edge});
      Arrive(initial,arc.second);
      VisitQueue(reverse);
      if (ordinal + 1 == entries_.size()) continue;
      arena_.Step(seen_.size());
      seen_.clear();
      values_->Clear();
    }
    // Results retain original SSA IDs and payloads, never trie or State IDs.
    // Release the last entry's solver scratch before materializing its rows.
    seen_.clear();
    values_.reset();
    Result result;
    Reserve(result.arrivals,entries_.size());Reserve(result.leaving,leaving_.size());
    for(std::uint32_t e=0;e<entries_.size();++e) result.arrivals.push_back({e,entries_[e].pending});
    result.leaving.assign(leaving_.begin(),leaving_.end());
    if constexpr(Outcomes) {
      Reserve(result.comparisons,comparisons_.size());
      result.comparisons.assign(comparisons_.begin(),comparisons_.end());
      Reserve(result.catch_payloads,catch_payloads_.size());
      result.catch_payloads.assign(catch_payloads_.begin(),catch_payloads_.end());
      Reserve(result.events,events_.size());
      for(const auto& [node,fact]:events_){arena_.Step();result.events.push_back(fact);}
      if constexpr (ReplayReturn) {
        Reserve(result.forwarded, forwarded_.size());
        result.forwarded.assign(forwarded_.begin(), forwarded_.end());
        Reserve(result.return_members, return_members_.size());
        result.return_members.assign(return_members_.begin(), return_members_.end());
      }
    }
    result.peak_bytes=arena_.Peak();result.states=state_count_;result.work=arena_.Work();
    return result;
  }
 private:
  ExceptionNodeId BeforePc(const abc::MethodBody& body, abc::CodeOffset pc) const {
    const auto site = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
    if (site == body.instructions.end() || site->offset != pc) Fail(CompletionRelationError::kInput);
    return *index_->raw_to_flow_[(site - body.instructions.begin()) * kPhases];
  }

  CapturedCloseAwait BindCapturedAwait(const abc::MethodBody& body, std::uint64_t frame,
      const AwaitRegion& region, ExceptionNodeId expected) requires(Outcomes) {
    const auto before = [&](abc::CodeOffset pc) { return BeforePc(body, pc); };
    const auto await = before(region.await);
    if (await != expected || !region.instructions)
      Fail(CompletionRelationError::kInput, await);
    const auto instruction = [&](ExceptionNodeId node) { return flow_.nodes[node.value].instruction.value; };
    const auto suspend = before(region.suspend), resume = before(region.resume), mode = before(region.mode);
    const auto branch = before(region.branch), reject = before(region.reject), continuation = before(region.continuation);
    const auto lifted = [&](ExceptionNodeId node) {
      return LiftCoroutineInstruction(body.instructions[instruction(node)].decoded, frame);
    };
    const auto transfer = lifted(await);
    const auto* input = std::get_if<CoroutineTransfer>(&transfer);
    const auto suspended = lifted(suspend);
    const auto* save = std::get_if<CoroutineTransfer>(&suspended);
    const auto resumed = lifted(resume), dispatched = lifted(mode);
    const auto* result = std::get_if<CoroutineRead>(&resumed);
    const auto* resume_mode = std::get_if<CoroutineRead>(&dispatched);
    if (!input || input->kind != CoroutineTransferKind::kAwait || !save ||
        save->kind != CoroutineTransferKind::kSuspend || !result || result->kind != CoroutineReadKind::kResumeValue ||
        !resume_mode || resume_mode->kind != CoroutineReadKind::kResumeMode ||
        !std::holds_alternative<BranchOperation>(flow_.instructions[instruction(branch)].operation) ||
        !ExplicitThrow(flow_.instructions[instruction(reject)].operation))
      Fail(CompletionRelationError::kInput, await);
    return {suspend, resume, mode, branch, reject, continuation, input->value};
  }

  void BindCapturedReturn(const abc::MethodBody& body, std::uint64_t frame) requires(ReplayReturn) {
    const auto& tail = *query_.captured_return;
    if (tail.preserving_exits.empty() || tail.members.empty() || tail.rejections.empty() ||
        !std::ranges::is_sorted(tail.preserving_exits) || !std::ranges::is_sorted(tail.members) ||
        !std::ranges::is_sorted(tail.rejections) || !std::ranges::is_sorted(tail.close_failures))
      Fail(CompletionRelationError::kInput);
    for (const auto& edge : tail.preserving_exits) {
      arena_.Step();
      (void)Edge(edge);
      const auto target = flow_.nodes[edge.source.value].successors[edge.successor].target;
      if (IsException(edge) || !exits_.contains(edge) ||
          !std::ranges::binary_search(tail.members, flow_.instructions[flow_.nodes[target.value].instruction.value].pc))
        Fail(CompletionRelationError::kEntry, edge.source);
    }
    for (const auto& exit : tail.rejections) {
      arena_.Step();
      (void)Edge(exit);
      if (!IsException(exit)) Fail(CompletionRelationError::kExit);
    }
    for (const auto& edge : tail.close_failures) {
      arena_.Step();
      (void)Edge(edge);
      if (!IsException(edge) || !exits_.contains(edge)) Fail(CompletionRelationError::kExit, edge.source);
    }
    return_completion_ = BeforePc(body, tail.completion);
    const auto handler = BeforePc(body, tail.rejection_handler);
    return_handler_ = index_->raw_to_flow_[flow_.nodes[handler.value].instruction.value * kPhases +
        PhaseOffset(ExceptionPhase::kCatch)];
    if (!return_handler_ || !std::ranges::binary_search(tail.members, tail.completion) ||
        !std::holds_alternative<ReturnOperation>(flow_.instructions[flow_.nodes[return_completion_.value].instruction.value].operation))
      Fail(CompletionRelationError::kInput);
    if (tail.awaited_value) {
      const auto& awaited = *tail.awaited_value;
      return_await_ = BindCapturedAwait(body, frame, awaited, BeforePc(body, awaited.await));
      for (const auto node : {return_await_->suspend, return_await_->resume, return_await_->mode,
          return_await_->branch, return_await_->reject, return_await_->continuation})
        if (!std::ranges::binary_search(tail.members, flow_.instructions[flow_.nodes[node.value].instruction.value].pc))
          Fail(CompletionRelationError::kInput, node);
    }
  }

  bool SplitsAwaitMode(const State& state) const requires(Outcomes) {
    const auto* awaited = captured_await_ && state.trace.stage == OutcomeStage::kAwaiting
        ? &*captured_await_ : nullptr;
    if constexpr (ReplayReturn) {
      if (state.trace.close_exit)
        awaited = !state.trace.raised && return_await_ ? &*return_await_ : nullptr;
    }
    if (!awaited) return false;
    const auto& phase = flow_.nodes[index_->raw_to_flow_[state.node]->value];
    return phase.phase == ExceptionPhase::kCommit &&
        phase.instruction == flow_.nodes[awaited->mode.value].instruction;
  }

  void VisitQueue(bool reverse) {
    while (!queue_.empty()) {
      arena_.Step();
      auto state = *(reverse ? queue_.back() : queue_.front());
      if (reverse) queue_.pop_back(); else queue_.pop_front();
      current_ = state.entry;
      if constexpr (Outcomes) {
        if (SplitsAwaitMode(state)) {
          // OH7 js_async_function.cpp AwaitFulfilled/AwaitRejected resume
          // the saved frame with Next/Throw. Keep mode and edge correlated.
          VisitPhase(state, reverse, CoroutineResumeMode::kNext);
          VisitPhase(state, reverse, CoroutineResumeMode::kThrow);
          continue;
        }
      }
      VisitPhase(state, reverse);
    }
  }

  void VisitPhase(State state, bool reverse, std::optional<CoroutineResumeMode> mode = {}) {
      const auto node=*index_->raw_to_flow_[state.node];
      const auto& original=flow_.nodes[node.value];
      const auto& instruction=flow_.instructions[original.instruction.value];
      const auto& op=instruction.operation;
      bool in_return = false, forwarding = false;
      if constexpr (ReplayReturn) {
        in_return = state.trace.close_exit.has_value();
        forwarding = state.trace.raised.has_value();
        if (in_return) {
          return_members_.insert(node);
          if (++state.trace.steps > flow_.nodes.size() || !nodes_[state.node].count)
            Fail(CompletionRelationError::kExit, node);
          if (!forwarding && !std::ranges::binary_search(query_.captured_return->members, instruction.pc))
            Fail(CompletionRelationError::kUnknownEffect, node);
        }
      }
      if (nodes_[state.node].unknown) {
        if constexpr (Outcomes) {
          if (forwarding || (!in_return && !IsCapturedRelay(state, node)))
            Fail(CompletionRelationError::kUnknownEffect, node);
        } else Fail(CompletionRelationError::kUnknownEffect, node);
      }
      if constexpr (Terminal) {
        // A repeated state must still prove progress. Count traversed phases
        // in the state so a cycle cannot disappear through worklist dedup.
        if (++state.trace.steps > flow_.nodes.size() || nodes_[state.node].count == 0)
          Fail(CompletionRelationError::kExit, node);
        const bool pop = IsLexicalScopeExit(instruction);
        if (original.phase == ExceptionPhase::kBefore && !pop && !ExplicitThrow(op) &&
            (instruction.effects.normal != LanguageEffect::kNone ||
             instruction.effects.before_throw != LanguageEffect::kNone ||
             instruction.effects.exceptional != ExceptionalCompletion::kImpossible))
          Fail(CompletionRelationError::kUnknownEffect, node);
        if (original.phase == ExceptionPhase::kCommit && pop) {
          if (state.trace.popped) Fail(CompletionRelationError::kUnknownEffect, node);
          state.trace.popped = true;
        }
      }
      if(original.phase==ExceptionPhase::kCommit) {
        if(const auto write=ssa_.Write(node)) {
          if(write->value>=ssa_.Values().size()) Fail(CompletionRelationError::kInput,node,*write);
          Value value{*write};
          if(const auto* scalar=std::get_if<ScalarAssignment>(&op))
            value=Expression(scalar->expression,original.instruction,state.environment,*write);
          else if(std::holds_alternative<LoadHole>(op)) value.constant=Constant::kHole;
          if constexpr(Outcomes) {
            if(query_.read==*index_->raw_to_flow_[original.instruction.value*kPhases])value.observed=ObservedValue::kReturnMethod;
            if(query_.call==*index_->raw_to_flow_[original.instruction.value*kPhases])value.observed=ObservedValue::kReturnResult;
            if (captured_await_) {
              if (state.trace.stage == OutcomeStage::kAwaiting &&
                  captured_await_->resume == index_->raw_to_flow_[original.instruction.value * kPhases])
                value.observed = ObservedValue::kAwaitedResult;
            } else if(query_.await==index_->raw_to_flow_[original.instruction.value*kPhases])value.observed=ObservedValue::kAwaitedResult;
            if (mode) {
              value.constant = Constant::kInteger;
              value.integer = static_cast<std::int32_t>(*mode);
            }
          }
          state.environment=values_->Set(state.environment,*write,value);
        }
      }
      std::optional<bool> branch;
      if(original.phase==ExceptionPhase::kCommit)
        if(const auto* b=std::get_if<BranchOperation>(&op))
          branch=Truth(Scalar(b->predicate.input,original.instruction,state.environment),b->predicate.op);
      std::optional<NonThrowingComparison> comparison;
      if constexpr(Outcomes)if(original.phase==ExceptionPhase::kBefore) {
        if(const auto* assignment=std::get_if<ScalarAssignment>(&op))
          if(const auto* binary=std::get_if<BinaryExpression>(&assignment->expression))
            comparison=Comparison(*binary,original.instruction,state.environment,state.entry,node);
        if (!in_return) {
          if (comparison) comparisons_.insert(*comparison);
          Classify(state,node,comparison);
        }
        if (forwarding && !comparison && !ExplicitThrow(op) &&
            (instruction.effects.normal != LanguageEffect::kNone ||
             instruction.effects.before_throw != LanguageEffect::kNone ||
             instruction.effects.exceptional != ExceptionalCompletion::kImpossible))
          Fail(CompletionRelationError::kUnknownEffect, node);
      }
      const auto& raw_node=nodes_[state.node];
      for(std::uint8_t i=0;i<raw_node.count;++i) {
        arena_.Step();const auto exit=*index_->outgoing_[state.node][i];
        // A3d is a standalone refinement only. Keep the immutable raw graph and
        // A2 specialization intact; this witness discharges this ONE path's edge.
        if constexpr(Outcomes)if(comparison && IsException(exit))continue;
        if(branch) {
          const auto* edge=std::get_if<CompletionEdge>(&exit);
          if(!edge) Fail(CompletionRelationError::kInput,node);
          const auto taken=flow_.nodes[edge->source.value].successors[edge->successor].kind==ExceptionArcKind::kTaken;
          if(taken!=*branch) continue;
        }
        if constexpr (ReplayReturn) {
          if (in_return) {
            FollowReturnEdge(state, i, exit, node);
            continue;
          }
        }
        if constexpr (Terminal) {
          if (std::holds_alternative<CompletionCallerExit>(exit)) {
            if (!state.trace.popped || original.phase != ExceptionPhase::kBefore ||
                !ExplicitThrow(op) || Exception(state).payload != terminal_payload_)
              Fail(CompletionRelationError::kExit, node);
            leaving_.insert({state.entry, exit,
                {PendingCompletionKind::kThrow, terminal_payload_, CompletionCaller{}}});
          } else {
            Arrive(state, i);
          }
          continue;
        }
        State next_state=state;
        if constexpr(Outcomes) {
          if (!ObserveGuardBypass(next_state,exit) && !ObserveCapturedAwait(next_state, exit, node)) {
            if(reverse)ObserveByEdge(next_state,exit);else Observe(next_state,exit);
          }
        }
        if(exits_.contains(exit)) {
          auto pending=entries_[state.entry].pending;
          if(IsException(exit)) {
            CompletionTarget target=CompletionCaller{};
            if(const auto* e=std::get_if<CompletionEdge>(&exit))
              target=flow_.nodes[e->source.value].successors[e->successor].target;
            pending={PendingCompletionKind::kThrow,Exception(state).payload,target};
          }
          else if(original.phase==ExceptionPhase::kCommit)
            if(const auto* ret=std::get_if<ReturnOperation>(&op)) {
              const auto value=Scalar(ret->value,original.instruction,state.environment);
              if(std::holds_alternative<std::monostate>(value.payload) && value.constant!=Constant::kUndefined)
                Fail(CompletionRelationError::kPayload,node);
              // An entry may carry Undefined without naming a register. On
              // that contract, equivalent materialization does not change the
              // completion. Preserve SSA provenance for other return values.
              const bool same_undefined=pending.kind==PendingCompletionKind::kReturn &&
                  std::holds_alternative<std::monostate>(pending.payload) && value.constant==Constant::kUndefined;
              pending={PendingCompletionKind::kReturn,same_undefined?CompletionPayload{}:value.payload,CompletionCaller{}};
            }
          CheckPending(pending);
          if constexpr(Outcomes) {
            auto outcome=next_state.trace.outcome;
            const auto& incoming = entries_[state.entry].pending;
            // A successful return call on an abrupt close can discard its
            // result. The original Throw still leaves, but the call ran.
            if (ReturnResultReady(next_state) &&
                incoming.kind == PendingCompletionKind::kThrow && pending == incoming)
              outcome = {CloseOutcomeKind::kUncheckedReturn,query_.await.value_or(query_.call)};
            if(next_state.trace.sentinel) {
              outcome.gap=CloseOutcomeGap::kSentinelPath;outcome.uncertain_at=next_state.trace.sentinel;
            }
            if (query_.await && (next_state.trace.stage == OutcomeStage::kCalled ||
                                 next_state.trace.stage == OutcomeStage::kAwaiting)) {
              outcome.gap = CloseOutcomeGap::kMissingAwait;
              outcome.uncertain_at = node;
            }
            leaving_.insert({state.entry,exit,pending,outcome});
            if constexpr (ReplayReturn) {
              const auto* edge = std::get_if<CompletionEdge>(&exit);
              if (edge && std::ranges::binary_search(query_.captured_return->preserving_exits, *edge)) {
                if (pending.kind != PendingCompletionKind::kReturn || pending != incoming ||
                    outcome.gap != CloseOutcomeGap::kNone ||
                    (outcome.kind != CloseOutcomeKind::kSuccessObject &&
                     outcome.kind != CloseOutcomeKind::kMissingOrNullish && !outcome.BypassesGuard()))
                  Fail(CompletionRelationError::kExit, node);
                next_state.trace.close_exit = *edge;
                Arrive(next_state, i);
              } else if (edge && std::ranges::binary_search(query_.captured_return->close_failures, *edge)) {
                if (pending.kind != PendingCompletionKind::kThrow || pending.payload != outcome.exception ||
                    outcome.gap != CloseOutcomeGap::kNone)
                  Fail(CompletionRelationError::kExit, node);
                next_state.trace.close_exit = *edge;
                next_state.trace.raised = exit;
                next_state.trace.exception = pending.payload;
                FollowReturnEdge(next_state, i, exit, node);
              }
            }
          }
          else leaving_.insert({state.entry,exit,pending});
        } else {
          if(std::holds_alternative<CompletionCallerExit>(exit)) Fail(CompletionRelationError::kExit,node);
          Arrive(next_state,i);
        }
      }
  }
  void FollowReturnEdge(State state, std::uint8_t successor, const CompletionExit& exit,
      ExceptionNodeId node) requires(ReplayReturn) {
    if (IsException(exit)) {
      const auto exception = Exception(state).payload;
      if (!state.trace.raised) {
        if (!std::ranges::binary_search(query_.captured_return->rejections, exit))
          Fail(CompletionRelationError::kExit, node);
        state.trace.raised = exit;
        state.trace.exception = exception;
      } else if (state.trace.exception != exception) {
        Fail(CompletionRelationError::kPayload, node);
      }
      const auto* edge = std::get_if<CompletionEdge>(&exit);
      if (!edge) Fail(CompletionRelationError::kExit, node);
      const auto target = flow_.nodes[edge->source.value].successors[edge->successor].target;
      if (target == return_handler_) {
        forwarded_.insert({state.entry, *state.trace.close_exit, *state.trace.raised, exit, exception});
        return;
      }
    } else if (std::holds_alternative<CompletionCallerExit>(exit)) {
      if (state.trace.raised || flow_.nodes[node.value].instruction != flow_.nodes[return_completion_.value].instruction)
        Fail(CompletionRelationError::kExit, node);
      return;
    }
    Arrive(state, successor);
  }
  static bool ExplicitThrow(const SemanticOperation& op) {
    const auto* thrown = std::get_if<ThrowOperation>(&op);
    return thrown && thrown->kind == ThrowKind::kValue;
  }
  template<class T> void Reserve(std::vector<T>& out,std::size_t size) {
    if(size>arena_.Available()/sizeof(T)) Fail(CompletionRelationError::kResourceLimit);
    arena_.Retain(size*sizeof(T));out.reserve(size);
    if(out.capacity()!=size) Fail(CompletionRelationError::kResourceLimit);
  }
  void AvailableEntries(const DominatorTree* shared) {
    const bool needed=std::any_of(entries_.begin(),entries_.end(),[](const auto& e){
      return e.binding || std::holds_alternative<SsaValueId>(e.pending.payload);
    });
    if(!needed) return;
    DominatorTree owned;
    if (!shared) {
      owned = BuildEntryDominance(flow_, arena_);
      arena_.Retain(owned.nodes.capacity() * sizeof(DominatorNode));
    }
    const auto& tree = shared ? *shared : owned;
    const auto available=[&](SsaValueId value,ExceptionNodeId source) {
      const auto& origin=ssa_.Values()[value.value].origin;
      std::optional<BlockId> definition;
      if(const auto* instruction=std::get_if<InstructionValue>(&origin)) definition=BlockId{instruction->instruction.value};
      if(const auto* phi=std::get_if<PhiValue>(&origin)) definition=phi->block;
      if(!tree.nodes[source.value].begin || (definition && !tree.Dominates(*definition,{source.value})))
        Fail(CompletionRelationError::kPayload,source,value);
    };
    for(std::uint32_t i=0;i<entries_.size();++i) {
      arena_.Step();const auto& entry=entries_[i];
      try {
        if(const auto* value=std::get_if<SsaValueId>(&entry.pending.payload)) available(*value,entry.edge.source);
        if(entry.binding) available(*entry.binding,entry.edge.source);
      } catch(CompletionRelationFailure failure) {failure.entry=i;failure.edge=entry.edge;throw failure;}
    }
  }
  void CheckPending(const PendingCompletion& p) {
    switch(p.kind) {
      case PendingCompletionKind::kNormal:case PendingCompletionKind::kBreak:case PendingCompletionKind::kContinue:
        if(!std::holds_alternative<std::monostate>(p.payload)) Fail(CompletionRelationError::kPayload);break;
      case PendingCompletionKind::kReturn:break;
      case PendingCompletionKind::kThrow:
        if(std::holds_alternative<std::monostate>(p.payload)) Fail(CompletionRelationError::kPayload);break;
    }
    if(const auto* id=std::get_if<SsaValueId>(&p.payload);id && id->value>=ssa_.Values().size())
      Fail(CompletionRelationError::kPayload,{},*id);
    if(const auto* id=std::get_if<CompletionExceptionValue>(&p.payload)) {
      if(id->before.value>=flow_.nodes.size() || !flow_.nodes[id->before.value].exception)
        Fail(CompletionRelationError::kPayload,id->before);
    }
    if(const auto* id=std::get_if<ExceptionNodeId>(&p.target);id && id->value>=flow_.nodes.size())
      Fail(CompletionRelationError::kInput,*id);
  }
  std::pair<std::uint32_t,std::uint8_t> Edge(const CompletionExit& exit) {
    const auto source=std::visit([](const auto& e){return e.source;},exit);
    if(source.value>=index_->flow_to_raw_.size()) Fail(CompletionRelationError::kInput,source);
    const auto r=index_->flow_to_raw_[source.value];
    for(std::uint8_t j=0;j<nodes_[r].count;++j) {
      arena_.Step();if(index_->outgoing_[r][j] && *index_->outgoing_[r][j]==exit) return {r,j};
    }
    Fail(CompletionRelationError::kInput,source);
  }
  SsaValueId Read(InstructionId instruction,const ScalarSlot& slot) {
    return index_->Read(instruction, slot, arena_);
  }
  Value Get(SsaValueId v,std::uint32_t root) {
    arena_.Step();if(v.value>=index_->fallback_.size()) Fail(CompletionRelationError::kPayload,{},v);
    if(auto value=values_->Get(root,v)) return *value;
    const auto fallback=index_->fallback_[v.value];
    if(const auto* base=std::get_if<SsaValueId>(&fallback.payload))
      if(auto value=values_->Get(root,*base)) return *value;
    return fallback;
  }
  Value Scalar(const ScalarValue& value,InstructionId instruction,std::uint32_t root) {
    if(const auto* r=std::get_if<abc::RegisterId>(&value)) return Get(Read(instruction,*r),root);
    if(std::holds_alternative<Accumulator>(value)) return Get(Read(instruction,Accumulator{}),root);
    return Literal(value);
  }
  static ComparisonDomain Domain(const Value& value) {
    switch(value.constant) {
      case Constant::kUnknown:
        if constexpr(Outcomes)if(value.non_hole)return ComparisonDomain::kNonHole;
        return ComparisonDomain::kUnknown;
      case Constant::kUndefined:return ComparisonDomain::kUndefined;
      case Constant::kNull:return ComparisonDomain::kNull;
      case Constant::kHole:return ComparisonDomain::kHole;
      case Constant::kFalse:return ComparisonDomain::kFalse;
      case Constant::kTrue:return ComparisonDomain::kTrue;
      case Constant::kInteger:return ComparisonDomain::kInteger;
    }
    std::terminate();
  }
  std::optional<NonThrowingComparison> Comparison(const BinaryExpression& b,InstructionId instruction,
      std::uint32_t root,std::uint32_t entry,ExceptionNodeId node) requires(Outcomes) {
    switch(b.op) {
      case BinaryOperator::kEqual:case BinaryOperator::kNotEqual:
      case BinaryOperator::kStrictEqual:case BinaryOperator::kStrictNotEqual:break;
      default:return {};
    }
    const auto left=Scalar(b.left,instruction,root),right=Scalar(b.right,instruction,root);
    const auto a=Domain(left),z=Domain(right);
    const auto nullish=[](ComparisonDomain d){return d==ComparisonDomain::kUndefined || d==ComparisonDomain::kNull;};
    const auto concrete=[](ComparisonDomain d){return d!=ComparisonDomain::kUnknown && d!=ComparisonDomain::kNonHole;};
    const bool known=concrete(a) && concrete(z);
    const bool catch_hole=(a==ComparisonDomain::kHole && z==ComparisonDomain::kNonHole) ||
        (z==ComparisonDomain::kHole && a==ComparisonDomain::kNonHole);
    if(!nullish(a) && !nullish(z) && !known && !catch_hole)return {};
    // OH7 f04900cf: interpreter-inl.cpp:1934/1954/2375/2394;
    // fast_runtime_stub-inl.h:90-153. A nullish operand returns a Boolean
    // without slow coercion. Concrete primitive constants cannot invoke user
    // conversion (js_tagged_value.cpp:493-640). Unknown operands, including
    // unqualified Catch payloads, are NOT a proven non-Hole domain.
    // Hole==Hole is raw tagged identity, NOT EqualNullOrUndefined's slow case.
    auto equal=Equal(left,right,b.op==BinaryOperator::kStrictEqual || b.op==BinaryOperator::kStrictNotEqual);
    if(known && (a==ComparisonDomain::kHole || z==ComparisonDomain::kHole))
      equal=a==ComparisonDomain::kHole && z==ComparisonDomain::kHole;
    // Pinned EqualNumber/String/Symbol/BigInt/HeapObject/NullOrUndefined
    // (js_tagged_value.cpp:493-640) never coerce against Hole; tagged identity
    // is false for a proven non-Hole payload. This is not a JS equality rule.
    if(catch_hole)equal=false;
    return NonThrowingComparison{entry,node,b.op,a,z,left.payload,right.payload,
        catch_hole?ComparisonProofKind::kCatchNonHole:
        nullish(a)||nullish(z)?ComparisonProofKind::kNullishOperand:ComparisonProofKind::kKnownOperands,equal};
  }
  Value Expression(const ScalarExpression& expression,InstructionId instruction,std::uint32_t root,SsaValueId destination) {
    if(const auto* scalar=std::get_if<ScalarValue>(&expression)) {
      auto value=Scalar(*scalar,instruction,root);
      if(!std::holds_alternative<Accumulator>(*scalar) && !std::holds_alternative<abc::RegisterId>(*scalar)) value.payload=destination;
      return value;
    }
    Value result{destination};std::optional<bool> boolean;
    if(const auto* unary=std::get_if<UnaryExpression>(&expression))
      boolean=Truth(Scalar(unary->input,instruction,root),unary->op);
    if constexpr(Outcomes) {
      if(const auto* unary=std::get_if<UnaryExpression>(&expression)) {
        const auto input=Scalar(unary->input,instruction,root);
        if(input.test)result.test=Predicate(*input.test,unary->op);
        result.sentinel_test=input.sentinel_test;
      }
    }
    if(const auto* binary=std::get_if<BinaryExpression>(&expression)) {
      switch(binary->op) {
        case BinaryOperator::kEqual:case BinaryOperator::kNotEqual:
        case BinaryOperator::kStrictEqual:case BinaryOperator::kStrictNotEqual:
          boolean=Equal(Scalar(binary->left,instruction,root),Scalar(binary->right,instruction,root),
              binary->op==BinaryOperator::kStrictEqual || binary->op==BinaryOperator::kStrictNotEqual);
          if(boolean && (binary->op==BinaryOperator::kNotEqual || binary->op==BinaryOperator::kStrictNotEqual)) boolean=!*boolean;
          break;
        default:break;
      }
    }
    if constexpr(Outcomes) {
      if(const auto* binary=std::get_if<BinaryExpression>(&expression)) {
        const auto left=Scalar(binary->left,instruction,root),right=Scalar(binary->right,instruction,root);
        const auto proof=Comparison(*binary,instruction,root,*current_,*index_->raw_to_flow_[instruction.value*kPhases]);
        if(proof && proof->equal) {
          boolean=proof->equal;
          if(binary->op==BinaryOperator::kNotEqual || binary->op==BinaryOperator::kStrictNotEqual)boolean=!*boolean;
        }
        if((binary->op==BinaryOperator::kEqual || binary->op==BinaryOperator::kNotEqual ||
            binary->op==BinaryOperator::kStrictEqual || binary->op==BinaryOperator::kStrictNotEqual) &&
            (left.constant==Constant::kHole || right.constant==Constant::kHole) && !proof)result.sentinel_test=true;
        const auto nullish=[](const Value& v){return v.constant==Constant::kUndefined || v.constant==Constant::kNull;};
        if((left.observed==ObservedValue::kReturnMethod && nullish(right)) ||
            (right.observed==ObservedValue::kReturnMethod && nullish(left))) {
          if(binary->op==BinaryOperator::kEqual)result.test=NullishPredicate{};
          if(binary->op==BinaryOperator::kNotEqual)result.test=NullishPredicate{false,true};
        }
      }
    }
    if(boolean) result.constant=*boolean?Constant::kTrue:Constant::kFalse;
    return result;
  }
  static std::optional<NullishPredicate> Predicate(NullishPredicate p,UnaryOperator op) {
    switch(op) {
      case UnaryOperator::kToBoolean:case UnaryOperator::kTrueOrNonzeroNumber:return p;
      case UnaryOperator::kLogicalNot:case UnaryOperator::kFalseOrZero:return NullishPredicate{!p.when_nullish,!p.when_present};
      default:return {};
    }
  }
  void Unproved(State& state,CloseOutcomeGap gap,ExceptionNodeId event) requires(Outcomes) {
    state.trace.stage=OutcomeStage::kUnproved;
    state.trace.outcome={CloseOutcomeKind::kUnproved,event,{},gap};
  }
  bool ObserveGuardBypass(State& state,const CompletionExit& exit) requires(Outcomes) {
    const auto* edge = std::get_if<CompletionEdge>(&exit);
    if (!edge || !query_.guard_bypass || *edge != *query_.guard_bypass) return false;
    auto& trace = state.trace;
    if (trace.stage == OutcomeStage::kUnproved) return true;
    if (trace.stage != OutcomeStage::kEntry) {
      Unproved(state,CloseOutcomeGap::kRepeatedEvent,edge->source);
      return true;
    }
    trace.stage = OutcomeStage::kFinished;
    trace.outcome = {CloseOutcomeKind::kGuardBypass,edge->source};
    return true;
  }
  bool ReturnResultReady(const State& state) const requires(Outcomes) {
    return state.trace.stage == (query_.await ? OutcomeStage::kAwaited : OutcomeStage::kCalled);
  }
  bool CheckUsesReturnResult(const State& state, InstructionId instruction,
                             const ObjectCheck& check) requires(Outcomes) {
    const auto value = Get(Read(instruction, check.value), state.environment);
    return ReturnResultReady(state) && value.observed ==
        (query_.await ? ObservedValue::kAwaitedResult : ObservedValue::kReturnResult);
  }
  bool AwaitUsesReturnCall(const State& state, ExceptionNodeId node) requires(Outcomes) {
    if (state.trace.stage != OutcomeStage::kCalled) return false;
    const auto instruction = flow_.nodes[node.value].instruction;
    const auto& op = flow_.instructions[instruction.value].operation;
    const auto input = captured_await_
        ? Get(Read(instruction, captured_await_->input), state.environment)
        : Scalar(std::get<AwaitValue>(op).input, instruction, state.environment);
    return input.observed == ObservedValue::kReturnResult;
  }
  bool IsCapturedRelay(const State& state, ExceptionNodeId node) const requires(Outcomes) {
    return captured_await_ && (node == query_.await ||
        (state.trace.stage == OutcomeStage::kAwaiting && (node == captured_await_->suspend ||
            node == captured_await_->resume || node == captured_await_->mode)));
  }

  // Follow the original normal and exceptional phases. Only the verified
  // await's actual resume result can produce its explicit rejection.
  bool ObserveCapturedAwait(State& state, const CompletionExit& exit,
      ExceptionNodeId node) requires(Outcomes) {
    if (!captured_await_) return false;
    auto& trace = state.trace;
    const auto& captured = *captured_await_;
    const auto& phase = flow_.nodes[node.value];
    const auto reject = [&] {
      trace.stage = OutcomeStage::kFailed;
      trace.outcome = {CloseOutcomeKind::kAwaitReject, node, Exception(state).payload};
    };
    if (node == query_.await) {
      if (!AwaitUsesReturnCall(state, node)) Unproved(state, CloseOutcomeGap::kUnprovedResult, node);
      else if (IsException(exit)) reject();
      else trace.stage = OutcomeStage::kAwaiting;
      return true;
    }
    if (trace.stage != OutcomeStage::kAwaiting) return false;
    if (node == captured.suspend || node == captured.reject) {
      if (IsException(exit)) {
        const auto reason = Exception(state).payload;
        if (node == captured.reject && reason != CompletionPayload{CompletionExceptionValue{node}})
          Unproved(state, CloseOutcomeGap::kUnprovedResult, node);
        else reject();
      }
      return true;
    }
    if (phase.phase != ExceptionPhase::kCommit ||
        phase.instruction != flow_.nodes[captured.branch.value].instruction) return false;
    const auto* edge = std::get_if<CompletionEdge>(&exit);
    if (!edge) Fail(CompletionRelationError::kInput, node);
    if (phase.successors[edge->successor].target == captured.continuation)
      trace.stage = OutcomeStage::kAwaited;
    return true;
  }

  // Both replays start from a raw Before edge. Only its normal Commit can
  // define the resumed value; rejection keeps the exception from this await.
  void ObserveAwait(State& state, const CompletionExit& exit, ExceptionNodeId node) requires(Outcomes) {
    const auto instruction = flow_.nodes[node.value].instruction;
    if (!AwaitUsesReturnCall(state, node)) {
      Unproved(state, CloseOutcomeGap::kUnprovedResult, node);
    } else if (IsException(exit)) {
      state.trace.stage = OutcomeStage::kFailed;
      state.trace.outcome = {CloseOutcomeKind::kAwaitReject, node, Exception(state).payload};
    } else {
      const auto* edge = std::get_if<CompletionEdge>(&exit);
      if (!edge) Fail(CompletionRelationError::kInput, node);
      const auto& target = flow_.nodes[flow_.nodes[node.value].successors[edge->successor].target.value];
      if (target.phase != ExceptionPhase::kCommit || target.instruction != instruction)
        Fail(CompletionRelationError::kInput, node);
      state.trace.stage = OutcomeStage::kAwaited;
    }
  }
  void Observe(State& state,const CompletionExit& exit) requires(Outcomes) {
    const auto node=*index_->raw_to_flow_[state.node];const auto& original=flow_.nodes[node.value];
    const auto& op=flow_.instructions[original.instruction.value].operation;
    auto& trace=state.trace;
    // Once provenance was lost, a later successful check cannot repair it.
    if(trace.stage==OutcomeStage::kUnproved)return;
    const bool exceptional=IsException(exit);
    const auto before=*index_->raw_to_flow_[original.instruction.value*kPhases];
    if (node == query_.await) { ObserveAwait(state, exit, node); return; }
    if(original.phase==ExceptionPhase::kBefore && before==query_.read) {
      if(trace.stage!=OutcomeStage::kEntry){Unproved(state,CloseOutcomeGap::kRepeatedEvent,node);return;}
      if(exceptional) {
        trace.stage=OutcomeStage::kFailed;
        trace.outcome={CloseOutcomeKind::kGetterThrow,node,Exception(state).payload};
      }
      return;
    }
    if(original.phase==ExceptionPhase::kCommit && before==query_.read) {
      if(trace.stage!=OutcomeStage::kEntry){Unproved(state,CloseOutcomeGap::kRepeatedEvent,node);return;}
      trace.stage=OutcomeStage::kRead;return;
    }
    if(original.phase==ExceptionPhase::kBefore && before==query_.call) {
      const auto& call=std::get<ReceiverCall>(op);
      const auto callee=Get(Read(original.instruction,call.callee),state.environment);
      if(trace.stage!=OutcomeStage::kRead) {
        Unproved(state,CloseOutcomeGap::kRepeatedEvent,node);return;
      }
      if(callee.observed!=ObservedValue::kReturnMethod) {
        Unproved(state,CloseOutcomeGap::kUnprovedResult,node);return;
      }
      if(exceptional) {
        trace.stage=OutcomeStage::kFailed;
        trace.outcome={CloseOutcomeKind::kCallThrow,node,Exception(state).payload};
      }
      return;
    }
    if(original.phase==ExceptionPhase::kCommit && before==query_.call) {
      if(trace.stage!=OutcomeStage::kRead){Unproved(state,CloseOutcomeGap::kRepeatedEvent,node);return;}
      trace.stage=OutcomeStage::kCalled;return;
    }
    if(const auto* check=std::get_if<ObjectCheck>(&op);
        check && original.phase==ExceptionPhase::kBefore) {
      if(CheckUsesReturnResult(state, original.instruction, *check)) {
        trace.stage=exceptional?OutcomeStage::kFailed:OutcomeStage::kFinished;
        trace.outcome={exceptional?CloseOutcomeKind::kPrimitiveResult:CloseOutcomeKind::kSuccessObject,
            node,exceptional?std::optional{Exception(state).payload}:std::nullopt};
        return;
      }
    }
    if(original.phase==ExceptionPhase::kCommit) {
      if(const auto* b=std::get_if<BranchOperation>(&op)) {
        const auto predicate=Scalar(b->predicate.input,original.instruction,state.environment);
        if(predicate.sentinel_test && !trace.sentinel)trace.sentinel=node;
        if(trace.stage!=OutcomeStage::kRead)return;
        if(predicate.test)if(const auto p=Predicate(*predicate.test,b->predicate.op)) {
          const auto* edge=std::get_if<CompletionEdge>(&exit);
          if(!edge)Fail(CompletionRelationError::kInput,node);
          const bool taken=flow_.nodes[edge->source.value].successors[edge->successor].kind==ExceptionArcKind::kTaken;
          if(taken==p->when_nullish && p->when_nullish!=p->when_present) {
            trace.stage=OutcomeStage::kFinished;
            trace.outcome={CloseOutcomeKind::kMissingOrNullish,node,{}};
          }
        }
      }
    }
    if(original.phase==ExceptionPhase::kBefore && exceptional) {
      if(const auto* thrown=std::get_if<ThrowOperation>(&op);thrown&&thrown->kind==ThrowKind::kValue)
        if(Scalar(thrown->value,original.instruction,state.environment).constant==Constant::kHole) {
          Unproved(state,CloseOutcomeGap::kSentinelPath,node);return;
        }
    }
    // Explicit THROW only transports the current payload, including a caught
    // getter/call failure. Any other exception has unproved close provenance.
    if(exceptional && !(std::get_if<ThrowOperation>(&op)&&std::get<ThrowOperation>(op).kind==ThrowKind::kValue))
      Unproved(state,CloseOutcomeGap::kOtherException,node);
  }
  // Verifier replay derives event success from the ORIGINAL edge entering a
  // Commit, rather than the builder's departure from that Commit. This uses
  // neither supplied outcomes nor the builder's event-stage transitions.
  // Scalar/Boolean transfer and pinned operation meanings remain shared.
  void ObserveByEdge(State& state,const CompletionExit& exit) requires(Outcomes) {
    auto& trace=state.trace;if(trace.stage==OutcomeStage::kUnproved)return;
    const auto source=*index_->raw_to_flow_[state.node];const auto& node=flow_.nodes[source.value];
    const auto& op=flow_.instructions[node.instruction.value].operation;
    const bool exceptional=IsException(exit);
    if (source == query_.await) { ObserveAwait(state, exit, source); return; }
    if(source==query_.read || source==query_.call) {
      const bool read=source==query_.read;
      const auto expected=read?OutcomeStage::kEntry:OutcomeStage::kRead;
      if(trace.stage!=expected) {Unproved(state,CloseOutcomeGap::kRepeatedEvent,source);return;}
      if(!read && Get(Read(node.instruction,std::get<ReceiverCall>(op).callee),state.environment).observed!=ObservedValue::kReturnMethod) {
        Unproved(state,CloseOutcomeGap::kUnprovedResult,source);return;
      }
      if(exceptional) {
        trace.stage=OutcomeStage::kFailed;
        trace.outcome={read?CloseOutcomeKind::kGetterThrow:CloseOutcomeKind::kCallThrow,source,Exception(state).payload};
      } else {
        const auto* edge=std::get_if<CompletionEdge>(&exit);
        if(!edge)Fail(CompletionRelationError::kInput,source);
        const auto& target=flow_.nodes[node.successors[edge->successor].target.value];
        if(target.phase!=ExceptionPhase::kCommit || target.instruction!=node.instruction)
          Fail(CompletionRelationError::kInput,source);
        trace.stage=read?OutcomeStage::kRead:OutcomeStage::kCalled;
      }
      return;
    }
    if(node.phase==ExceptionPhase::kBefore && std::holds_alternative<ObjectCheck>(op)) {
      const auto& check=std::get<ObjectCheck>(op);
      if(CheckUsesReturnResult(state, node.instruction, check)) {
        if(!exceptional) {
          const auto* edge=std::get_if<CompletionEdge>(&exit);
          if(!edge)Fail(CompletionRelationError::kInput,source);
          const auto& target=flow_.nodes[node.successors[edge->successor].target.value];
          if(target.phase!=ExceptionPhase::kCommit || target.instruction!=node.instruction)
            Fail(CompletionRelationError::kInput,source);
        }
        trace.stage=exceptional?OutcomeStage::kFailed:OutcomeStage::kFinished;
        trace.outcome={exceptional?CloseOutcomeKind::kPrimitiveResult:CloseOutcomeKind::kSuccessObject,
            source,exceptional?std::optional{Exception(state).payload}:std::nullopt};
        return;
      }
    }
    if(node.phase==ExceptionPhase::kCommit) {
      if(const auto* branch=std::get_if<BranchOperation>(&op)) {
        const auto value=Scalar(branch->predicate.input,node.instruction,state.environment);
        if(value.sentinel_test && !trace.sentinel)trace.sentinel=source;
        if(trace.stage==OutcomeStage::kRead && value.test) {
          const auto predicate=Predicate(*value.test,branch->predicate.op);
          const auto* edge=std::get_if<CompletionEdge>(&exit);
          if(!edge)Fail(CompletionRelationError::kInput,source);
          const auto taken=node.successors[edge->successor].kind==ExceptionArcKind::kTaken;
          if(predicate && predicate->when_nullish!=predicate->when_present && taken==predicate->when_nullish) {
            trace.stage=OutcomeStage::kFinished;
            trace.outcome={CloseOutcomeKind::kMissingOrNullish,source,{}};
          }
        }
      }
    }
    if(exceptional) {
      if(const auto* thrown=std::get_if<ThrowOperation>(&op);thrown&&thrown->kind==ThrowKind::kValue) {
        if(Scalar(thrown->value,node.instruction,state.environment).constant==Constant::kHole)
          Unproved(state,CloseOutcomeGap::kSentinelPath,source);
      } else Unproved(state,CloseOutcomeGap::kOtherException,source);
    }
  }
  void Classify(const State& state,ExceptionNodeId node,
      const std::optional<NonThrowingComparison>& comparison) requires(Outcomes) {
    const auto& instruction=flow_.instructions[flow_.nodes[node.value].instruction.value];
    const auto& op=instruction.operation;
    CloseEventFact fact{node,CloseEventKind::kOther,false};
    if(comparison)fact={node,CloseEventKind::kComparison,true};
    else if (query_.await == node) {
      fact = {node, CloseEventKind::kReturnAwait, AwaitUsesReturnCall(state, node)};
    }
    else if(const auto* check=std::get_if<ObjectCheck>(&op)) {
      fact={node,CloseEventKind::kResultCheck,CheckUsesReturnResult(state, flow_.nodes[node.value].instruction, *check)};
    } else if (IsLexicalScopeExit(instruction)) {
      fact = {node, CloseEventKind::kLexicalScopeExit, true};
    } else if(instruction.effects.exceptional==ExceptionalCompletion::kImpossible &&
        instruction.effects.normal==LanguageEffect::kNone && instruction.effects.before_throw==LanguageEffect::kNone)
      fact={node,CloseEventKind::kScalar,true};
    const auto [at,added]=events_.try_emplace(node,fact);
    if(!added) {
      if(at->second.kind!=fact.kind) {
        at->second.kind=CloseEventKind::kOther;at->second.proved=false;
      } else at->second.proved &= fact.proved;
    }
  }
  bool IsException(const CompletionExit& exit) const {
    if(const auto* e=std::get_if<CompletionEdge>(&exit))
      return flow_.nodes[e->source.value].successors[e->successor].kind==ExceptionArcKind::kException;
    return flow_.nodes[std::get<CompletionCallerExit>(exit).source.value].phase==ExceptionPhase::kBefore;
  }
  Value Exception(const State& state) {
    const auto node=*index_->raw_to_flow_[state.node];const auto instruction=flow_.nodes[node.value].instruction;
    if(const auto* thrown=std::get_if<ThrowOperation>(&flow_.instructions[instruction.value].operation);thrown&&thrown->kind==ThrowKind::kValue) {
      const auto value = Scalar(thrown->value,instruction,state.environment);
      if constexpr (Outcomes) {
        if (captured_await_ && node == captured_await_->reject &&
            value.observed == ObservedValue::kAwaitedResult) {
          Value rejected{CompletionExceptionValue{node}};
          // This explicit throw is the verified relay of the incoming
          // rejection. Other local throws still use only their operand.
          rejected.non_hole = query_.exceptions == ExternalExceptionPolicy::kNoHoleV1;
          return rejected;
        }
      }
      return value;
    }
    Value raised{CompletionExceptionValue{node}};
    if constexpr (Outcomes) {
      if (captured_await_) {
        const auto policy = query_.exceptions;
        raised.non_hole = ExceptionSourceNonHole(flow_.instructions[instruction.value], policy) ||
            (policy == ExternalExceptionPolicy::kNoHoleV1 &&
             (node == query_.await || node == captured_await_->suspend));
      }
    }
    return raised;
  }
  void Arrive(State state,std::uint8_t successor) {
    const auto from=*index_->raw_to_flow_[state.node];const auto exit=*index_->outgoing_[state.node][successor];
    const auto* edge=std::get_if<CompletionEdge>(&exit);
    if(!edge) Fail(CompletionRelationError::kEntry,from);
    const auto target=flow_.nodes[edge->source.value].successors[edge->successor].target;
    auto root=state.environment;
    if (const auto expected = index_->phi_count_[target.value]) {
      const PhiKey first{target.value, from.value, edge->successor, {0}};
      const auto begin = std::lower_bound(index_->phi_index_.begin(), index_->phi_index_.end(), first,
          [this](const PhiArm& arm, const PhiKey& key) {
            arena_.Step();
            return arm.key < key;
          });
      std::uint32_t covered = 0;
      for (auto at = begin; at != index_->phi_index_.end() && at->key.node == first.node &&
           at->key.source == first.source && at->key.successor == first.successor; ++at) {
        arena_.Step();
        ++covered;
        root = values_->Set(root, at->key.phi, Get(at->value, state.environment));
      }
      if (covered != expected) Fail(CompletionRelationError::kPhi, target);
    }
    if(flow_.nodes[target.value].phase==ExceptionPhase::kCatch) {
      if(!IsException(exit)) Fail(CompletionRelationError::kInput,target);
      const auto write=ssa_.Write(target);if(!write) Fail(CompletionRelationError::kInput,target);
      auto payload=Exception(state);
      if constexpr(Outcomes) {
        const auto fact=std::lower_bound(catch_payloads_.begin(),catch_payloads_.end(),target,
            [](const CatchPayloadFact& f,ExceptionNodeId n){return f.entry<n;});
        arena_.Step();
        // The catch-wide fact covers any arrival here. A certified raw await
        // replay also retains a fact for THIS selected exception value, even
        // when another source keeps the catch-wide domain conservative.
        const bool all_sources = fact != catch_payloads_.end() && fact->entry == target &&
            fact->domain == CatchPayloadDomain::kNonHole;
        payload.non_hole = all_sources || (captured_await_ && payload.non_hole);
      }
      root=values_->Set(root,*write,payload);
    }
    State next{index_->flow_to_raw_[target.value],state.entry,root,state.trace};
    const auto position = seen_.lower_bound(next);
    if (position != seen_.end() && *position == next) return;
    if (state_count_ >= limit_) Fail(CompletionRelationError::kResourceLimit,target);
    ++state_count_;
    const auto added = seen_.emplace_hint(position, next);
    queue_.push_back(&*added);
  }
  const ExceptionFlow& flow_;const ExceptionSsa& ssa_;
  std::span<const CompletionEntry> entries_;
  RawEventArena arena_;RawEventGraph raw_;std::optional<detail::BasicCompletionValues<Value>> values_;
  std::span<const RawEventNode> nodes_;
  std::optional<CompletionRelationInputs::Index> owned_index_;
  const CompletionRelationInputs::Index* index_ = nullptr;
  std::pmr::set<CompletionExit,detail::CompletionLess<CompletionExit>> exits_;
  std::pmr::set<State,detail::CompletionLess<State>> seen_;
  // The frontier borrows stable states from the current entry's visited set.
  std::pmr::deque<const State*> queue_;
  std::pmr::set<Leaving,detail::CompletionLess<Leaving>> leaving_;
  std::pmr::set<NonThrowingComparison,detail::CompletionLess<NonThrowingComparison>> comparisons_;
  std::pmr::vector<CatchPayloadFact> owned_payloads_;
  std::span<const CatchPayloadFact> catch_payloads_;
  std::pmr::map<ExceptionNodeId,CloseEventFact,detail::CompletionLess<ExceptionNodeId>> events_;
  CloseOutcomeQuery query_;
  std::optional<CapturedCloseAwait> captured_await_;
  std::optional<CapturedCloseAwait> return_await_;
  ExceptionNodeId return_completion_;
  std::optional<ExceptionNodeId> return_handler_;
  std::pmr::set<CloseForwardedRejection, detail::CompletionLess<CloseForwardedRejection>> forwarded_;
  std::pmr::set<ExceptionNodeId, detail::CompletionLess<ExceptionNodeId>> return_members_;
  [[no_unique_address]] std::conditional_t<Terminal, CompletionPayload, NoOutcome> terminal_payload_;
  std::size_t limit_=0, state_count_=0;
  std::uint64_t work_limit_=0;
  std::optional<std::uint32_t> current_;
};
CompletionRelationFailure RawFailure(const RawEventFailure& f) {
  switch(f.kind) {
    case RawEventError::kResourceLimit:return {CompletionRelationError::kResourceLimit};
    case RawEventError::kWorkLimit:return {CompletionRelationError::kWorkLimit};
    default:return {CompletionRelationError::kInput};
  }
}
}
std::variant<CompletionRelation,CompletionRelationFailure> AnalyzeCompletionRelation(
    const abc::MethodBody& body,abc::ProfileId profile,std::uint64_t frame,
    const ExceptionFlow& flow,const ExceptionSsa& ssa,std::span<const CompletionEntry> entries,
    std::span<const CompletionExit> exits,CompletionRelationBudget budget) {
  return AnalyzeCompletionRelation(body, profile, frame, flow, ssa, entries, exits, budget, nullptr);
}
std::variant<CompletionRelation,CompletionRelationFailure> AnalyzeCompletionRelation(
    const abc::MethodBody& body,abc::ProfileId profile,std::uint64_t frame,
    const ExceptionFlow& flow,const ExceptionSsa& ssa,std::span<const CompletionEntry> entries,
    std::span<const CompletionExit> exits,CompletionRelationBudget budget,
    const CompletionRelationInputs* shared) {
  try {return Relation<false>(body,profile,frame,flow,ssa,entries,exits,budget,{},shared).Run(false);}
  catch(const CompletionRelationFailure& f){return f;}
  catch(const RawEventFailure& f){return RawFailure(f);}
  catch(const std::bad_alloc&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
  catch(const std::length_error&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
}
std::variant<CompletionRelationCost,CompletionRelationFailure> VerifyCompletionRelation(
    const abc::MethodBody& body,abc::ProfileId profile,std::uint64_t frame,
    const ExceptionFlow& flow,const ExceptionSsa& ssa,std::span<const CompletionEntry> entries,
    std::span<const CompletionExit> exits,const CompletionRelation& relation,CompletionRelationBudget budget) {
  try {
    return Relation<false>(body,profile,frame,flow,ssa,entries,exits,budget).Verify(relation);
  } catch(const CompletionRelationFailure& f){return f;}
  catch(const RawEventFailure& f){return RawFailure(f);}
  catch(const std::bad_alloc&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
  catch(const std::length_error&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
}
std::variant<CompletionRelationCost, CompletionRelationFailure> ProveTerminalScopeExit(
    const abc::MethodBody& body, abc::ProfileId profile, std::uint64_t frame,
    const ExceptionFlow& flow, const ExceptionSsa& ssa, std::span<const CompletionEntry> entries,
    CompletionRelationBudget budget, const CompletionRelationInputs& inputs) {
  try {
    if (entries.empty()) Fail(CompletionRelationError::kEntry);
    const auto result = Relation<false, true>(body, profile, frame, flow, ssa,
        entries, {}, budget, {}, &inputs).Run(false);
    return CompletionRelationCost{result.peak_bytes, result.states, result.work};
  } catch (const CompletionRelationFailure& f) { return f; }
  catch (const RawEventFailure& f) { return RawFailure(f); }
  catch (const std::bad_alloc&) { return CompletionRelationFailure{CompletionRelationError::kResourceLimit}; }
  catch (const std::length_error&) { return CompletionRelationFailure{CompletionRelationError::kResourceLimit}; }
}
std::variant<CloseOutcomeRelation,CompletionRelationFailure> AnalyzeCloseOutcomeRelation(
    const abc::MethodBody& body,abc::ProfileId profile,std::uint64_t frame,const ExceptionFlow& flow,
    const ExceptionSsa& ssa,CloseOutcomeQuery query,std::span<const CompletionEntry> entries,
    std::span<const CompletionExit> exits,CompletionRelationBudget budget,
    const CompletionRelationInputs* inputs) {
  try {
    if (query.captured_return)
      return Relation<true, false, true>(body,profile,frame,flow,ssa,entries,exits,budget,query,inputs).Run(false);
    return Relation<true>(body,profile,frame,flow,ssa,entries,exits,budget,query,inputs).Run(false);
  }
  catch(const CompletionRelationFailure& f){return f;}
  catch(const RawEventFailure& f){return RawFailure(f);}
  catch(const std::bad_alloc&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
  catch(const std::length_error&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
}
std::variant<CompletionRelationCost,CompletionRelationFailure> VerifyCloseOutcomeRelation(
    const abc::MethodBody& body,abc::ProfileId profile,std::uint64_t frame,const ExceptionFlow& flow,
    const ExceptionSsa& ssa,CloseOutcomeQuery query,std::span<const CompletionEntry> entries,
    std::span<const CompletionExit> exits,const CloseOutcomeRelation& relation,
    CompletionRelationBudget budget, const CompletionRelationInputs* inputs) {
  try {
    if (query.captured_return)
      return Relation<true, false, true>(body,profile,frame,flow,ssa,entries,exits,budget,query,inputs).Verify(relation);
    return Relation<true>(body,profile,frame,flow,ssa,entries,exits,budget,query,inputs).Verify(relation);
  }
  catch(const CompletionRelationFailure& f){return f;}
  catch(const RawEventFailure& f){return RawFailure(f);}
  catch(const std::bad_alloc&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
  catch(const std::length_error&){return CompletionRelationFailure{CompletionRelationError::kResourceLimit};}
}
}  // namespace abcd::analysis
