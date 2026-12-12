// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "close_entries.h"

#include "close_guard_edges.h"
#include "loop_forest.h"
#include "protocol_performance.h"
#include "../analysis/idf_scratch.h"
#include "../analysis/exception_dominance.h"
#include "../analysis/completion_relation_inputs.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_phi.h"
#include "abcd/abc/control_transfer.h"
#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace abcd::source {
namespace {
using namespace analysis;
struct Quota {
  detail::IdfScratch memory;
  std::uint64_t left, initial;
  explicit Quota(SemanticBudget b) : memory(b.bytes),left(b.work),initial(b.work) {}
  void Step(std::uint64_t n=1) { if(n>left) throw CloseEntryFailure{CloseEntryError::kWorkLimit};left-=n; }
  void Require(bool ok,CloseEntryError kind=CloseEntryError::kCorrespondence,
      std::optional<ExceptionNodeId> node={}) {
    if(!ok) throw CloseEntryFailure{kind,{}, {},node};
  }
  SemanticBudget Remaining() const { return {memory.Available(),left}; }
  template<class T> void Reserve(std::vector<T>& v,std::size_t n) {
    Require(n<=UINT32_MAX && n<=memory.Available()/sizeof(T),CloseEntryError::kResourceLimit);
    memory.Retain(n*sizeof(T));v.reserve(n);memory.Retain((v.capacity()-n)*sizeof(T));
  }
};
// The storage carried by a predicate's pure value dependencies is separate
// from the canonical value identity. Register copies do not invent a new
// guard state; phi storage remains an original SSA boundary.
struct Dependency {
  std::optional<abc::RegisterId> storage;
  std::optional<ExceptionNodeId> first;
  std::optional<ExceptionNodeId> literal_write;
  std::optional<bool> boolean;
  ValueId root;
  SsaValueId copy_root;
  bool when_false=false,when_true=true,converted=false;
};
std::optional<std::pair<bool,bool>> Predicate(const Dependency& d,UnaryOperator op) {
  switch(op) {
    case UnaryOperator::kToBoolean:return {{d.when_false,d.when_true}};
    case UnaryOperator::kLogicalNot:return {{!d.when_false,!d.when_true}};
    case UnaryOperator::kFalseOrZero:
      if(d.converted)return {{!d.when_false,!d.when_true}};return {};
    case UnaryOperator::kTrueOrNonzeroNumber:
      if(d.converted)return {{d.when_false,d.when_true}};return {};
    default:return {};
  }
}
struct Guard {
  ExceptionNodeId predicate;
  // The `closed = true` store; absent when the optimizer deleted it as dead.
  std::optional<ExceptionNodeId> write;
  ExceptionNodeId first,bypass;
  // Empty when SSA proves that this occurrence always takes the close arm.
  std::optional<abc::RegisterId> storage;
};
struct Continuation {
  PendingCompletion pending;
  ExceptionNodeId origin;
  std::optional<CompletionEdge> transfer;
  std::optional<ExceptionNodeId> close;
  std::optional<SsaValueId> return_carrier;
  bool retained_continuation = false;
};
struct ContinuationArrival {
  CompletionEdge edge;
  std::uint32_t order = 0;
};
struct CallFact {
  std::uint32_t count=0,arguments=0;
  std::optional<ValueId> receiver;
  OpId operation{};
};
struct AwaitConsumer { ValueId input; OpId operation; };
struct AliasRange {std::uint32_t first=0,count=0;};
struct ExitWitness {std::uint32_t position;std::int64_t count;};
struct ExitWitnessRange {std::size_t first,count;};
struct ProtectedIteration {
  IteratorProtocolId protocol;
  InstructionId begin, end;
  auto operator<=>(const ProtectedIteration&) const = default;
};
bool Same(const CompletionEntry& a, const CompletionEntry& b) {
  return a.edge == b.edge && a.pending == b.pending && a.binding == b.binding;
}
class Derivation {
 public:
  Derivation(const abc::MethodBody& body,abc::ProfileId profile,const ValueProgram& graph,
      const PhasedControlInput& input,const ExceptionPlan& regions,const IteratorKeys& keys,
      const IteratorProtocolScan& scan,SemanticBudget budget,bool verify,CompletionReplay replay)
      : body_(body),profile_(profile),g_(graph),in_(input),regions_(regions),keys_(keys),scan_(scan),q_(budget),
        before_(&q_.memory),commit_(&q_.memory),catch_(&q_.memory),copy_(&q_.memory),deps_(&q_.memory),
        ready_(&q_.memory),normal_(&q_.memory),original_(&q_.memory),guards_(&q_.memory),
        protocol_loop_(&q_.memory),protocol_advance_(&q_.memory),advance_await_(&q_.memory),awaits_(&q_.memory),pred_offsets_(&q_.memory),preds_(&q_.memory),
        stamps_(&q_.memory),loop_begin_(&q_.memory),loop_end_(&q_.memory),header_loop_(&q_.memory),
        exhausted_(&q_.memory),success_(&q_.memory),value_read_(&q_.memory),value_ambiguous_(&q_.memory),calls_(&q_.memory),state_checked_(&q_.memory),
        value_stamps_(&q_.memory),guard_owner_(&q_.memory),region_offsets_(&q_.memory),region_index_(&q_.memory),
        close_guards_(&q_.memory),protected_iterations_(&q_.memory),branch_aliases_(&q_.memory),alias_slots_(&q_.memory),boundaries_(&q_.memory),
        continuation_arrivals_(&q_.memory),exit_witnesses_(&q_.memory),exit_witness_ranges_(&q_.memory),
        writes_(&q_.memory),read_offsets_(&q_.memory),phi_offsets_(&q_.memory),phi_values_(&q_.memory),
        mixed_advances_(&q_.memory),verify_(verify),replay_(replay) {
    // Dense loop/entry contexts are a resource refusal, not quadratic admitted
    // work. This grant includes delegated analyses and all sparse graph walks.
    constexpr std::uint64_t kWorkPerInput=4096;
    const auto count=std::uint64_t(in_.flow.nodes.size())+g_.uses.size()+g_.values.size()+scan.regions.size()+in_.frame.registers+1;
    q_.Require(count<=UINT32_MAX,CloseEntryError::kResourceLimit);
    q_.left=q_.initial=std::min(q_.left,kWorkPerInput*count*(1+std::bit_width(count)));
    const auto checked=VerifyIteratorCandidates(g_,in_,regions_,keys,scan_,q_.Remaining());
    if(const auto* e=std::get_if<IteratorScanFailure>(&checked))
      q_.Require(false,e->kind==IteratorScanError::kResourceLimit?CloseEntryError::kResourceLimit:
          e->kind==IteratorScanError::kWorkLimit?CloseEntryError::kWorkLimit:CloseEntryError::kInput);
    q_.Step(std::get<std::uint64_t>(checked));
    // Candidate verification's grant is exclusive. Its temporary peak is
    // conservatively observed; it is gone before allocating these indexes.
    q_.memory.Observe(q_.memory.Available());
    q_.Require(g_.values.size()==in_.ssa.Values().size() &&
        g_.ops.size()==in_.flow.instructions.size(),CloseEntryError::kInput);
    auto identity=AnalyzeValueIdentities(g_,q_.Remaining());
    if(const auto* e=std::get_if<ValueSimplifyError>(&identity))
      q_.Require(false,*e==ValueSimplifyError::kResourceLimit?CloseEntryError::kResourceLimit:
          *e==ValueSimplifyError::kWorkLimit?CloseEntryError::kWorkLimit:CloseEntryError::kInput);
    identities_=std::get<ValueIdentities>(std::move(identity));
    q_.memory.Observe(identities_.allocated_bytes);q_.memory.Retain(identities_.allocated_bytes);q_.Step(identities_.work);
    Index();Dominance();Loops();Dependencies();BranchAliases();
    if(!verify_)Guards();else guards_.resize(in_.flow.nodes.size());
  }
  CloseEntries Run(bool reverse = false, const CloseEntries* known_relations = nullptr) {
    if (std::ranges::any_of(scan_.candidates, [&](const auto& candidate) {
          q_.Step(); return UsesAsyncIterator(candidate.id);
        })) IndexAwaitConsumers();
    ProtocolLoops();StateIndex();
    CloseEntries out;q_.Reserve(out.closes,scan_.regions.size());
    q_.Reserve(out.iterations,scan_.candidates.size());
    for(const auto& protocol:scan_.candidates) {
      q_.Step();q_.Require(protocol.id.value==out.iterations.size());
      out.iterations.push_back(Iteration(protocol.id));
    }
    for(std::size_t at=0;at<scan_.regions.size();++at) {
      const auto& region=scan_.regions[reverse?scan_.regions.size()-1-at:at];
      q_.Step();if(region.role!=IteratorRegionRole::kReturnProtection)continue;
      current_protocol_=region.protocol;current_read_=region.read.operation;
      const DerivedClose* known = nullptr;
      if (known_relations) {
        q_.Require(out.closes.size() < known_relations->closes.size(), CloseEntryError::kCorrespondence);
        known = &known_relations->closes[known_relations->closes.size() - 1 - out.closes.size()];
      }
      out.closes.push_back(Close(region, out.iterations[region.protocol.value], known));
    }
    if (replay_ == CompletionReplay::kAllProtocols) ProveClosedEntries(out);
    VerifyUnclosedIterations(out);
    VerifyArkClosedState();
    if(reverse)std::reverse(out.closes.begin(),out.closes.end());
    q_.Reserve(out.mixed_advances,mixed_advances_.size());q_.Step(mixed_advances_.size());
    out.mixed_advances.assign(mixed_advances_.begin(),mixed_advances_.end());
    out.peak_bytes=q_.memory.Peak();out.work=q_.initial-q_.left;return out;
  }
  std::optional<IteratorProtocolId> current_protocol_;
  std::optional<OpId> current_read_;
  std::optional<CloseEntryFailure> MixedAdvanceFailure() const {
    if(mixed_advances_.empty())return {};
    return NativeAdvanceFailure(mixed_advances_.front());
  }
 private:
  const ExceptionNode& Node(ExceptionNodeId n) const {
    q_.Require(n.value<in_.flow.nodes.size(),CloseEntryError::kInput,n);return in_.flow.nodes[n.value];
  }
  const SemanticInstruction& Instruction(ExceptionNodeId n) const {return in_.flow.instructions[Node(n).instruction.value];}
  bool Dominates(ExceptionNodeId a,ExceptionNodeId b) const {return dom_.Dominates({a.value},{b.value});}
  bool EdgeDominates(ExceptionNodeId source,std::uint8_t successor,ExceptionNodeId site) const {
    const auto target=Node(source).successors[successor].target;
    return edge_dom_.Dominates(dom_,{{source.value},successor},{target.value},{site.value});
  }
  std::optional<SsaValueId> Write(ExceptionNodeId n) const {return writes_[n.value];}
  std::span<const SsaRead> Reads(ExceptionNodeId n) const {
    return in_.ssa.AllReads().subspan(read_offsets_[n.value],read_offsets_[n.value+1]-read_offsets_[n.value]);
  }
  std::span<const SsaValueId> PhiInputs(SsaValueId value) const {
    return std::span<const SsaValueId>{phi_values_}.subspan(phi_offsets_[value.value],phi_offsets_[value.value+1]-phi_offsets_[value.value]);
  }
  std::optional<SsaValueId> Read(ExceptionNodeId n,const ScalarValue& scalar) {
    // SSA indexes only reached phases. Layout-only branches in inactive
    // handlers contribute neither a value nor a missing-read diagnostic.
    if(!dom_.nodes[n.value].begin)return {};
    std::optional<ScalarSlot> slot;
    if(std::holds_alternative<Accumulator>(scalar))slot=Accumulator{};
    else if(const auto* reg=std::get_if<abc::RegisterId>(&scalar))slot=*reg;
    if(!slot)return {};
    for(const auto& r:Reads(n)) {
      q_.Step();const auto& s=in_.ssa.Values()[r.value.value].slot;
      if(s.index()==slot->index() && (s.index()==0 || std::get<abc::RegisterId>(s)==std::get<abc::RegisterId>(*slot)))return r.value;
    }
    q_.Require(false,CloseEntryError::kPayload,n);return {};
  }
  SsaValueId Canonical(SsaValueId value) const {
    q_.Require(value.value<identities_.canonical.size(),CloseEntryError::kPayload);
    return {identities_.canonical[value.value].value};
  }
  void Index() {
    const auto& f=in_.flow;
    before_.resize(f.instructions.size());commit_.resize(f.instructions.size());catch_.resize(f.instructions.size());
    pred_offsets_.resize(f.nodes.size()+1);
    for(std::uint32_t n=0;n<f.nodes.size();++n) {
      q_.Step();const auto& v=f.nodes[n];q_.Require(v.instruction.value<f.instructions.size());
      auto& slot=v.phase==ExceptionPhase::kBefore?before_[v.instruction.value]:
        v.phase==ExceptionPhase::kCommit?commit_[v.instruction.value]:catch_[v.instruction.value];
      q_.Require(!slot);slot=ExceptionNodeId{n};
      for(std::uint8_t e=0;e<v.successor_count;++e) {q_.Step();q_.Require(v.successors[e].target.value<f.nodes.size());++pred_offsets_[v.successors[e].target.value+1];}
    }
    for(std::size_t n=1;n<pred_offsets_.size();++n){q_.Step();pred_offsets_[n]+=pred_offsets_[n-1];}
    preds_.resize(pred_offsets_.back());
    stamps_.resize(f.nodes.size());header_loop_.resize(f.nodes.size());boundaries_.resize(f.nodes.size());q_.Step(f.nodes.size()*3);
    // Raw SSA queries otherwise perform a binary search. Index them once so
    // sparse verification/region walks cannot hide another log factor.
    writes_.resize(f.nodes.size());read_offsets_.resize(f.nodes.size()+1);
    phi_offsets_.resize(in_.ssa.Values().size()+1);q_.Step(f.nodes.size()*2+in_.ssa.Values().size());
    for(std::uint32_t v=0;v<in_.ssa.Values().size();++v) {
      q_.Step();if(const auto* origin=std::get_if<InstructionValue>(&in_.ssa.Values()[v].origin)) {
        q_.Require(origin->instruction.value<f.nodes.size() && !writes_[origin->instruction.value]);
        writes_[origin->instruction.value]=SsaValueId{v};
      }
    }
    for(const auto& r:in_.ssa.AllReads()){q_.Step();q_.Require(r.instruction.value<f.nodes.size());++read_offsets_[r.instruction.value+1];}
    for(std::size_t n=1;n<read_offsets_.size();++n){q_.Step();read_offsets_[n]+=read_offsets_[n-1];}
    for(const auto& arm:in_.ssa.AllInputs()){q_.Step();q_.Require(arm.phi.value<in_.ssa.Values().size());++phi_offsets_[arm.phi.value+1];}
    for(std::size_t v=1;v<phi_offsets_.size();++v){q_.Step();phi_offsets_[v]+=phi_offsets_[v-1];}
    phi_values_.resize(phi_offsets_.back());std::pmr::vector<std::uint32_t> phi_cursor(phi_offsets_,&q_.memory);
    for(const auto& arm:in_.ssa.AllInputs()){q_.Step();phi_values_[phi_cursor[arm.phi.value]++]=arm.value;}
    std::pmr::vector<std::uint32_t> cursor(pred_offsets_,&q_.memory);
    for(std::uint32_t n=0;n<f.nodes.size();++n)for(std::uint8_t e=0;e<f.nodes[n].successor_count;++e) {
      q_.Step();preds_[cursor[f.nodes[n].successors[e].target.value]++]={{n},e};
    }
  }
  void Dominance() {
    auto result = detail::BuildExceptionDominatorsWithIncoming(in_.flow, pred_offsets_, preds_,
        {q_.Remaining().bytes, q_.left});
    if(const auto* e=std::get_if<DominatorError>(&result))
      q_.Require(false,*e==DominatorError::kResourceLimit?CloseEntryError::kResourceLimit:
          *e==DominatorError::kWorkLimit?CloseEntryError::kWorkLimit:CloseEntryError::kInput);
    dom_=std::get<DominatorTree>(std::move(result));
    q_.memory.Observe(dom_.work.allocated_bytes);q_.memory.Retain(dom_.work.allocated_bytes);
    q_.Step(dom_.work.steps+dom_.work.edge_visits+dom_.work.eval_steps);
    auto indexed=BuildExceptionEdgeDominance(in_.flow,dom_,{},{q_.Remaining().bytes,q_.left});
    if(const auto* e=std::get_if<DominatorError>(&indexed))
      q_.Require(false,*e==DominatorError::kResourceLimit?CloseEntryError::kResourceLimit:
          *e==DominatorError::kWorkLimit?CloseEntryError::kWorkLimit:CloseEntryError::kInput);
    edge_dom_=std::get<EdgeDominance>(std::move(indexed));
    q_.memory.Observe(edge_dom_.allocated_bytes);
    q_.memory.Retain(edge_dom_.entry_edges.capacity()*sizeof(edge_dom_.entry_edges[0]));
    q_.Step(edge_dom_.work);
  }
  void Loops() {
    // Normal control and exception entry are distinct. Catch roots have their
    // own acc definition; adding a normal edge into the same PC never creates
    // a Catch. Dead Commit nodes are not fake loop entries.
    std::pmr::vector<ExceptionNodeId> roots(&q_.memory),queue(&q_.memory);
    std::pmr::vector<bool> live(in_.flow.nodes.size(),false,&q_.memory);
    roots.push_back({0});
    for(std::uint32_t n=0;n<in_.flow.nodes.size();++n) {
      q_.Step();if(in_.flow.nodes[n].phase==ExceptionPhase::kCatch && dom_.nodes[n].begin)roots.push_back({n});
    }
    for(auto root:roots){if(!live[root.value]){live[root.value]=true;queue.push_back(root);}}
    for(std::size_t i=0;i<queue.size();++i) {
      q_.Step();const auto& n=Node(queue[i]);
      for(std::uint8_t e=0;e<n.successor_count;++e) {
        q_.Step();const auto& a=n.successors[e];if(a.kind==ExceptionArcKind::kException)continue;
        if(!live[a.target.value]){live[a.target.value]=true;queue.push_back(a.target);}
      }
    }
    // Loop containment only: a user Catch inside a loop body rejoins it. As
    // an independent root it would enter the loop away from its header, so
    // the forest also follows exception arcs into live Catch nodes, and a
    // Catch is a forest entry only when no live node raises into it. Close
    // handlers that only exit never reach a latch and stay outside loops.
    std::pmr::vector<bool> raised(in_.flow.nodes.size(),false,&q_.memory);
    for(std::uint32_t n=0;n<live.size();++n) {
      q_.Step();if(!live[n])continue;const auto& node=Node({n});
      for(std::uint8_t e=0;e<node.successor_count;++e) {
        q_.Step();const auto& a=node.successors[e];
        if(a.kind==ExceptionArcKind::kException && live[a.target.value] && Node(a.target).phase==ExceptionPhase::kCatch)raised[a.target.value]=true;
      }
    }
    normal_.resize(in_.flow.nodes.size());
    for(std::uint32_t n=0;n<live.size();++n) {q_.Step();if(live[n]){normal_[n]=ControlNodeId{static_cast<std::uint32_t>(original_.size())};original_.push_back({n});}}
    std::pmr::vector<ControlVertex> nodes(&q_.memory);std::pmr::vector<ControlLink> arcs(&q_.memory);
    std::pmr::vector<ControlNodeId> entries(&q_.memory);
    for(auto root:roots)if(root.value==0 || !raised[root.value])entries.push_back(*normal_[root.value]);
    for(std::uint32_t n=0;n<original_.size();++n) {
      q_.Step();const auto& raw=Node(original_[n]);ControlVertex v{{static_cast<std::uint32_t>(arcs.size())},0};
      for(std::uint8_t e=0;e<raw.successor_count;++e) {
        q_.Step();const auto& a=raw.successors[e];
        if(a.kind==ExceptionArcKind::kException && !(normal_[a.target.value] && Node(a.target).phase==ExceptionPhase::kCatch))continue;
        q_.Require(normal_[a.target.value].has_value());
        arcs.push_back({{n},*normal_[a.target.value],a.kind==ExceptionArcKind::kTaken?FlowEdgeKind::kTaken:FlowEdgeKind::kFallthrough,v.arc_count++});
      }
      if(!v.arc_count)v.termination=ControlTermination::kAbrupt;nodes.push_back(v);
    }
    auto built=BuildLoopForest(ControlGraphView{ControlProjection{g_.revision,g_.cfg_revision,nodes,arcs}},entries,q_.Remaining());
    if(const auto* e=std::get_if<LoopError>(&built))q_.Require(false,*e==LoopError::kResourceLimit?CloseEntryError::kResourceLimit:
        *e==LoopError::kWorkLimit?CloseEntryError::kWorkLimit:CloseEntryError::kLoop);
    loops_=std::get<LoopForest>(std::move(built));q_.memory.Observe(loops_.allocated_bytes);q_.memory.Retain(loops_.allocated_bytes);q_.Step(loops_.work);
    // Parent-linked intervals answer containment/outer-continue queries in
    // constant time, including deeply nested loops; no per-entry parent walk.
    const auto count=loops_.loops.size();loop_begin_.resize(count);loop_end_.resize(count);
    std::pmr::vector<std::uint32_t> child_offsets(count+2,0,&q_.memory);
    for(std::uint32_t l=0;l<count;++l) {
      q_.Step();const auto parent=loops_.loops[l].parent;
      ++child_offsets[(parent?parent->value:count)+1];
      header_loop_[original_[loops_.loops[l].header.value].value]=LoopId{l};
    }
    for(std::size_t l=1;l<child_offsets.size();++l){q_.Step();child_offsets[l]+=child_offsets[l-1];}
    std::pmr::vector<LoopId> children(count,{},&q_.memory);
    std::pmr::vector<std::uint32_t> position(child_offsets,&q_.memory);
    for(std::uint32_t l=0;l<count;++l){q_.Step();const auto p=loops_.loops[l].parent;children[position[p?p->value:count]++]={l};}
    struct Visit{LoopId loop;bool leave;};std::pmr::vector<Visit> stack(&q_.memory);
    for(auto l=child_offsets[count];l<child_offsets[count+1];++l)stack.push_back({children[l],false});
    std::uint32_t stamp=0;
    while(!stack.empty()) {
      q_.Step();const auto v=stack.back();stack.pop_back();
      if(v.leave){loop_end_[v.loop.value]=stamp;continue;}
      loop_begin_[v.loop.value]=stamp++;stack.push_back({v.loop,true});
      for(auto i=child_offsets[v.loop.value];i<child_offsets[v.loop.value+1];++i)stack.push_back({children[i],false});
    }
  }
  void Dependencies() {
    const auto count=in_.ssa.Values().size();deps_.resize(count);ready_.resize(count);copy_.resize(count);
    struct Visit{SsaValueId id;bool leave;};std::pmr::vector<Visit> stack(&q_.memory);
    for(std::uint32_t v=0;v<count;++v) {
      stack.push_back({{v},false});
      while(!stack.empty()) {
        q_.Step();const auto visit=stack.back();stack.pop_back();const auto id=visit.id.value;
        if(ready_[id]==2)continue;
        const auto& value=in_.ssa.Values()[id];
        const auto* def=std::get_if<InstructionValue>(&value.origin);
        const ValueOp* op=nullptr;
        if(def && Node({def->instruction.value}).phase==ExceptionPhase::kCommit)
          op=&g_.ops[Node({def->instruction.value}).instruction.value];
        if(!visit.leave) {
          if(ready_[id]==1) {q_.Require(false,CloseEntryError::kInput);}
          ready_[id]=1;stack.push_back({visit.id,true});
          if(op && (std::holds_alternative<ValueCopy>(op->operation)||std::holds_alternative<ValueUnary>(op->operation))) {
            q_.Require(op->use_count==1);const auto& use=g_.uses[op->first_use.value];
            if(const auto* source=std::get_if<ValueId>(&use.operand)) {
              copy_[id]=SsaValueId{source->value};stack.push_back({*copy_[id],false});
            }
          }
          continue;
        }
        Dependency d;d.root=ValueId{id};
        if(copy_[id])d=deps_[copy_[id]->value];
        const bool pure_copy=op && std::holds_alternative<ValueCopy>(op->operation) && CanErasePureOp(*op);
        if(!copy_[id] || !pure_copy) {
          d.copy_root={id};
          d.literal_write.reset();
        }
        if(op && std::holds_alternative<ValueCopy>(op->operation)) {
          const auto& operand=g_.uses[op->first_use.value].operand;
          if(const auto* s=std::get_if<SpecialValue>(&operand)) {
            if(*s==SpecialValue::kTrue)d.boolean=true;
            else if(*s==SpecialValue::kFalse)d.boolean=false;
          }
        } else if(op) {
          if(const auto* unary=std::get_if<ValueUnary>(&op->operation)) {
            if(const auto truth=Predicate(d,unary->op)) {
              d.when_false=truth->first;d.when_true=truth->second;d.converted=true;
              if(d.boolean)d.boolean=(unary->op==UnaryOperator::kLogicalNot || unary->op==UnaryOperator::kFalseOrZero)?!*d.boolean:*d.boolean;
            } else {d.root=ValueId{id};d.converted=false;d.boolean.reset();d.storage.reset();d.first.reset();}
          }
        }
        if(const auto* reg=std::get_if<abc::RegisterId>(&value.slot);reg && !d.storage) {
          d.storage=*reg;
          if(d.boolean==true && pure_copy)d.literal_write=ExceptionNodeId{def->instruction.value};
          if(d.boolean || std::holds_alternative<PhiValue>(value.origin)) {
            d.when_false=false;d.when_true=true;d.converted=true;
          }
        }
        if(op && copy_[id] && std::holds_alternative<Accumulator>(value.slot) &&
            std::holds_alternative<abc::RegisterId>(in_.ssa.Values()[copy_[id]->value].slot))
          d.first=before_[Node({def->instruction.value}).instruction.value];
        deps_[id]=d;ready_[id]=2;
      }
    }
  }
  void Guards() {
    struct Visit{ExceptionNodeId node;bool leave;};
    std::pmr::vector<std::uint32_t> offsets(in_.flow.nodes.size()+1,0,&q_.memory);
    for(const auto& n:dom_.nodes)if(n.parent)++offsets[n.parent->value+1];
    for(std::size_t i=1;i<offsets.size();++i)offsets[i]+=offsets[i-1];
    std::pmr::vector<ExceptionNodeId> children(offsets.back(),{},&q_.memory);
    std::pmr::vector<std::uint32_t> cursor(offsets,&q_.memory);
    for(std::uint32_t n=0;n<dom_.nodes.size();++n)if(dom_.nodes[n].parent)children[cursor[dom_.nodes[n].parent->value]++]={n};
    std::pmr::vector<std::optional<ExceptionNodeId>> branches(in_.frame.registers,{},&q_.memory);
    struct Change{abc::RegisterId slot;std::optional<ExceptionNodeId> before;};
    std::pmr::vector<Change> changes(&q_.memory);
    std::pmr::vector<std::size_t> restore(in_.flow.nodes.size(),0,&q_.memory);
    std::pmr::vector<Guard> active(&q_.memory);std::pmr::vector<bool> pushed(in_.flow.nodes.size(),false,&q_.memory);
    std::pmr::vector<Visit> visits(&q_.memory);visits.push_back({{0},false});guards_.resize(in_.flow.nodes.size());
    while(!visits.empty()) {
      q_.Step();const auto [id,leave]=visits.back();visits.pop_back();const auto& n=Node(id);
      if(leave) {
        if(pushed[id.value])active.pop_back();
        while(changes.size()>restore[id.value]){const auto change=changes.back();changes.pop_back();branches[change.slot.value]=change.before;}continue;
      }
      restore[id.value]=changes.size();
      visits.push_back({id,true});
      if(n.phase==ExceptionPhase::kCommit) {
        if(const auto* b=std::get_if<BranchOperation>(&Instruction(id).operation)) {
          const auto value=Read(*before_[n.instruction.value],b->predicate.input);
          if(value)for(const auto slot:Aliases(id)){q_.Step();changes.push_back({slot,branches[slot.value]});branches[slot.value]=id;}
        }
        if(const auto value=Write(id)) {
          const auto* slot=std::get_if<abc::RegisterId>(&in_.ssa.Values()[value->value].slot);
          if(slot && deps_[value->value].boolean==true && branches[slot->value]) {
            const auto branch=*branches[slot->value];const auto& b=Node(branch);
            q_.Require(b.successor_count==2,CloseEntryError::kGuard,branch);
            std::optional<ExceptionNodeId> bypass;
            unsigned controlling=0;
            for(std::uint8_t e=0;e<b.successor_count;++e) {
              if(EdgeDominates(branch,e,id))++controlling;
              else bypass=b.successors[e].target;
            }
            const auto& predicate=std::get<BranchOperation>(Instruction(branch).operation);
            const auto input=Read(*before_[Node(branch).instruction.value],predicate.predicate.input);
            const auto truth=input?Predicate(deps_[input->value],predicate.predicate.op):std::nullopt;
            const bool bypass_taken=bypass && b.successors[0].target==*bypass ?
                b.successors[0].kind==ExceptionArcKind::kTaken : b.successors[1].kind==ExceptionArcKind::kTaken;
            if(controlling==1 && bypass && input && deps_[input->value].first && truth &&
                truth->first!=truth->second && truth->second==bypass_taken) {
              active.push_back({branch,id,*deps_[input->value].first,*bypass,*slot});pushed[id.value]=true;
            }
          }
        }
      }
      if(!active.empty())guards_[id.value]=active.back();
      for(auto i=offsets[id.value+1];i>offsets[id.value];--i)visits.push_back({children[i-1],false});
    }
  }
  std::span<const abc::RegisterId> Aliases(ExceptionNodeId branch) const {
    const auto range=branch_aliases_[branch.value];return std::span<const abc::RegisterId>{alias_slots_}.subspan(range.first,range.count);
  }
  bool Aliased(ExceptionNodeId branch,abc::RegisterId slot) {
    const auto values=Aliases(branch);
    return std::binary_search(values.begin(),values.end(),slot,[&](auto a,auto b){q_.Step();return a<b;});
  }
  void BranchAliases() {
    branch_aliases_.resize(in_.flow.nodes.size());q_.Step(in_.flow.nodes.size());
    std::pmr::vector<std::uint32_t> marks(in_.frame.registers,0,&q_.memory);q_.Step(in_.frame.registers);
    std::uint32_t generation=0;
    for(std::uint32_t n=0;n<in_.flow.nodes.size();++n) {
      q_.Step();if(Node({n}).phase!=ExceptionPhase::kCommit)continue;
      const auto* b=std::get_if<BranchOperation>(&Instruction({n}).operation);if(!b)continue;
      auto value=Read(*before_[Node({n}).instruction.value],b->predicate.input);if(!value)continue;
      q_.Require(++generation!=0,CloseEntryError::kResourceLimit);
      const auto start=alias_slots_.size();
      while(value) {
        q_.Step();const auto* slot=std::get_if<abc::RegisterId>(&in_.ssa.Values()[value->value].slot);
        if(slot && marks[slot->value]!=generation){marks[slot->value]=generation;alias_slots_.push_back(*slot);}
        value=copy_[value->value];
      }
      std::sort(alias_slots_.begin()+start,alias_slots_.end(),[&](auto a,auto b){q_.Step();return a<b;});
      q_.Require(alias_slots_.size()<=UINT32_MAX,CloseEntryError::kResourceLimit);
      branch_aliases_[n]={static_cast<std::uint32_t>(start),static_cast<std::uint32_t>(alias_slots_.size()-start)};
    }
  }
  bool UsesAsyncIterator(IteratorProtocolId protocol) const {
    const auto& acquisition = scan_.candidates[protocol.value].acquisition;
    return std::get<ValueIteratorAcquire>(g_.ops[acquisition.operation.value].operation).mode == IteratorMode::kAsync;
  }
  void IndexAwaitConsumers() {
    for (std::uint32_t i = 0; i < g_.ops.size(); ++i) {
      q_.Step();
      const auto& op = g_.ops[i];
      if (op.life != ValueLife::kLive || !std::holds_alternative<ValueAwait>(op.operation)) continue;
      for (std::uint32_t n = 0; n < op.use_count; ++n) {
        q_.Step(); const auto& use = g_.uses[op.first_use.value + n];
        if (use.role == OperandRole::kInput)
          if (const auto* value = std::get_if<ValueId>(&use.operand))
            awaits_.push_back({{Canonical({value->value}).value}, {i}});
      }
    }
    std::sort(awaits_.begin(), awaits_.end(), [&](const auto& a, const auto& b) {
      q_.Step(); return a.input < b.input;
    });
  }
  ExceptionNodeId AwaitForCall(OpId call) {
    const auto& invocation = g_.ops[call.value];
    const auto before = g_.phases[invocation.block.value].input;
    const auto commit = commit_[Node(before).instruction.value];
    q_.Require(invocation.result && commit, CloseEntryError::kAcquisition, before);
    const ValueId value{Canonical({invocation.result->value}).value};
    const auto found = std::lower_bound(awaits_.begin(), awaits_.end(), value,
        [&](const AwaitConsumer& use, ValueId id) { q_.Step(); return use.input < id; });
    q_.Require(found != awaits_.end() && found->input == value &&
        (std::next(found) == awaits_.end() || std::next(found)->input != value),
        CloseEntryError::kAcquisition, before);
    const auto await = g_.phases[g_.ops[found->operation.value].block.value].input;
    q_.Require(Dominates(*commit, await), CloseEntryError::kAcquisition, await);
    return await;
  }
  void ProtocolLoops() {
    protocol_loop_.resize(scan_.candidates.size());protocol_advance_.resize(scan_.candidates.size());
    exhausted_.resize(scan_.candidates.size());success_.resize(scan_.candidates.size());value_read_.resize(scan_.candidates.size());value_ambiguous_.resize(scan_.candidates.size());
    calls_.resize(g_.values.size());q_.Step(g_.values.size());
    std::pmr::vector<std::optional<IteratorProtocolId>> callee(g_.values.size(),{},&q_.memory);
    for(const auto& c:scan_.candidates)if(c.next) {
      const auto& read=g_.ops[c.next->value];q_.Require(read.result.has_value(),CloseEntryError::kAcquisition);
      callee[Canonical({read.result->value}).value]=c.id;
    }
    for(std::uint32_t i=0;i<g_.ops.size();++i) {
      const auto& op=g_.ops[i];
      q_.Step();if(op.life!=ValueLife::kLive || !std::holds_alternative<ValueInvoke>(op.operation))continue;
      std::optional<ValueId> function,receiver;
      for(std::uint32_t u=0;u<op.use_count;++u) {
        q_.Step();const auto& use=g_.uses[op.first_use.value+u];
        if(const auto* value=std::get_if<ValueId>(&use.operand)) {
          if(use.role==OperandRole::kCallee)function=*value;
          if(use.role==OperandRole::kReceiver)receiver=*value;
        }
      }
      if(!function)continue;
      const auto canonical=Canonical({function->value});auto& call=calls_[canonical.value];
      ++call.count;call.arguments=std::get<ValueInvoke>(op.operation).arguments;
      call.operation=OpId{i};
      call.receiver=receiver?std::optional{ValueId{Canonical({receiver->value}).value}}:std::nullopt;
      const auto protocol=callee[canonical.value];if(!protocol){
        continue;
      }
      q_.Require(receiver && Canonical({receiver->value}).value==scan_.candidates[protocol->value].iterator.value,CloseEntryError::kAcquisition);
      RegisterAdvance(*protocol,g_.phases[op.block.value].input);
    }
    q_.Step(protocol_advance_.size());
    if(std::ranges::any_of(protocol_advance_,[](const auto& advance){return !advance;}))FindMixedAdvances();
    std::pmr::vector<std::optional<IteratorProtocolId>> results(g_.values.size(),{},&q_.memory),done(g_.values.size(),{},&q_.memory);
    if (!awaits_.empty()) advance_await_.resize(protocol_advance_.size());
    for(std::uint32_t p=0;p<protocol_advance_.size();++p) {
      q_.Require(protocol_advance_[p].has_value(),CloseEntryError::kLoop,scan_.candidates[p].acquisition.before);
      auto result = Node(*protocol_advance_[p]).instruction;
      if (UsesAsyncIterator({p})) {
        const auto await = AwaitForCall({result.value});
        advance_await_[p] = await;
        result = Node(await).instruction;
      }
      const auto& op=g_.ops[result.value];q_.Require(op.result.has_value());
      results[Canonical({op.result->value}).value]=IteratorProtocolId{static_cast<std::uint32_t>(p)};
    }
    for(const auto& key:keys_.uses) {
      q_.Step();const auto kind=keys_.origins[key.origin].key;
      if(kind!=IteratorKey::kDone && kind!=IteratorKey::kValue)continue;
      const auto& op=g_.ops[key.operation.value];
      for(std::uint32_t u=0;u<op.use_count;++u) {
        q_.Step();const auto& use=g_.uses[op.first_use.value+u];
        if(use.role!=OperandRole::kBase)continue;
        if(const auto* base=std::get_if<ValueId>(&use.operand))
          if(const auto p=results[Canonical({base->value}).value]) {
            q_.Require(op.result.has_value());
            if(kind==IteratorKey::kDone)done[Canonical({op.result->value}).value]=p;
            else {
              const auto before=g_.phases[op.block.value].input;
              // Duplicated value observations cannot define a unique body entry.
              if(value_read_[p->value] && *value_read_[p->value]!=before)value_ambiguous_[p->value]=true;
              else value_read_[p->value]=before;
            }
          }
      }
    }
    for(std::uint32_t n=0;n<in_.flow.nodes.size();++n) {
      q_.Step();if(Node({n}).phase!=ExceptionPhase::kCommit)continue;
      const auto* b=std::get_if<BranchOperation>(&Instruction({n}).operation);if(!b)continue;
      const auto value=Read(*before_[Node({n}).instruction.value],b->predicate.input);if(!value)continue;
      const auto& d=deps_[value->value];const auto p=done[Canonical({d.root.value}).value];if(!p)continue;
      const auto truth=Predicate(d,b->predicate.op);
      q_.Require(truth && truth->first!=truth->second && !exhausted_[p->value],CloseEntryError::kLoop,ExceptionNodeId{n});
      const auto& node=Node({n});q_.Require(node.successor_count==2,CloseEntryError::kLoop,ExceptionNodeId{n});
      for(std::uint8_t e=0;e<node.successor_count;++e) {
        q_.Step();const auto& edge=node.successors[e];const bool taken=edge.kind==ExceptionArcKind::kTaken;
        if(taken==truth->second)exhausted_[p->value]=CompletionEdge{{n},e};
        else success_[p->value]=edge.target;
      }
    }
  }
  void RegisterAdvance(IteratorProtocolId protocol,ExceptionNodeId raw) {
    q_.Require(normal_[raw.value].has_value(),CloseEntryError::kLoop,raw);
    auto loop=loops_.owners[normal_[raw.value]->value];
    if(replay_==CompletionReplay::kAllProtocols) {
      const auto acquisition=scan_.candidates[protocol.value].acquisition.before;
      const auto commit=commit_[Node(acquisition).instruction.value];
      // An always-abrupt inner iterator has no backedge. Its enclosing
      // loop's header precedes acquisition of this activation.
      if(loop && (!commit || !Dominates(*commit,original_[loops_.loops[loop->value].header.value])))loop.reset();
    }
    q_.Require(!protocol_advance_[protocol.value],CloseEntryError::kLoop,raw);
    protocol_loop_[protocol.value]=loop;
    protocol_advance_[protocol.value]=raw;
  }
  void FindMixedAdvances() {
    struct Origins {
      std::optional<IteratorProtocolId> protocol;
      bool next=false,close=false,conflicting=false,unproved=false;
      bool operator==(const Origins&) const = default;
    };
    std::pmr::vector<Origins> origins(g_.values.size(),{},&q_.memory);
    std::pmr::vector<std::optional<IteratorProtocolId>> iterators(g_.values.size(),{},&q_.memory);
    std::pmr::vector<std::optional<IteratorProtocolId>> protected_reads(g_.ops.size(),{},&q_.memory);
    std::pmr::vector<ValueId> pending(&q_.memory);
    q_.Step(g_.values.size()*2+g_.ops.size());
    const auto offer=[&](ValueId value,Origins incoming) {
      auto& fact=origins[value.value];
      if(fact.conflicting)return;
      if(incoming.conflicting || (fact.protocol && fact.protocol!=incoming.protocol))incoming={.conflicting=true};
      else {incoming.next|=fact.next;incoming.close|=fact.close;incoming.unproved|=fact.unproved;}
      if(fact!=incoming){fact=incoming;pending.push_back(value);}
    };
    for(const auto& protocol:scan_.candidates) {
      q_.Step();
      if(protocol_advance_[protocol.id.value] || !protocol.next)continue;
      iterators[protocol.iterator.value]=protocol.id;
      offer(*g_.ops[protocol.next->value].result,{protocol.id,true,false});
    }
    for(const auto& region:scan_.regions) {
      q_.Step();
      if(region.role==IteratorRegionRole::kReturnProtection)
        protected_reads[region.read.operation.value]=region.protocol;
    }
    for(const auto& named:keys_.uses) {
      q_.Step();
      if(keys_.origins[named.origin].key!=IteratorKey::kReturn)continue;
      const auto& read=g_.ops[named.operation.value];
      if(!read.result)continue;
      for(std::uint32_t i=0;i<read.use_count;++i) {
        q_.Step();const auto& use=g_.uses[read.first_use.value+i];
        const auto* base=std::get_if<ValueId>(&use.operand);
        if(use.role==OperandRole::kBase && base)
          if(const auto protocol=iterators[Canonical({base->value}).value])
            offer(*read.result,{.protocol=protocol,.close=true,
                .unproved=protected_reads[named.operation.value]!=protocol});
      }
    }
    const auto transport=[&](const OperandUse& use)->std::optional<ValueId> {
      if(use.life!=ValueLife::kLive)return {};
      if(const auto* join=std::get_if<ValueId>(&use.owner))
        return use.role==OperandRole::kPhiInput?std::optional{*join}:std::nullopt;
      const auto& op=g_.ops[std::get<OpId>(use.owner).value];
      if(use.role==OperandRole::kInput && std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op))
        return op.result;
      return {};
    };
    // Each value grows from one origin to both or to conflicting owners.
    // A shared copy/phi suffix is visited a bounded number of times for the
    // entire method. Another iterator's result cannot certify this receiver.
    std::size_t cursor=0;
    const auto propagate=[&] {
      for(;cursor<pending.size();++cursor) {
        q_.Step();const auto value=pending[cursor];const auto fact=origins[value.value];
        for(auto u=g_.values[value.value].first_use;u;u=g_.uses[u->value].next) {
          q_.Step();
          if(const auto owner=transport(g_.uses[u->value]))offer(*owner,fact);
        }
      }
    };
    propagate();
    // A may-origin match only finds the protocol. Check every live incoming
    // copy/phi edge of its cone, including literal arms and unseeded SCCs.
    // Propagate a missing premise through the same bounded worklist.
    for(const auto& use:g_.uses) {
      q_.Step();const auto owner=transport(use);
      if(!owner)continue;
      auto fact=origins[owner->value];
      if(!fact.protocol || fact.unproved)continue;
      const auto* input=std::get_if<ValueId>(&use.operand);
      if(input && origins[input->value].protocol==fact.protocol)continue;
      fact.unproved=true;
      offer(*owner,fact);
    }
    propagate();
    for(std::uint32_t i=0;i<g_.ops.size();++i) {
      q_.Step();const auto& op=g_.ops[i];const auto* call=std::get_if<ValueInvoke>(&op.operation);
      if(op.life!=ValueLife::kLive || !call || call->receiver!=InvokeReceiver::kExplicit)continue;
      std::optional<ValueId> callee,receiver;
      for(std::uint32_t u=0;u<op.use_count;++u) {
        q_.Step();const auto& use=g_.uses[op.first_use.value+u];
        if(const auto* operand=std::get_if<ValueId>(&use.operand)) {
          if(use.role==OperandRole::kCallee)callee=*operand;
          if(use.role==OperandRole::kReceiver)receiver=*operand;
        }
      }
      if(!callee || !receiver)continue;
      const auto& fact=origins[callee->value];
      if(!fact.protocol || !fact.next || !fact.close ||
          fact.protocol!=iterators[Canonical({receiver->value}).value])continue;
      const auto before=g_.phases[op.block.value].input;
      if(!normal_[before.value] || !loops_.owners[normal_[before.value]->value])continue;
      const auto& site=Instruction(before);
      RegisterAdvance(*fact.protocol,before);
      mixed_advances_.push_back({*fact.protocol,*scan_.candidates[fact.protocol->value].next,
          IteratorOccurrence{{i},before,site.origin,site.pc},*callee,*receiver,
          fact.unproved?AdvanceCalleeSources::kUnproved:AdvanceCalleeSources::kProtocolReads});
    }
    std::sort(mixed_advances_.begin(),mixed_advances_.end(),[&](const auto& a,const auto& b){
      q_.Step();return a.protocol<b.protocol;
    });
  }
  bool Inside(LoopId loop,ExceptionNodeId n) {
    if(!normal_[n.value])return false;
    const auto owner=loops_.owners[normal_[n.value]->value];q_.Step();
    return owner && loop_begin_[loop.value]<=loop_begin_[owner->value] && loop_begin_[owner->value]<loop_end_[loop.value];
  }
  std::uint32_t Stamp() {q_.Require(generation_!=UINT32_MAX,CloseEntryError::kResourceLimit);return ++generation_;}
  Guard GuardFor(ExceptionNodeId read) {
    const auto guard=DiscoverGuard(read);
    const auto nearer=ElidedGuard(read);
    if(!nearer)return guard;
    if(nearer->predicate!=guard.predicate) {
      // A nested handler may see the outer close's store before its own test.
      if(!Dominates(guard.predicate,nearer->predicate))return guard;
    } else {
      // A pending result can reuse a tested slot. If its literal predates
      // the test, prefer the literal written on the executing arm. Preserve
      // transfers of a flag actually produced there (see GuardLiteral).
      if(!guard.write || !nearer->write || guard.write==nearer->write)return guard;
      const auto origin=deps_[Write(*guard.write)->value].literal_write;
      if(!origin || !Dominates(*origin,guard.predicate))return guard;
    }
    guards_[read.value]=*nearer;
    return *nearer;
  }
  Guard DiscoverGuard(ExceptionNodeId read) {
    if(guards_[read.value])return *guards_[read.value];
    if(!verify_) {
      if(const auto elided=ElidedGuard(read)){guards_[read.value]=*elided;return *elided;}
      q_.Require(false,CloseEntryError::kGuard,read);
    }
    // Verifier discovery walks immutable dominance ancestors from the read,
    // rather than trusting the producer's forward mutable guard stacks.
    // Every step consumes the same N log N admission grant; a dense set of
    // independent contexts refuses instead of running an unbounded walk.
    auto cursor=dom_.nodes[read.value].parent;
    while(cursor) {
      q_.Step();const ExceptionNodeId write{cursor->value};const auto value=Write(write);
      if(value && Node(write).phase==ExceptionPhase::kCommit && deps_[value->value].boolean==true) {
        const auto* slot=std::get_if<abc::RegisterId>(&in_.ssa.Values()[value->value].slot);
        if(slot) {
          auto ancestor=dom_.nodes[write.value].parent;
          while(ancestor) {
            q_.Step();const ExceptionNodeId branch{ancestor->value};
            const auto* b=Node(branch).phase==ExceptionPhase::kCommit?std::get_if<BranchOperation>(&Instruction(branch).operation):nullptr;
            if(b) {
              const auto input=Read(*before_[Node(branch).instruction.value],b->predicate.input);
              if(input && Aliased(branch,*slot)) {
                const auto truth=Predicate(deps_[input->value],b->predicate.op);const auto& n=Node(branch);
                unsigned controlled=0;std::optional<ExceptionNodeId> bypass;
                bool taken=false;
                for(std::uint8_t e=0;e<n.successor_count;++e) {
                  q_.Step();if(EdgeDominates(branch,e,write))++controlled;
                  else {bypass=n.successors[e].target;taken=n.successors[e].kind==ExceptionArcKind::kTaken;}
                }
                if(controlled==1 && bypass && truth && truth->first!=truth->second && truth->second==taken && deps_[input->value].first) {
                  Guard found{branch,write,*deps_[input->value].first,*bypass,*slot};guards_[read.value]=found;return found;
                }
                break;
              }
            }
            ancestor=dom_.nodes[ancestor->value].parent;
          }
        }
      }
      cursor=dom_.nodes[cursor->value].parent;
    }
    if(const auto elided=ElidedGuard(read)){guards_[read.value]=*elided;return *elided;}
    q_.Require(false,CloseEntryError::kGuard,read);return {};
  }
  // es2abc can remove the state store or specialize the branch. This search
  // finds the nearest candidate. State() checks every actual flag read and
  // write, and completion replay checks the selected exits independently.
  std::optional<Guard> ElidedGuard(ExceptionNodeId read) {
    // Register allocation may also move the state: the `true` store between
    // the guard and the read can target another register than the test.
    std::optional<ExceptionNodeId> write;
    for(auto ancestor=dom_.nodes[read.value].parent;ancestor;ancestor=dom_.nodes[ancestor->value].parent) {
      q_.Step();const ExceptionNodeId branch{ancestor->value};const auto& n=Node(branch);
      if(const auto value=Write(branch);!write && value && n.phase==ExceptionPhase::kCommit && deps_[value->value].boolean==true && LiteralStore(*value))
        if(std::holds_alternative<abc::RegisterId>(in_.ssa.Values()[value->value].slot)){write=branch;continue;}
      const auto* b=n.phase==ExceptionPhase::kCommit?std::get_if<BranchOperation>(&Instruction(branch).operation):nullptr;
      if(!b)continue;
      const auto input=Read(*before_[n.instruction.value],b->predicate.input);
      if(!input)return {};
      const auto& d=deps_[input->value];
      const auto truth=Predicate(d,b->predicate.op);
      const bool reads_state=d.storage && d.first && truth && truth->first!=truth->second;
      if(!reads_state && !d.boolean)return {};
      unsigned controlled=0;std::optional<ExceptionNodeId> bypass;bool taken=false;
      for(std::uint8_t e=0;e<n.successor_count;++e) {
        q_.Step();if(EdgeDominates(branch,e,read))++controlled;
        else {bypass=n.successors[e].target;taken=n.successors[e].kind==ExceptionArcKind::kTaken;}
      }
      if(controlled!=1 || !bypass)return {};
      if(reads_state && truth->second==taken)
        return Guard{branch,write,*d.first,*bypass,d.storage};
      // Optimizers can specialize one close without eliminating the live
      // flag used by another close (notably the enclosing throw handler).
      // Use the actual SSA Boolean at this branch. Its infeasible arm is
      // still the original continuation candidate, checked by replay.
      if(!d.boolean)return {};
      const auto boolean_test=Predicate(Dependency{.converted=true},b->predicate.op);
      if(!boolean_test || (*d.boolean?boolean_test->second:boolean_test->first)==taken)return {};
      return Guard{branch,write,*before_[n.instruction.value],*bypass,{}};
    }
    return {};
  }
  std::optional<ExceptionNodeId> GuardLiteral(const Guard& guard) {
    if(!guard.write)return {};
    const auto literal=deps_[Write(*guard.write)->value].literal_write;
    // A register copy can transport the private true value to the guard's
    // live slot. Ownership of the literal starts on the executing edge;
    // availability of the updated slot is still checked at the actual write.
    if(!literal || literal==guard.write || !Dominates(*literal,*guard.write) ||
        !Dominates(guard.predicate,*literal))return {};
    const auto& branch=Node(guard.predicate);
    for(std::uint8_t i=0;i<branch.successor_count;++i) {
      q_.Step();const auto target=branch.successors[i].target;
      if(target!=guard.bypass && EdgeDominates(guard.predicate,i,*literal))return literal;
    }
    return {};
  }
  void StateIndex() {
    state_checked_.resize(scan_.candidates.size());value_stamps_.resize(g_.values.size());
    close_guards_.resize(in_.flow.nodes.size());
    guard_owner_.resize(in_.flow.nodes.size());region_offsets_.resize(scan_.candidates.size()+1);
    q_.Step(g_.values.size()+in_.flow.nodes.size()+scan_.candidates.size()*2);
    for(const auto& r:scan_.regions)if(r.role==IteratorRegionRole::kReturnProtection) {
      q_.Step();++region_offsets_[r.protocol.value+1];const auto guard=GuardFor(r.read.before);
      q_.Require(!close_guards_[guard.first.value],CloseEntryError::kGuard,guard.first);
      close_guards_[guard.first.value]=&r;
      for(const auto n:{std::optional{guard.predicate},guard.write,GuardLiteral(guard)}) {
        if(!n)continue;
        q_.Require(!guard_owner_[n->value] || guard_owner_[n->value]==r.protocol,CloseEntryError::kGuard,*n);guard_owner_[n->value]=r.protocol;
      }
    }
    for(std::size_t p=1;p<region_offsets_.size();++p){q_.Step();region_offsets_[p]+=region_offsets_[p-1];}
    region_index_.resize(region_offsets_.back());std::pmr::vector<std::uint32_t> cursor(region_offsets_,&q_.memory);
    for(std::uint32_t r=0;r<scan_.regions.size();++r) {
      q_.Step();const auto& value=scan_.regions[r];if(value.role==IteratorRegionRole::kReturnProtection)region_index_[cursor[value.protocol.value]++]=r;
    }
  }
  void IndexProtectedIterations() {
    if (protected_iterations_indexed_) return;
    protected_iterations_indexed_ = true;
    for (const auto& region : scan_.regions) {
      q_.Step();
      if (region.role != IteratorRegionRole::kEnclosingHandler) continue;
      const auto& body = regions_.layout.regions[region.region.value];
      if (!body.inactive)
        protected_iterations_.push_back({region.protocol, body.body.begin, body.body.end});
    }
    std::sort(protected_iterations_.begin(), protected_iterations_.end(), [&](const auto& a, const auto& b) {
      q_.Step(); return a < b;
    });
    // Multiple close copies can name the same body. For a protocol only
    // the union of verified protected instruction ranges is queried here.
    std::size_t count = 0;
    for (const auto range : protected_iterations_) {
      q_.Step();
      if (count && protected_iterations_[count - 1].protocol == range.protocol &&
          range.begin < protected_iterations_[count - 1].end) {
        auto& prior = protected_iterations_[count - 1];
        prior.end = std::max(prior.end, range.end);
      } else protected_iterations_[count++] = range;
    }
    protected_iterations_.resize(count);
  }
  bool NestedInProtectedIteration(IteratorProtocolId inner, IteratorProtocolId outer) {
    if (replay_ != CompletionReplay::kAllProtocols) return false;
    const auto value = value_read_[outer.value];
    if (!value || value_ambiguous_[outer.value] || !success_[outer.value]) return false;
    const auto commit = commit_[Node(*value).instruction.value];
    const auto acquisition = scan_.candidates[inner.value].acquisition.before;
    if (!commit || !Dominates(*success_[outer.value], *commit) || !Dominates(*commit, acquisition)) return false;
    IndexProtectedIterations();
    const auto instruction = Node(acquisition).instruction;
    const auto found = std::upper_bound(protected_iterations_.begin(), protected_iterations_.end(),
        std::pair{outer, instruction}, [&](const auto& key, const auto& range) {
          q_.Step(); return key < std::pair{range.protocol, range.begin};
        });
    if (found == protected_iterations_.begin()) return false;
    const auto& range = *std::prev(found);
    return range.protocol == outer && instruction < range.end;
  }
  void VerifyArkClosedState() {
    if(mixed_advances_.empty())return;
    std::pmr::vector<std::optional<IteratorProtocolId>> writes(in_.flow.nodes.size(),{},&q_.memory);
    std::pmr::vector<bool> mixed(scan_.candidates.size(),false,&q_.memory);
    q_.Step(writes.size()+mixed.size());
    for(const auto& advance:mixed_advances_) {
      q_.Step();
      mixed[advance.protocol.value]=advance.sources==AdvanceCalleeSources::kProtocolReads;
    }
    struct Query {
      IteratorProtocolId protocol;
      // No operand means trace a false initializer to the fresh acquisition.
      std::optional<SsaValueId> value;
      ExceptionNodeId node;
      auto operator<=>(const Query&) const = default;
    };
    std::pmr::set<Query> seen(&q_.memory);
    std::pmr::vector<Query> pending(&q_.memory);
    const auto dimension=writes.size()+preds_.size()+in_.ssa.Values().size()+in_.ssa.AllInputs().size();
    constexpr std::size_t kStatesPerInput=8;
    q_.Require(dimension<=SIZE_MAX/kStatesPerInput,CloseEntryError::kResourceLimit);
    const auto limit=dimension*kStatesPerInput;
    std::size_t traversed=0;
    const auto add=[&](Query query) {
      q_.Step();
      q_.Require(traversed<limit,CloseEntryError::kResourceLimit,query.node);
      ++traversed;
      if(seen.insert(query).second)pending.push_back(query);
    };
    for(const auto& region:scan_.regions) {
      q_.Step();
      if(region.role!=IteratorRegionRole::kReturnProtection || !mixed[region.protocol.value])continue;
      const auto guard=GuardFor(region.read.before);
      // A constant predicate supplies no flag version for the mixed advance
      // re-entry proof. That proof must still check live state.
      q_.Require(guard.storage.has_value(),CloseEntryError::kGuard,guard.first);
      // A removed store is conceptually executed before the getter. It is
      // harmless only when no later guard observes the pre-close false.
      auto& write=writes[guard.write.value_or(region.read.before).value];
      q_.Require(!write || write==region.protocol,CloseEntryError::kGuard,guard.predicate);
      write=region.protocol;
      const auto reads=Reads(guard.first);
      q_.Require(reads.size()==1,CloseEntryError::kGuard,guard.first);
      add({region.protocol,reads.front().value,guard.first});
    }
    for(std::size_t cursor=0;cursor<pending.size();++cursor) {
      q_.Step();
      const auto [protocol,operand,node]=pending[cursor];
      const auto acquisition=scan_.candidates[protocol.value].acquisition.before;
      const auto activation=*commit_[Node(acquisition).instruction.value];
      if(!operand) {
        if(node==activation)continue;
        q_.Require(node!=protocol_advance_[protocol.value],CloseEntryError::kGuard,node);
      } else {
        const auto value=*operand;
        const auto& original=in_.ssa.Values()[value.value];
        if(writes[node.value]==protocol) {
          q_.Require(deps_[value.value].boolean==true,CloseEntryError::kGuard,node);
          continue;
        }
        q_.Require(node!=activation,CloseEntryError::kGuard,node);
        if(const auto* def=std::get_if<InstructionValue>(&original.origin);def && def->instruction.value==node.value) {
          if(std::holds_alternative<abc::RegisterId>(original.slot) &&
              deps_[value.value].boolean==false && LiteralStore(value)) {
            // A false definition can dominate the step and still be executed
            // again by a backedge. Only acquisition may reset the state.
            add({protocol,{},node});
            continue;
          }
          q_.Require(copy_[value.value].has_value(),CloseEntryError::kGuard,node);
          add({protocol,*copy_[value.value],*before_[Node(node).instruction.value]});
          continue;
        }
        if(const auto* phi=std::get_if<PhiValue>(&original.origin);phi && phi->block.value==node.value) {
          const auto inputs=in_.ssa.Inputs(value);
          q_.Require(!inputs.empty(),CloseEntryError::kGuard,node);
          for(const auto& arm:inputs) {
            const auto* edge=std::get_if<SsaEdge>(&arm.edge);
            q_.Require(edge && edge->successor<Node({edge->source.value}).successor_count &&
                Node({edge->source.value}).successors[edge->successor].target==node,
                CloseEntryError::kGuard,node);
            add({protocol,arm.value,{edge->source.value}});
          }
          continue;
        }
      }
      bool incoming=false;
      for(auto i=pred_offsets_[node.value];i<pred_offsets_[node.value+1];++i) {
        q_.Step();
        const auto from=preds_[i].source;
        if(!dom_.nodes[from.value].begin)continue;
        incoming=true;
        add({protocol,operand,from});
      }
      q_.Require(incoming,CloseEntryError::kGuard,node);
    }
  }
  void Between(ExceptionNodeId begin,ExceptionNodeId end,abc::RegisterId storage,
      bool allow_true,bool pure,bool allow_spill=false) {
    q_.Require(Dominates(begin,end),CloseEntryError::kGuard,end);
    const auto stamp=Stamp();std::pmr::vector<ExceptionNodeId> queue(&q_.memory);queue.push_back(end);
    for(std::size_t i=0;i<queue.size();++i) {
      q_.Step();const auto node=queue[i];if(node==begin || stamps_[node.value]==stamp)continue;stamps_[node.value]=stamp;
      if(pure) {
        const auto& effects=Instruction(node).effects;
        q_.Require(effects.exceptional==ExceptionalCompletion::kImpossible && effects.normal==LanguageEffect::kNone &&
            effects.before_throw==LanguageEffect::kNone,CloseEntryError::kGuard,node);
      }
      if(const auto write=Write(node)) {
        if(const auto* slot=std::get_if<abc::RegisterId>(&in_.ssa.Values()[write->value].slot);slot && *slot==storage)
          q_.Require((allow_true && deps_[write->value].boolean==true) ||
              (allow_spill && !deps_[write->value].boolean && copy_[write->value] &&
               std::holds_alternative<abc::RegisterId>(in_.ssa.Values()[copy_[write->value]->value].slot)),CloseEntryError::kGuard,node);
      }
      for(auto p=pred_offsets_[node.value];p<pred_offsets_[node.value+1];++p){q_.Step();queue.push_back(preds_[p].source);}
    }
  }
  // A register value defined from a Boolean literal through accumulator
  // transport only (`ldtrue; sta vN`), as opposed to a register-to-register
  // copy of an earlier state value, which the state walk follows instead.
  bool LiteralStore(SsaValueId id) {
    for(auto at=copy_[id.value];at;at=copy_[at->value]) {
      q_.Step();if(!std::holds_alternative<Accumulator>(in_.ssa.Values()[at->value].slot))return false;
    }
    return true;
  }
  void State(const IteratorRegionCandidate& region,const Guard& guard,ExceptionNodeId acquisition,ExceptionNodeId advance) {
    if(!state_checked_[region.protocol.value]) {
    std::pmr::vector<SsaValueId> queue(&q_.memory);
    const auto stamp=Stamp();
    // Guards of one protocol may test different registers (register
    // allocation moves the state, and an elided store leaves only a copy).
    // The backward walk below proves each reaching value is protocol state.
    bool reads_state=false;
    for(auto p=region_offsets_[region.protocol.value];p<region_offsets_[region.protocol.value+1];++p) {
      q_.Step();const auto& r=scan_.regions[region_index_[p]];const auto candidate=GuardFor(r.read.before);
      if(candidate.storage) {
        reads_state=true;
        const auto reads=Reads(candidate.first);
        q_.Require(reads.size()==1,CloseEntryError::kGuard,candidate.first);
        queue.push_back(reads.front().value);
      }
      if(candidate.write)queue.push_back(*Write(*candidate.write));
    }
    bool has_state_definition = false;
    for(std::size_t i=0;i<queue.size();++i) {
      q_.Step();const auto id=queue[i];if(value_stamps_[id.value]==stamp)continue;value_stamps_[id.value]=stamp;
      const auto& value=in_.ssa.Values()[id.value];
      if(std::holds_alternative<PhiValue>(value.origin)) {
        for(const auto arm:PhiInputs(id)){q_.Step();queue.push_back(arm);}continue;
      }
      const auto* origin=std::get_if<InstructionValue>(&value.origin);
      q_.Require(origin && Node({origin->instruction.value}).phase==ExceptionPhase::kCommit,CloseEntryError::kGuard);
      const ExceptionNodeId node{origin->instruction.value};
      const auto* slot=std::get_if<abc::RegisterId>(&value.slot);
      // Any boolean literal the state reaches is either the initializer or a
      // protocol-owned close store, whichever register allocation chose.
      if(slot && deps_[id.value].boolean && LiteralStore(id)) {
        q_.Require(Dominates(acquisition,node),CloseEntryError::kGuard,node);
        if(!*deps_[id.value].boolean) {
          // Several pure writes of false before the first advance can be
          // harmless; none may reset the live state after iteration starts.
          q_.Require(Dominates(node,advance),CloseEntryError::kGuard,node);
        } else q_.Require(guard_owner_[node.value]==region.protocol,CloseEntryError::kGuard,node);
        has_state_definition = true;
      } else {
        q_.Require(copy_[id.value].has_value() && std::holds_alternative<ValueCopy>(g_.ops[Node(node).instruction.value].operation),CloseEntryError::kGuard,node);
        queue.push_back(*copy_[id.value]);
      }
    }
    // A specialized normal close can read a constant instead of flag
    // storage. A later handler's SSA definitions may then all be checked
    // close writes. An unobserved false initializer need not reach that read.
    q_.Require(!reads_state || has_state_definition,CloseEntryError::kGuard,guard.first);
    // Closed state is private control, not an observable user boolean. Follow
    // real SSA use links through transport/phis to the certified predicates.
    const auto forward=Stamp();
    for(std::size_t i=0;i<queue.size();++i) {
      q_.Step();const auto id=queue[i];if(value_stamps_[id.value]==forward)continue;value_stamps_[id.value]=forward;
      for(auto use=g_.values[id.value].first_use;use;use=g_.uses[use->value].next) {
        q_.Step();const auto& u=g_.uses[use->value];
        if(const auto* phi=std::get_if<ValueId>(&u.owner)){queue.push_back({phi->value});continue;}
        const auto op=std::get<OpId>(u.owner);const auto& value=g_.ops[op.value];
        if(std::holds_alternative<ValueCopy>(value.operation) || std::holds_alternative<ValueUnary>(value.operation)) {
          q_.Require(value.result.has_value(),CloseEntryError::kGuard);
          if(const auto* unary=std::get_if<ValueUnary>(&value.operation))q_.Require(Predicate(deps_[id.value],unary->op).has_value(),CloseEntryError::kGuard);
          queue.push_back({value.result->value});
        } else if(std::holds_alternative<ValueBranch>(value.operation)) {
          q_.Require(value.block.value<g_.phases.size(),CloseEntryError::kInput);
          const auto before=g_.phases[value.block.value].input;const auto commit=commit_[Node(before).instruction.value];
          q_.Require(commit && guard_owner_[commit->value]==region.protocol,CloseEntryError::kGuard,before);
        } else q_.Require(false,CloseEntryError::kGuard,ExceptionNodeId{value.block.value});
      }
    }
    state_checked_[region.protocol.value]=true;
    }
    if (const auto storage=guard.storage) {
      const auto root_reads=Reads(guard.first);q_.Require(root_reads.size()==1,CloseEntryError::kGuard,guard.first);
      auto version=root_reads[0].value;auto snapshot=guard.first;
      for(;;) {
        q_.Step();const auto& value=in_.ssa.Values()[version.value];
        const auto* slot=std::get_if<abc::RegisterId>(&value.slot);
        if(slot && *slot==*storage)break;
        const auto* origin=std::get_if<InstructionValue>(&value.origin);
        q_.Require(origin && copy_[version.value],CloseEntryError::kGuard,guard.first);
        snapshot=*before_[Node({origin->instruction.value}).instruction.value];version=*copy_[version.value];
      }
      // A register alias is allowed, but not a stale snapshot retained across a
      // previous close. Reprove availability on the original exception graph.
      Between(snapshot,guard.first,*storage,false,false);
      Between(guard.first,guard.predicate,*storage,false,true);
    }
    // Reaching the return getter must not bypass the true update through a
    // redefinition of the closed state. Walk original predecessors (including
    // pre-throw snapshots), never infer this from physical instruction order.
    // After the store the state lives in the stored register, which register
    // allocation may differ from the tested one (the old one can be reused).
    if(guard.write)Between(*guard.write,region.read.before,
        std::get<abc::RegisterId>(in_.ssa.Values()[Write(*guard.write)->value].slot),true,false);
    // Without a store, the tested SSA value stays in force; the compiler may
    // reuse its register to spill an unrelated value on the way to the getter.
    else if(guard.storage)Between(guard.predicate,region.read.before,*guard.storage,false,false,true);
    // The return method must be called on this exact iterator, not on the
    // flag, the next-result object, or a separately created iterator.
    const auto result=g_.ops[region.read.operation.value].result;q_.Require(result.has_value(),CloseEntryError::kAcquisition);
    const auto& call=calls_[Canonical({result->value}).value];
    q_.Require(call.count==1 && call.arguments==0 && call.receiver &&
        call.receiver->value==scan_.candidates[region.protocol.value].iterator.value,CloseEntryError::kAcquisition,region.read.before);
  }
  bool BoundaryTransport(ExceptionNodeId n) const {
    const auto& node=Node(n);
    if(node.phase==ExceptionPhase::kCatch || node.successor_count!=1 ||
        node.successors[0].kind==ExceptionArcKind::kException) return false;
    const auto& instruction=Instruction(n);
    const auto transfer=abc::GetControlTransfer(body_.instructions[node.instruction.value].decoded.opcode);
    const auto& effect=instruction.effects;
    if(!transfer || (*transfer!=abc::ControlTransfer::kFallthrough && *transfer!=abc::ControlTransfer::kJump) ||
        effect.exceptional!=ExceptionalCompletion::kImpossible || effect.normal!=LanguageEffect::kNone ||
        effect.before_throw!=LanguageEffect::kNone) return false;
    const auto& registers=effect.normal_registers;
    if(!registers.read_count && !registers.range && !registers.write) return true;
    const auto* assignment=std::get_if<ScalarAssignment>(&instruction.operation);
    const auto* value=assignment?std::get_if<ScalarValue>(&assignment->expression):nullptr;
    // The exhaustion route can initialize a scalar before joining a break.
    // Index the shared boundary while retaining the write on its own edge.
    return value != nullptr;
  }
  bool SharedBoundary(ExceptionNodeId n) {
    bool reached=false;
    for(auto i=pred_offsets_[n.value];i<pred_offsets_[n.value+1];++i) {
      q_.Step();
      if(!dom_.nodes[preds_[i].source.value].begin) continue;
      if(reached) return true;
      reached=true;
    }
    return false;
  }
  ExceptionNodeId Boundary(ExceptionNodeId n) {
    const auto stamp=Stamp();
    std::pmr::vector<ExceptionNodeId> path(&q_.memory);
    for(;;) {
      q_.Step();
      if(boundaries_[n.value]) break;
      q_.Require(stamps_[n.value]!=stamp,CloseEntryError::kContinuation,n);
      stamps_[n.value]=stamp;
      if(!BoundaryTransport(n)) {
        boundaries_[n.value]=n;
        break;
      }
      path.push_back(n);
      n=Node(n).successors[0].target;
    }
    auto result=*boundaries_[n.value];
    // A copy still belongs to its original incoming edge. Stop at the first
    // reachable join so shared code retains its own scope and phi inputs.
    // Cache backwards once the transport path is known to be acyclic.
    for(auto node=path.rbegin();node!=path.rend();++node) {
      q_.Step();
      if(SharedBoundary(*node)) result=*node;
      boundaries_[node->value]=result;
    }
    return result;
  }
  std::optional<LoopId> ExitingLoop(CompletionEdge edge, ExceptionNodeId target) {
    if(!normal_[edge.source.value] ||
       Node(edge.source).successors[edge.successor].kind==ExceptionArcKind::kException)return {};
    const auto owner=loops_.owners[normal_[edge.source.value]->value];
    return owner && !Inside(*owner,target) ? owner : std::nullopt;
  }
  ExitWitnessRange ExitWitnesses(ExceptionNodeId target) {
    q_.Step(1+std::bit_width(exit_witness_ranges_.size()));
    const auto [range,created]=exit_witness_ranges_.try_emplace(target,ExitWitnessRange{exit_witnesses_.size(),0});
    if(!created)return range->second;
    const auto first=pred_offsets_[target.value], last=pred_offsets_[target.value+1];
    for(auto i=first;i<last;++i) {
      q_.Step();const auto owner=ExitingLoop(preds_[i],target);
      if(!owner)continue;
      // A normal exit witnesses an outward break only for strict descendants
      // of its owner. Each predecessor contributes one half-open interval.
      const auto begin=loop_begin_[owner->value]+1,end=loop_end_[owner->value];
      if(begin==end)continue;
      exit_witnesses_.push_back({begin,1});
      exit_witnesses_.push_back({end,-1});
    }
    auto witnesses=std::span(exit_witnesses_).subspan(range->second.first);
    std::sort(witnesses.begin(),witnesses.end(),[&](auto a,auto b){q_.Step();return a.position<b.position;});
    std::int64_t active=0;
    for(auto& witness:witnesses){q_.Step();active+=witness.count;witness.count=active;}
    range->second.count=witnesses.size();
    return range->second;
  }
  bool EnclosingBreakTarget(LoopId loop, ExceptionNodeId target, CompletionEdge arriving) {
    if(!loops_.loops[loop.value].parent || pred_offsets_[target.value+1]-pred_offsets_[target.value]<2 ||
        Inside(loop,target))return false;
    // Index a shared landing once. Several closes, or several nested loops,
    // may query it. A valid witness must be independent of this arrival.
    const auto range=ExitWitnesses(target);
    const auto witnesses=std::span(exit_witnesses_).subspan(range.first,range.count);
    const auto position=loop_begin_[loop.value];
    const auto after=std::upper_bound(witnesses.begin(),witnesses.end(),position,
        [&](auto at,auto witness){q_.Step();return at<witness.position;});
    if(after==witnesses.begin() || std::prev(after)->count==0)return false;
    if(std::prev(after)->count>1)return true;
    const auto owner=ExitingLoop(arriving,target);
    return !owner || position<=loop_begin_[owner->value] || position>=loop_end_[owner->value];
  }
  Continuation Continue(const Guard& start,std::optional<LoopId> loop,ExceptionNodeId exhausted,CompletionEdge incoming) {
    auto n=start.bypass;
    const auto stamp=Stamp();
    std::optional<ExceptionNodeId> continuation;
    auto completion_exit=exhausted;
    if(continuation_arrivals_.empty()) {
      q_.Step(in_.flow.nodes.size());
      continuation_arrivals_.resize(in_.flow.nodes.size());
    }
    std::uint32_t order=0, after_close=0;
    std::pmr::vector<SsaValueId> transport_writes(&q_.memory);
    for(;;) {
      q_.Step();q_.Require(stamps_[n.value]!=stamp,CloseEntryError::kContinuation,n);stamps_[n.value]=stamp;
      continuation_arrivals_[n.value]={incoming,order++};
      // Derive the eventual completion through an enclosing close's bypass,
      // but cut this relation at its original entry. No enclosing effects are
      // absorbed or executed by this close. State/reference/priority of every
      // occurrence must still verify before a method can obtain ownership.
      if(const auto* next=close_guards_[n.value]) {
        const auto outer=protocol_loop_[next->protocol.value];
        // Natural membership ends at backedge paths. A child acquired under
        // the outer body's protection can have its own latch and still be
        // absent from the outer natural loop when it exits on every path.
        // Completion replay checks both original closes and their priority.
        const auto inner = *current_protocol_;
        const bool natural_child = loop && outer &&
            loop_begin_[outer->value] < loop_begin_[loop->value] && loop_begin_[loop->value] < loop_end_[outer->value];
        q_.Require(next->protocol != inner && (natural_child ||
            NestedInProtectedIteration(inner, next->protocol)), CloseEntryError::kContinuation, n);
        if(!continuation)continuation=n;
        if(replay_==CompletionReplay::kAllProtocols) {
          q_.Require(exhausted_[next->protocol.value].has_value(),CloseEntryError::kContinuation,n);
          const auto exit=*exhausted_[next->protocol.value];
          completion_exit=Boundary(Node(exit.source).successors[exit.successor].target);
        }
        const auto guard=GuardFor(next->read.before);
        incoming=BypassEdge(guard);
        after_close=order;
        transport_writes.clear();
        n=guard.bypass;continue;
      }
      const auto& node=Node(n);const auto& instruction=Instruction(n);
      if(n==completion_exit)
        return {{PendingCompletionKind::kBreak,{},n},incoming.source,incoming,continuation};
      // A labelled break can skip the inner iterator's exhaustion code. Cut
      // at the exact join with an independent enclosing-loop exit; the
      // ordinary control verifier still owns which lexical loop is exited.
      if(loop && EnclosingBreakTarget(*loop,n,incoming))
        return {{PendingCompletionKind::kBreak,{},n},incoming.source,incoming,continuation};
      if(node.phase==ExceptionPhase::kBefore) {
        if(const auto* ret=std::get_if<ReturnOperation>(&instruction.operation)) {
          CompletionPayload payload;
          std::optional<SsaValueId> carrier;
          if(const auto value=Read(n,ret->value)) {
            carrier=ReturnCarrier(*value,stamp,order);
            const auto identity=Canonical(*value);
            const auto* origin=std::get_if<InstructionValue>(&in_.ssa.Values()[carrier->value].origin);
            const auto* assignment=origin ?
                std::get_if<ScalarAssignment>(&Instruction({origin->instruction.value}).operation) : nullptr;
            const auto* literal=assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
            const auto* special=literal ? std::get_if<SpecialValue>(literal) : nullptr;
            // Keep an available undefined definition so enclosing closes
            // see the same SSA identity through copies and trivial phis.
            // A path-selected or late literal needs no register at entry.
            if(special && *special==SpecialValue::kUndefined &&
                (identity!=*carrier || !Dominates({origin->instruction.value},start.first))) carrier.reset();
            else payload=identity;
          }
          else q_.Require(std::get_if<SpecialValue>(&ret->value) && std::get<SpecialValue>(ret->value)==SpecialValue::kUndefined,CloseEntryError::kPayload,n);
          return {{PendingCompletionKind::kReturn,payload,CompletionCaller{}},n,{},continuation,carrier};
        }
        if(const auto* thrown=std::get_if<ThrowOperation>(&instruction.operation);thrown&&thrown->kind==ThrowKind::kValue) {
          const auto value=Read(n,thrown->value);q_.Require(value.has_value(),CloseEntryError::kPayload,n);
          return {{PendingCompletionKind::kThrow,Canonical(*value),CompletionCaller{}},n,{},continuation};
        }
      }
      const bool pure = instruction.effects.exceptional==ExceptionalCompletion::kImpossible &&
          instruction.effects.normal==LanguageEffect::kNone && instruction.effects.before_throw==LanguageEffect::kNone;
      // A successful lexical pop can separate two native close actions.
      // Follow its unchanged phases to find the pending completion. The
      // outcome replay and bound environment verify it separately from copies.
      const bool scope_exit = replay_ == CompletionReplay::kAllProtocols &&
          in_.Bound() && IsLexicalScopeExit(instruction);
      if (!scope_exit && replay_ == CompletionReplay::kAllProtocols &&
          node.phase == ExceptionPhase::kBefore && (!loop || !Inside(*loop,n)) && !BoundaryTransport(n)) {
        // A headerless iteration can still have an ordinary continuation
        // after close. Its lexical placement is verified separately from
        // the close outcome and original operand producers.
        const auto boundary=ObservedContinuation(n,loop,stamp,after_close,transport_writes);
        const auto edge=continuation_arrivals_[boundary.value].edge;
        return {{PendingCompletionKind::kBreak,{},boundary},edge.source,edge,continuation,{},true};
      }
      q_.Require(pure || scope_exit,CloseEntryError::kContinuation,n);
      q_.Require(node.successor_count==1,CloseEntryError::kContinuation,n);
      if (replay_ == CompletionReplay::kAllProtocols && node.phase == ExceptionPhase::kCommit)
        if (const auto written = Write(n)) transport_writes.push_back(*written);
      const auto next=node.successors[0].target;
      if(node.phase==ExceptionPhase::kCommit && std::holds_alternative<JumpOperation>(instruction.operation) && loop && !Inside(*loop,next)) {
        const auto outer=header_loop_[next.value];
        if(outer && loop_begin_[outer->value]<loop_begin_[loop->value] && loop_begin_[loop->value]<loop_end_[outer->value])
          return {{PendingCompletionKind::kContinue,{},next},n,CompletionEdge{n,0},continuation};
      }
      incoming={n,0};n=next;
    }
  }
  ExceptionNodeId ObservedContinuation(ExceptionNodeId action,std::optional<LoopId> loop,std::uint32_t stamp,
      std::uint32_t after_close, std::span<const SsaValueId> transport_writes) {
    auto boundary=action;
    auto first=continuation_arrivals_[action.value].order;
    // A pure producer can belong to ordinary code even when its operand is
    // prepared before the first comparison. Query the original SSA copy
    // roots so that several reads never retraverse the same copy chain.
    const auto retain=[&](SsaValueId value) {
      q_.Step();
      const auto* origin=std::get_if<InstructionValue>(&in_.ssa.Values()[value.value].origin);
      if(!origin)return;
      const auto before=before_[Node({origin->instruction.value}).instruction.value];
      if(!before || stamps_[before->value]!=stamp || (loop && Inside(*loop,*before)))return;
      const auto position=continuation_arrivals_[before->value].order;
      if(position>=after_close && position<first){boundary=*before;first=position;}
    };
    for(const auto& read:Reads(action)) {
      const auto root=deps_[read.value.value].copy_root;
      retain(root);
      if(root!=read.value)retain(read.value);
    }
    if (transport_writes.empty()) return boundary;
    // The first ordinary action may check a different operand, for example a
    // binding's TDZ, before the continuation consumes an earlier RHS. Use
    // original def-use and dominance to keep that preparation with its use.
    if (!observable_reads_) {
      observable_reads_.emplace(&q_.memory);
      for (const auto& read : in_.ssa.AllReads()) {
        q_.Step();
        const ExceptionNodeId use{read.instruction.value};
        const auto visit = dom_.nodes[use.value].begin;
        if (!visit || BoundaryTransport(use)) continue;
        observable_reads_->emplace_back(read.value, visit);
        const auto root = deps_[read.value.value].copy_root;
        if (root != read.value) observable_reads_->emplace_back(root, visit);
      }
      std::sort(observable_reads_->begin(), observable_reads_->end(), [&](const auto& left, const auto& right) {
        q_.Step();
        return left < right;
      });
    }
    const auto& subtree = dom_.nodes[action.value];
    for (const auto written : transport_writes) {
      q_.Step(1 + std::bit_width(observable_reads_->size()));
      const auto use = std::lower_bound(observable_reads_->begin(), observable_reads_->end(),
          std::pair{written, subtree.begin});
      if (use != observable_reads_->end() && use->first == written && use->second < subtree.end)
        retain(written);
    }
    return boundary;
  }
  CompletionEdge BypassEdge(const Guard& guard) {
    const auto& predicate=Node(guard.predicate);
    for(std::uint8_t edge=0;edge<predicate.successor_count;++edge) {
      q_.Step();
      if(predicate.successors[edge].target==guard.bypass) return {guard.predicate,edge};
    }
    throw CloseEntryFailure{CloseEntryError::kGuard};
  }
  SsaValueId ReturnCarrier(SsaValueId value,std::uint32_t stamp,std::uint32_t limit) {
    // Read the one input selected along the original bypass continuation.
    // A phi outside that walk is state already carried into the close. Do
    // not replace it with a merge of all arms or a recreated producer.
    for(;;) {
      q_.Step();
      value=deps_[value.value].copy_root;
      const auto* phi=std::get_if<PhiValue>(&in_.ssa.Values()[value.value].origin);
      if(!phi || stamps_[phi->block.value]!=stamp) return value;
      const auto arrival=continuation_arrivals_[phi->block.value];
      if(arrival.order>=limit) return value;
      limit=arrival.order;
      value=IncomingValue(value,arrival.edge);
    }
  }
  PendingCompletion OnEntry(PendingCompletion pending, CompletionEdge edge) {
    const auto* payload = std::get_if<SsaValueId>(&pending.payload);
    if (!payload) return pending;
    const auto target = Node(edge.source).successors[edge.successor].target;
    const auto* phi = std::get_if<PhiValue>(&in_.ssa.Values()[payload->value].origin);
    if (!phi || phi->block.value != target.value) return pending;

    // The completion uses the destination phi AFTER the entry; its selected
    // operand exists on the incoming edge. Keep different incoming returns
    // distinct even when they share all of their close and return bytecode.
    pending.payload=Canonical(IncomingValue(*payload,edge));
    return pending;
  }
  std::optional<SsaValueId> FindIncomingValue(SsaValueId phi, CompletionEdge edge) {
    // RegisterSsa publishes inputs in (phi, source, successor) order.
    const auto inputs = in_.ssa.AllInputs();
    const auto key = std::tuple{phi, BlockId{edge.source.value}, edge.successor};
    const auto selected = std::lower_bound(inputs.begin(), inputs.end(), key,
        [&](const PhiInput& arm, const auto& wanted) {
          q_.Step();
          if (arm.phi != std::get<0>(wanted)) return arm.phi < std::get<0>(wanted);
          const auto* from = std::get_if<SsaEdge>(&arm.edge);
          return !from || std::tuple{from->source, from->successor} <
              std::tuple{std::get<1>(wanted), std::get<2>(wanted)};
        });
    const auto* source = selected != inputs.end() && selected->phi == phi
        ? std::get_if<SsaEdge>(&selected->edge) : nullptr;
    if (!source || source->source.value != edge.source.value || source->successor != edge.successor) return {};
    return selected->value;
  }
  SsaValueId IncomingValue(SsaValueId phi, CompletionEdge edge) {
    const auto value = FindIncomingValue(phi, edge);
    q_.Require(value.has_value(), CloseEntryError::kPayload, edge.source);
    return *value;
  }
  std::optional<bool> KnownBranch(ExceptionNodeId source) {
    const auto& node = Node(source);
    const auto* branch = node.phase == ExceptionPhase::kCommit ?
        std::get_if<BranchOperation>(&Instruction(source).operation) : nullptr;
    if (!branch) return {};
    const auto before = *before_[node.instruction.value];
    const auto tested = Read(before, branch->predicate.input);
    if (!tested || !deps_[tested->value].boolean) return {};
    const auto truth = Predicate(Dependency{.converted=true}, branch->predicate.op);
    if (!truth) return {};
    return *deps_[tested->value].boolean ? truth->second : truth->first;
  }
  struct ReachableBranches {
    std::uint8_t arcs = 0;
    bool reached = false;
  };
  std::pmr::vector<ReachableBranches> BooleanReachability() {
    q_.Step(in_.flow.nodes.size());
    std::pmr::vector<ReachableBranches> reachable(in_.flow.nodes.size(), {}, &q_.memory);
    std::pmr::vector<ExceptionNodeId> work(&q_.memory);
    reachable.front().reached = true;
    work.push_back(ExceptionNodeId{0});
    // Borrow original successors. The structural dominators include both
    // branch arms, including dead prefixes split across multiple blocks.
    for (std::size_t i = 0; i < work.size(); ++i) {
      q_.Step();
      const auto source = work[i];
      const auto& node = Node(source);
      const auto taken = KnownBranch(source);
      for (std::uint8_t successor = 0; successor < node.successor_count; ++successor) {
        q_.Step();
        const auto& edge = node.successors[successor];
        if (taken && *taken != (edge.kind == ExceptionArcKind::kTaken)) continue;
        reachable[source.value].arcs |= std::uint8_t{1} << successor;
        auto& target = reachable[edge.target.value];
        if (target.reached) continue;
        target.reached = true;
        work.push_back(edge.target);
      }
    }
    return reachable;
  }
  void ProveClosedEntries(CloseEntries& entries) {
    std::pmr::vector<bool> demanded(&q_.memory);
    for (const auto& close : entries.closes) {
      q_.Step();
      if (!close.state_write || !close.entries.front().retained_continuation) continue;
      if (demanded.empty()) {
        q_.Step(entries.iterations.size());
        demanded.resize(entries.iterations.size());
      }
      demanded[close.protocol.value] = true;
    }
    if (demanded.empty()) return;
    const auto reachable = BooleanReachability();
    CloseGuardEdges guard_edges([&] { q_.Step(); }, &q_.memory);
    const auto write = [&](ExceptionNodeId node) { return Write(node); };
    const auto pure_copy = [&](SsaValueId value) {
      // Dependencies resets the root at every non-copy, potentially
      // throwing copy or observable operation. Borrow the exact input.
      return deps_[value.value].copy_root != value ? copy_[value.value] : std::nullopt;
    };
    for (const auto& close : entries.closes) {
      q_.Step();
      if (!demanded[close.protocol.value]) continue;
      const auto read = g_.phases[g_.ops[close.read.value].block.value].input;
      const auto& guard = guards_[read.value];
      q_.Require(guard && guard->predicate == close.predicate, CloseEntryError::kGuard, read);
      if (!guard->storage) continue;
      const auto reads = Reads(guard->first);
      q_.Require(reads.size() == 1, CloseEntryError::kGuard, guard->first);
      const auto value = reads.front().value;
      if (deps_[value.value].boolean.has_value()) continue;
      // State() proved this exact SSA value Boolean and GuardFor() matched
      // its true arm to the original bypass. Preserve that edge even where
      // its target has other incoming paths to the same Phi.
      const auto edge = close.guard_bypass;
      if (!(reachable[edge.source.value].arcs & (std::uint8_t{1} << edge.successor))) continue;
      const auto* phi = std::get_if<PhiValue>(&in_.ssa.Values()[value.value].origin);
      q_.Require(guard_edges.Record(in_.flow, pred_offsets_, edge, value,
          phi ? std::optional{ExceptionNodeId{phi->block.value}} : std::nullopt, write, pure_copy),
          CloseEntryError::kGuard, edge.source);
    }
    const auto known_true = [&](SsaValueId value, CompletionEdge edge) {
      if (deps_[value.value].boolean.has_value()) return *deps_[value.value].boolean;
      return guard_edges.ProvesTrue(value, edge);
    };
    enum class Truth : std::uint8_t { kUnseen, kVisiting, kUnproved, kTrue };
    struct Frame {
      SsaValueId value;
      std::uint32_t next;
      std::optional<SsaValueId> waiting;
      bool reached = false;
    };
    q_.Step(in_.ssa.Values().size());
    std::pmr::vector<Truth> memo(in_.ssa.Values().size(), Truth::kUnseen, &q_.memory);
    std::pmr::vector<Frame> pending(&q_.memory);
    const auto start = [&](SsaValueId value) {
      if (memo[value.value] != Truth::kUnseen) return;
      const auto& d = deps_[value.value];
      if (d.boolean) memo[value.value] = *d.boolean ? Truth::kTrue : Truth::kUnproved;
      else if (std::holds_alternative<PhiValue>(in_.ssa.Values()[value.value].origin)) {
        memo[value.value] = Truth::kVisiting;
        pending.push_back({value, phi_offsets_[value.value], {}});
      } else memo[value.value] = Truth::kUnproved;
    };
    const auto prove = [&](SsaValueId original) {
      const auto root = deps_[original.value].copy_root;
      start(root);
      while (!pending.empty()) {
        q_.Step();
        auto& frame = pending.back();
        if (frame.waiting && memo[frame.waiting->value] != Truth::kTrue) {
          memo[frame.value.value] = Truth::kUnproved;
          pending.pop_back();
          continue;
        }
        frame.waiting.reset();
        if (frame.next == phi_offsets_[frame.value.value + 1]) {
          memo[frame.value.value] = frame.reached ? Truth::kTrue : Truth::kUnproved;
          pending.pop_back();
          continue;
        }
        const auto& arm = in_.ssa.AllInputs()[frame.next++];
        const auto* incoming = std::get_if<SsaEdge>(&arm.edge);
        if (incoming && !(reachable[incoming->source.value].arcs & (std::uint8_t{1} << incoming->successor)))
          continue;
        frame.reached = true;
        if (incoming && known_true(arm.value, {{incoming->source.value}, incoming->successor})) continue;
        frame.waiting = deps_[arm.value.value].copy_root;
        start(*frame.waiting);
      }
      return memo[root.value] == Truth::kTrue;
    };
    using Premise = ClosedGateArrival::Premise;
    std::pmr::set<SsaValueId> checked_selectors(&q_.memory);
    std::pmr::vector<Premise> pending_selectors(&q_.memory);
    const auto enqueue = [&](Premise premise) {
      if (checked_selectors.insert(premise.selector).second) pending_selectors.push_back(premise);
    };
    const auto catch_value = [&](SsaValueId value) -> std::optional<Premise> {
      const auto selector = deps_[value.value].copy_root;
      const auto* merged = std::get_if<PhiValue>(&in_.ssa.Values()[selector.value].origin);
      if (!merged) return {};
      const ExceptionNodeId catcher{merged->block.value};
      if (Node(catcher).phase != ExceptionPhase::kCatch) return {};
      return Premise{selector, catcher};
    };
    for (auto& close : entries.closes) {
      q_.Step();
      if (!demanded[close.protocol.value]) continue;
      const auto& first = close.entries.front();
      if (!first.catcher && first.entry.pending.kind != PendingCompletionKind::kReturn) continue;
      const auto read = g_.phases[g_.ops[close.read.value].block.value].input;
      const auto& guard = guards_[read.value];
      q_.Require(guard && guard->predicate == close.predicate, CloseEntryError::kGuard, read);
      if (!guard->storage) continue;
      const auto reads = Reads(guard->first);
      q_.Require(reads.size() == 1, CloseEntryError::kGuard, guard->first);
      const auto root = deps_[reads.front().value.value].copy_root;
      const auto* phi = std::get_if<PhiValue>(&in_.ssa.Values()[root.value].origin);
      // Select the Phi operand on this original edge. A Catch or the
      // normal guard entry can be reached before or after an earlier close.
      // Static branch facts exclude only their own impossible edges.
      for (auto& entry : close.entries) {
        q_.Step();
        const auto boundary = entry.catcher.value_or(guard->first);
        const auto value = phi && phi->block.value == boundary.value ?
            FindIncomingValue(root, entry.entry.edge) : std::optional{root};
        entry.closed_guard = value && (prove(*value) || known_true(*value, entry.entry.edge));
        if (!value || entry.closed_guard || !entry.catcher ||
            entry.entry.pending.kind != PendingCompletionKind::kThrow) continue;
        const auto premise = catch_value(*value);
        if (!premise || premise->catcher == *entry.catcher) continue;
        if (entries.closed_gate_selections.size() == entries.closed_gate_selections.capacity())
          q_.Reserve(entries.closed_gate_selections,
              std::max(std::size_t{1}, 2 * entries.closed_gate_selections.capacity()));
        entries.closed_gate_selections.push_back({entry.entry.edge, premise->selector, premise->catcher});
        enqueue(*premise);
      }
    }
    for (std::size_t i = 0; i < pending_selectors.size(); ++i) {
      q_.Step();
      const auto current = pending_selectors[i];
      for (const auto& arm : in_.ssa.Inputs(current.selector)) {
        q_.Step();
        const auto* incoming = std::get_if<SsaEdge>(&arm.edge);
        if (!incoming) continue;
        const CompletionEdge edge{{incoming->source.value}, incoming->successor};
        if (!(reachable[edge.source.value].arcs & (std::uint8_t{1} << edge.successor)) ||
            Node(edge.source).successors[edge.successor].kind != ExceptionArcKind::kException) continue;
        std::optional<Premise> premise;
        if (!prove(arm.value) && !known_true(arm.value, edge)) {
          premise = catch_value(arm.value);
          // A different Catch's value stays conditional until the exact
          // forwarding dispatch is matched. A re-entry through this Catch
          // cannot use a previous activation's selected SSA input.
          if (!premise || premise->catcher == current.catcher ||
              !Dominates(premise->catcher, edge.source)) continue;
          enqueue(*premise);
        }
        if (entries.closed_gate_arrivals.size() == entries.closed_gate_arrivals.capacity())
          q_.Reserve(entries.closed_gate_arrivals,
              std::max(std::size_t{1}, 2 * entries.closed_gate_arrivals.capacity()));
        entries.closed_gate_arrivals.push_back({current.selector, edge, premise});
      }
    }
    const auto less = [&](const auto& a, const auto& b) { q_.Step(); return a < b; };
    std::sort(entries.closed_gate_selections.begin(), entries.closed_gate_selections.end(), less);
    std::sort(entries.closed_gate_arrivals.begin(), entries.closed_gate_arrivals.end(), less);
  }
  std::optional<SsaValueId> ReturnBinding(const Continuation& completion,
      const PendingCompletion& pending, CompletionEdge edge) const {
    if (!completion.return_carrier || pending.payload == CompletionPayload{*completion.return_carrier})
      return {};
    const auto carrier = *completion.return_carrier;
    const auto& origin = in_.ssa.Values()[carrier.value].origin;
    if (pending.payload != CompletionPayload{Canonical(carrier)}) return {};
    if (const auto* phi=std::get_if<PhiValue>(&origin); phi && !Dominates({phi->block.value},edge.source)) return {};
    if (const auto* value=std::get_if<InstructionValue>(&origin); value && !Dominates({value->instruction.value},edge.source)) return {};
    // This is the original return operand after removing only transparent
    // copies. Its value exists before this close. Replay must still observe
    // its identity on each exit after executing the intervening SSA writes.
    return carrier;
  }
  void Exits(DerivedClose& close,TryId internal) {
    const auto stamp=Stamp();
    std::pmr::vector<ExceptionNodeId> queue(&q_.memory);
    for(const auto& entry:close.entries) {
      const auto& source=Node(entry.entry.edge.source);
      const auto target=source.successors[entry.entry.edge.successor].target;
      if(stamps_[target.value]!=stamp){stamps_[target.value]=stamp;queue.push_back(target);}
    }
    // No dense per-close bit matrix survives; work is globally prepaid. Each
    // reachable edge is visited once in this sparse close query.
    std::pmr::vector<CompletionExit> cuts(&q_.memory);
    const auto target=close.entries.front().entry.pending.target;
    std::pmr::set<ExceptionNodeId> shared(&q_.memory);
    if(target==CompletionTarget{close.iteration.exit}) {
      auto n=Node(close.iteration.exhausted.source).successors[close.iteration.exhausted.successor].target;
      // Only the actual exhaustion corridor is shared. A private jump after
      // a close is still a member of that close, even if it reaches the same
      // final target. The exhaustion corridor retains its own scalar writes.
      while(n!=close.iteration.exit) {
        q_.Step();q_.Require(Boundary(n)==close.iteration.exit && Node(n).successor_count==1,
            CloseEntryError::kContinuation,n);
        q_.Step(1+std::bit_width(shared.size()));
        q_.Require(shared.insert(n).second,CloseEntryError::kContinuation,n);
        n=Node(n).successors[0].target;
      }
    }
    for(std::size_t i=0;i<queue.size();++i) {
      q_.Step();const auto n=queue[i];const auto& node=Node(n);const auto& instruction=Instruction(n);
      if((node.exception && !node.exception->target) ||
          (node.phase==ExceptionPhase::kCommit && std::holds_alternative<ReturnOperation>(instruction.operation)))
        cuts.push_back(CompletionCallerExit{n});
      for(std::uint8_t e=0;e<node.successor_count;++e) {
        q_.Step();const auto& edge=node.successors[e];
        const bool external=edge.kind==ExceptionArcKind::kException &&
          (!node.exception || !node.exception->target || node.exception->target->region!=internal);
        // Cut before the exhaustion corridor. Its jumps and scalar writes
        // belong to ordinary control; close-only copies keep their SSA uses.
        const bool completion=edge.kind!=ExceptionArcKind::kException && std::holds_alternative<ExceptionNodeId>(target) &&
          (edge.target==std::get<ExceptionNodeId>(target) ||
           (q_.Step(1+std::bit_width(shared.size())),shared.contains(edge.target)));
        const bool chained=edge.kind!=ExceptionArcKind::kException && close.continuation==edge.target;
        if(external || completion || chained)cuts.push_back(CompletionEdge{n,e});
        else if(stamps_[edge.target.value]!=stamp){stamps_[edge.target.value]=stamp;queue.push_back(edge.target);}
      }
    }
    q_.Reserve(close.exits,cuts.size());close.exits.assign(cuts.begin(),cuts.end());
  }
  CloseIterationBoundary Iteration(IteratorProtocolId id) {
    q_.Require(id.value<protocol_loop_.size() && protocol_advance_[id.value] &&
        exhausted_[id.value] && success_[id.value],CloseEntryError::kLoop);
    const auto loop=protocol_loop_[id.value];
    const auto exhausted=*exhausted_[id.value];
    const auto exit=Boundary(Node(exhausted.source).successors[exhausted.successor].target);
    return {*protocol_advance_[id.value],exhausted,exit,*success_[id.value],
        loop?std::optional{original_[loops_.loops[loop->value].header.value]}:std::nullopt,
        value_ambiguous_[id.value]?std::nullopt:value_read_[id.value],
        advance_await_.empty()?std::nullopt:advance_await_[id.value]};
  }
  void VerifyUnclosedIterations(const CloseEntries& entries) {
    if(entries.iterations.empty())return;
    std::pmr::vector<bool> closes(entries.iterations.size(),false,&q_.memory);
    q_.Step(closes.size());
    for(const auto& close:entries.closes){q_.Step();closes[close.protocol.value]=true;}
    if(std::all_of(closes.begin(),closes.end(),[&](bool closed){q_.Step();return closed;}))return;

    // Follow original exception edges from the value's successful Commit.
    // Scope wrappers and handler projections may cut real normal backedges.
    // Exiting the activation, returning, or propagating a throw here would
    // execute native IteratorClose and needs a corresponding explicit close.
    // Reuse one mark/worklist arena across protocols. Every traversed edge is
    // charged against this derivation's method-wide N log N admission grant.
    std::pmr::vector<std::uint32_t> seen(in_.flow.nodes.size(),0,&q_.memory);
    std::pmr::vector<ExceptionNodeId> pending(&q_.memory);
    q_.Step(seen.size());
    for(const auto& candidate:scan_.candidates) {
      q_.Step();const auto id=candidate.id.value;
      if(closes[id])continue;
      current_protocol_=candidate.id;current_read_.reset();
      const auto& iteration=entries.iterations[id];
      const auto loop=protocol_loop_[id];
      const auto start=iteration.value?commit_[Node(*iteration.value).instruction.value]:std::nullopt;
      q_.Require(loop && iteration.loop_header && start && Dominates(iteration.success,*start),
          CloseEntryError::kContinuation,iteration.advance);
      const auto header=*iteration.loop_header;
      const auto offer=[&](ExceptionNodeId node) {
        if(node==header || seen[node.value]==id+1)return;
        q_.Require(Inside(*loop,node),CloseEntryError::kContinuation,node);
        seen[node.value]=id+1;pending.push_back(node);
      };
      pending.clear();offer(*start);
      for(std::size_t i=0;i<pending.size();++i) {
        q_.Step();const auto n=pending[i];const auto& node=Node(n);
        q_.Require(node.successor_count && (!node.exception || node.exception->target),
            CloseEntryError::kContinuation,n);
        for(std::uint8_t e=0;e<node.successor_count;++e){q_.Step();offer(node.successors[e].target);}
      }
    }
  }
  DerivedClose Close(const IteratorRegionCandidate& region, const CloseIterationBoundary& iteration,
      const DerivedClose* known) {
    const auto loop=protocol_loop_[region.protocol.value];const auto read=region.read.before;
    const auto guard=GuardFor(read);
    const auto& acquisition=scan_.candidates[region.protocol.value].acquisition;
    const auto acquisition_commit=commit_[Node(acquisition.before).instruction.value];
    q_.Require(acquisition_commit && Dominates(*acquisition_commit,guard.first) &&
        Dominates(guard.first,guard.predicate) && Dominates(guard.write.value_or(guard.predicate),read),CloseEntryError::kAcquisition,read);
    q_.Require(!loop || !Inside(*loop,acquisition.before),CloseEntryError::kAcquisition,acquisition.before);
    const auto advance=iteration.advance;
    const auto advance_commit=commit_[Node(advance).instruction.value];
    q_.Require(advance_commit && Dominates(*advance_commit,guard.first),CloseEntryError::kAcquisition,guard.first);
    const auto success=iteration.success;
    const auto exit=iteration.exit;
    q_.Require(Dominates(success,guard.first),CloseEntryError::kExternalEntry,guard.first);
    State(region,guard,*acquisition_commit,advance);
    const auto bypass_edge=BypassEdge(guard);
    const auto pending=Continue(guard,loop,exit,bypass_edge);
    DerivedClose close{region.protocol,region.read.operation,iteration,guard.predicate,guard.write,guard.storage};
    if (UsesAsyncIterator(region.protocol)) {
      const auto result = g_.ops[region.read.operation.value].result;
      const auto& call = calls_[Canonical({result->value}).value];  // State verified the unique call.
      close.await = AwaitForCall(call.operation);
    }
    close.guard_bypass=bypass_edge;
    close.continuation=pending.close;
    if (close.continuation && pending.pending.kind == PendingCompletionKind::kReturn) {
      const auto* value = std::get_if<SsaValueId>(&pending.pending.payload);
      const auto* phi = value ? std::get_if<PhiValue>(&in_.ssa.Values()[value->value].origin) : nullptr;
      if (phi && phi->block.value == guard.first.value) close.return_merge = *value;
    }
    if(pending.pending.kind==PendingCompletionKind::kThrow) {
      const auto payload=std::get<SsaValueId>(pending.pending.payload);
      const auto* origin=std::get_if<InstructionValue>(&in_.ssa.Values()[payload.value].origin);
      q_.Require(origin && Node({origin->instruction.value}).phase==ExceptionPhase::kCatch,CloseEntryError::kCatch,pending.origin);
      const ExceptionNodeId catcher{origin->instruction.value};
      bool associated=false;
      for(const auto& r:scan_.regions) {
        q_.Step();if(r.protocol!=region.protocol || r.read!=region.read || r.role!=IteratorRegionRole::kEnclosingHandler)continue;
        associated|=regions_.layout.regions[r.region.value].handler.begin==Node(catcher).instruction;
      }
      q_.Require(associated && Dominates(catcher,guard.first),CloseEntryError::kCatch,catcher);
      q_.Reserve(close.entries,pred_offsets_[catcher.value+1]-pred_offsets_[catcher.value]);
      for(auto i=pred_offsets_[catcher.value];i<pred_offsets_[catcher.value+1];++i) {
        q_.Step();const auto edge=preds_[i];const auto& source=Node(edge.source);
        if(!dom_.nodes[edge.source.value].begin)continue;
        // The body handler can also be entered by an error from an inlined
        // close copy. Its CURRENT exception is the pending Throw here. Do not
        // substitute the earlier Break/Return or require natural-loop
        // membership of the inner Catch's private exit arm.
        q_.Require(source.successors[edge.successor].kind==ExceptionArcKind::kException &&
            Dominates(*acquisition_commit,edge.source) && Dominates(success,edge.source),CloseEntryError::kExternalEntry,edge.source);
        q_.Require(source.exception.has_value(),CloseEntryError::kCatch,edge.source);
        CompletionPayload thrown=CompletionExceptionValue{edge.source};
        if(const auto* explicit_throw=std::get_if<ThrownValue>(&source.exception->exception)) {
          const auto value=Read(edge.source,explicit_throw->value);q_.Require(value.has_value(),CloseEntryError::kPayload,edge.source);thrown=*value;
        }
        CompletionTarget destination=CompletionCaller{};
        const auto& terminal=Node(pending.origin);
        if(terminal.exception && terminal.exception->target) {
          const auto target=terminal.successors[0].target;destination=target;
        }
        close.entries.push_back({{edge,{PendingCompletionKind::kThrow,thrown,destination}},edge.source,catcher,{}});
      }
    } else {
      q_.Reserve(close.entries,pred_offsets_[guard.first.value+1]-pred_offsets_[guard.first.value]);
      for(auto i=pred_offsets_[guard.first.value];i<pred_offsets_[guard.first.value+1];++i) {
        q_.Step();const auto edge=preds_[i];
        if(!dom_.nodes[edge.source.value].begin)continue;
        q_.Require(Node(edge.source).successors[edge.successor].kind!=ExceptionArcKind::kException &&
            Dominates(success,edge.source),CloseEntryError::kExternalEntry,edge.source);
        auto completion = OnEntry(pending.pending, edge);
        const auto binding = ReturnBinding(pending, completion, edge);
        close.entries.push_back({{edge,std::move(completion),binding},pending.origin,{},pending.transfer,
            false,pending.retained_continuation});
      }
    }
    q_.Require(!close.entries.empty(),CloseEntryError::kExternalEntry,guard.first);
    Exits(close,region.region);
    if (known) {
      // Only the paired derivation supplies a relation from these exact
      // immutable inputs. Discover the guard, pending values and exits
      // independently, then match the ordered query before reusing its solve.
      q_.Require(known->protocol == close.protocol && known->read == close.read &&
          known->return_merge == close.return_merge &&
          close.entries.size() == known->entries.size() && close.exits.size() == known->exits.size(),
          CloseEntryError::kCorrespondence, read);
      q_.Step(close.entries.size() + close.exits.size());
      q_.Require(std::ranges::equal(close.entries, known->entries,
          [](const auto& a, const auto& b) { return Same(a.entry, b.entry); }) &&
          close.exits == known->exits, CloseEntryError::kCorrespondence, read);
      return close;
    }
    std::pmr::vector<CompletionEntry> entries(&q_.memory);
    for(const auto& e:close.entries)entries.push_back(e.entry);
    const auto fail_relation = [&](const CompletionRelationFailure& failure) {
      throw CloseEntryFailure{
          failure.kind == CompletionRelationError::kResourceLimit ? CloseEntryError::kResourceLimit :
          failure.kind == CompletionRelationError::kWorkLimit ? CloseEntryError::kWorkLimit : CloseEntryError::kCorrespondence,
          region.protocol, region.read.operation, failure.node, failure};
    };
    if (!relation_inputs_) {
      try {
        relation_inputs_.emplace(body_, profile_, in_.frame.registers, in_.flow,
            in_.ssa, replay_, std::nullopt, q_.Remaining());
      } catch (const CompletionRelationFailure& failure) {
        fail_relation(failure);
      } catch (const RawEventFailure& failure) {
        throw CloseEntryFailure{
            failure.kind == RawEventError::kResourceLimit ? CloseEntryError::kResourceLimit :
            failure.kind == RawEventError::kWorkLimit ? CloseEntryError::kWorkLimit :
                                                      CloseEntryError::kCorrespondence,
            region.protocol, region.read.operation};
      }
      q_.memory.Observe(relation_inputs_->Peak());
      q_.memory.Retain(relation_inputs_->Bytes());
      q_.Step(relation_inputs_->Work());
    }
    auto relation=AnalyzeCompletionRelation(body_,profile_,in_.frame.registers,in_.flow,in_.ssa,
        entries,close.exits,{q_.Remaining(),std::numeric_limits<std::size_t>::max(),replay_},
        &*relation_inputs_);
    if(const auto* failure=std::get_if<CompletionRelationFailure>(&relation)) fail_relation(*failure);
    close.relation=std::get<CompletionRelation>(std::move(relation));
    q_.memory.Observe(close.relation.peak_bytes);q_.Step(close.relation.work);
    q_.memory.Retain(close.relation.arrivals.capacity()*sizeof(CompletionArrival)+close.relation.leaving.capacity()*sizeof(CompletionLeaving));
    return close;
  }
  const abc::MethodBody& body_;abc::ProfileId profile_;const ValueProgram& g_;
  const PhasedControlInput& in_;const ExceptionPlan& regions_;const IteratorKeys& keys_;const IteratorProtocolScan& scan_;
  mutable Quota q_;ValueIdentities identities_;DominatorTree dom_;EdgeDominance edge_dom_;LoopForest loops_;
  std::optional<CompletionRelationInputs> relation_inputs_;
  std::pmr::vector<std::optional<ExceptionNodeId>> before_,commit_,catch_;
  std::pmr::vector<std::optional<SsaValueId>> copy_;
  std::pmr::vector<Dependency> deps_;std::pmr::vector<std::uint8_t> ready_;
  std::pmr::vector<std::optional<ControlNodeId>> normal_;std::pmr::vector<ExceptionNodeId> original_;
  std::pmr::vector<const IteratorRegionCandidate*> close_guards_;
  std::pmr::vector<ProtectedIteration> protected_iterations_;
  std::pmr::vector<std::optional<Guard>> guards_;std::pmr::vector<std::optional<LoopId>> protocol_loop_;
  std::pmr::vector<std::optional<ExceptionNodeId>> protocol_advance_,advance_await_;
  std::pmr::vector<AwaitConsumer> awaits_;
  std::pmr::vector<std::uint32_t> pred_offsets_;std::pmr::vector<CompletionEdge> preds_;
  std::pmr::vector<std::uint32_t> stamps_,loop_begin_,loop_end_;
  std::pmr::vector<std::optional<LoopId>> header_loop_;
  std::pmr::vector<std::optional<CompletionEdge>> exhausted_;
  std::pmr::vector<std::optional<ExceptionNodeId>> success_;
  std::pmr::vector<std::optional<ExceptionNodeId>> value_read_;
  std::pmr::vector<bool> value_ambiguous_;
  std::pmr::vector<CallFact> calls_;
  std::pmr::vector<bool> state_checked_;
  std::pmr::vector<std::uint32_t> value_stamps_;
  std::pmr::vector<std::optional<IteratorProtocolId>> guard_owner_;
  std::pmr::vector<std::uint32_t> region_offsets_,region_index_;
  std::pmr::vector<AliasRange> branch_aliases_;
  std::pmr::vector<abc::RegisterId> alias_slots_;
  std::pmr::vector<std::optional<ExceptionNodeId>> boundaries_;
  std::pmr::vector<ContinuationArrival> continuation_arrivals_;
  std::optional<std::pmr::vector<std::pair<SsaValueId, std::uint32_t>>> observable_reads_;
  std::pmr::vector<ExitWitness> exit_witnesses_;
  std::pmr::map<ExceptionNodeId,ExitWitnessRange> exit_witness_ranges_;
  std::pmr::vector<std::optional<SsaValueId>> writes_;
  std::pmr::vector<std::uint32_t> read_offsets_,phi_offsets_;
  std::pmr::vector<SsaValueId> phi_values_;
  std::pmr::vector<MixedIteratorAdvance> mixed_advances_;
  bool verify_;
  CompletionReplay replay_;
  bool protected_iterations_indexed_ = false;
  std::uint32_t generation_=0;
};
std::variant<CloseEntries,CloseEntryFailure> Build(const abc::MethodBody& body,
    abc::ProfileId profile,const ValueProgram& graph,const PhasedControlInput& input,
    const ExceptionPlan& regions,const IteratorKeys& keys,const IteratorProtocolScan& scan,
    SemanticBudget budget,bool reverse,CompletionReplay replay,const CloseEntries* known_relations = nullptr) {
  MethodPerformanceScope performance(MethodPhase::kCloseEntries);
  if (performance) performance.Analysis(ProtocolPerformanceInput(graph, input, replay), reverse);
  try {
    Derivation proof(body,profile,graph,input,regions,keys,scan,budget,reverse,replay);
    try {
      auto entries = proof.Run(reverse, known_relations);
      performance.Measure(entries.peak_bytes, {}, entries.work);
      return entries;
    } catch(CloseEntryFailure f) {
      // A partial raw analysis can still establish why native projection is
      // unavailable. Preserve that receipt while propagating real limits.
      if(f.kind!=CloseEntryError::kWorkLimit && f.kind!=CloseEntryError::kResourceLimit)
        if(const auto mixed=proof.MixedAdvanceFailure())return *mixed;
      if(!f.protocol)f.protocol=proof.current_protocol_;
      if(!f.read)f.read=proof.current_read_;
      return f;
    }
  }catch(CloseEntryFailure f){return f;}
  catch(const std::bad_alloc&){return CloseEntryFailure{CloseEntryError::kResourceLimit};}
  catch(const std::length_error&){return CloseEntryFailure{CloseEntryError::kResourceLimit};}
}
}
CloseEntryFailure NativeAdvanceFailure(const MixedIteratorAdvance& mixed) {
  return {CloseEntryError::kAdvanceIdentity,mixed.protocol,mixed.cached_next,mixed.call.before,{},mixed.call,mixed.sources};
}
std::variant<CloseEntries,CloseEntryFailure> DeriveCloseEntries(const abc::MethodBody& body,
    abc::ProfileId profile,const ValueProgram& graph,const PhasedControlInput& input,
    const ExceptionPlan& regions,const IteratorKeys& keys,const IteratorProtocolScan& scan,SemanticBudget budget,CompletionReplay replay) {
  return Build(body,profile,graph,input,regions,keys,scan,budget,false,replay);
}
namespace {
std::variant<std::uint64_t, CloseEntryFailure> CheckEntries(const CloseEntries& expected,
    const CloseEntries& supplied, SemanticBudget budget, bool same_relation_inputs) {
  auto work=expected.work;
  const auto step=[&]() {if(work==budget.work)return false;++work;return true;};
  if(expected.closes.size()!=supplied.closes.size() || expected.iterations.size()!=supplied.iterations.size() ||
      expected.mixed_advances.size()!=supplied.mixed_advances.size() ||
      expected.closed_gate_selections.size()!=supplied.closed_gate_selections.size() ||
      expected.closed_gate_arrivals.size()!=supplied.closed_gate_arrivals.size())
    return CloseEntryFailure{CloseEntryError::kCorrespondence};
  const auto check_gates = [&](const auto& a, const auto& b) -> std::optional<CloseEntryFailure> {
    for (std::size_t i=0; i<a.size(); ++i) {
      if (!step()) return CloseEntryFailure{CloseEntryError::kWorkLimit};
      if (a[i]!=b[i]) return CloseEntryFailure{CloseEntryError::kCorrespondence};
    }
    return {};
  };
  if (const auto failed=check_gates(expected.closed_gate_selections,supplied.closed_gate_selections)) return *failed;
  if (const auto failed=check_gates(expected.closed_gate_arrivals,supplied.closed_gate_arrivals)) return *failed;
  for(std::size_t i=0;i<expected.mixed_advances.size();++i) {
    if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
    if(expected.mixed_advances[i]!=supplied.mixed_advances[i])return CloseEntryFailure{CloseEntryError::kCorrespondence};
  }
  for(std::size_t i=0;i<expected.iterations.size();++i) {
    if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
    if(expected.iterations[i]!=supplied.iterations[i])return CloseEntryFailure{CloseEntryError::kCorrespondence};
  }
  for(std::size_t i=0;i<expected.closes.size();++i) {
    const auto& a=expected.closes[i];const auto& b=supplied.closes[i];
    if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
    if(a.protocol!=b.protocol || a.read!=b.read || a.iteration!=b.iteration || a.predicate!=b.predicate ||
        a.state_write!=b.state_write || a.state_slot!=b.state_slot || a.guard_bypass!=b.guard_bypass ||
        a.continuation!=b.continuation || a.await!=b.await || a.return_merge!=b.return_merge || a.precision!=b.precision ||
        a.entries.size()!=b.entries.size() || a.exits.size()!=b.exits.size())
      return CloseEntryFailure{CloseEntryError::kCorrespondence,a.protocol,a.read};
    for(std::size_t e=0;e<a.exits.size();++e) {
      if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
      if(a.exits[e]!=b.exits[e])return CloseEntryFailure{CloseEntryError::kCorrespondence,a.protocol,a.read};
    }
    if (!same_relation_inputs) {
      if (a.relation.arrivals.size() != b.relation.arrivals.size() ||
          a.relation.leaving.size() != b.relation.leaving.size())
        return CloseEntryFailure{CloseEntryError::kCorrespondence, a.protocol, a.read};
      for(std::size_t e=0;e<a.relation.arrivals.size();++e) {
        if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
        if(a.relation.arrivals[e]!=b.relation.arrivals[e])return CloseEntryFailure{CloseEntryError::kCorrespondence,a.protocol,a.read};
      }
      for(std::size_t e=0;e<a.relation.leaving.size();++e) {
        if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
        if(a.relation.leaving[e]!=b.relation.leaving[e])return CloseEntryFailure{CloseEntryError::kCorrespondence,a.protocol,a.read};
      }
    }
    for(std::size_t e=0;e<a.entries.size();++e) {
      const auto& x=a.entries[e];const auto& y=b.entries[e];
      if(!step())return CloseEntryFailure{CloseEntryError::kWorkLimit};
      if(!Same(x.entry,y.entry)||x.origin!=y.origin || x.catcher!=y.catcher || x.transfer!=y.transfer ||
          x.closed_guard!=y.closed_guard || x.retained_continuation!=y.retained_continuation)
        return CloseEntryFailure{CloseEntryError::kCorrespondence,a.protocol,a.read};
    }
  }
  return work;
}
}  // namespace
std::size_t CloseEntryBytes(const CloseEntries& entries) {
  const auto bytes = [](const auto& rows) {
    return rows.capacity() * sizeof(typename std::decay_t<decltype(rows)>::value_type);
  };
  auto size = bytes(entries.closes) + bytes(entries.iterations) + bytes(entries.mixed_advances) +
      bytes(entries.closed_gate_selections) + bytes(entries.closed_gate_arrivals);
  for (const auto& close : entries.closes)
    size += bytes(close.entries) + bytes(close.exits) +
        bytes(close.relation.arrivals) + bytes(close.relation.leaving);
  return size;
}

std::variant<std::uint64_t,CloseEntryFailure> VerifyCloseEntries(const abc::MethodBody& body,
    abc::ProfileId profile,const ValueProgram& graph,const PhasedControlInput& input,
    const ExceptionPlan& regions,const IteratorKeys& keys,const IteratorProtocolScan& scan,
    const CloseEntries& supplied,SemanticBudget budget,CompletionReplay replay) {
  const auto rebuilt = Build(body, profile, graph, input, regions, keys, scan, budget, true, replay);
  if (const auto* failure = std::get_if<CloseEntryFailure>(&rebuilt)) return *failure;
  return CheckEntries(std::get<CloseEntries>(rebuilt), supplied, budget, false);
}

std::variant<CloseEntries,CloseEntryFailure> DeriveCheckedCloseEntries(const abc::MethodBody& body,
    abc::ProfileId profile,const ValueProgram& graph,const PhasedControlInput& input,
    const ExceptionPlan& regions,const IteratorKeys& keys,const IteratorProtocolScan& scan,
    SemanticBudget budget,CompletionReplay replay) {
  auto derived = DeriveCloseEntries(body, profile, graph, input, regions, keys, scan, budget, replay);
  if (const auto* failure = std::get_if<CloseEntryFailure>(&derived)) return *failure;
  auto& entries = std::get<CloseEntries>(derived);
  const auto retained = CloseEntryBytes(entries);
  if (retained > budget.bytes) return CloseEntryFailure{CloseEntryError::kResourceLimit};
  const SemanticBudget left{budget.bytes - retained, budget.work - entries.work};
  const auto checked = Build(body, profile, graph, input, regions, keys, scan, left, true, replay, &entries);
  if (const auto* failure = std::get_if<CloseEntryFailure>(&checked)) return *failure;
  const auto& expected = std::get<CloseEntries>(checked);
  const auto work = CheckEntries(expected, entries, left, true);
  if (const auto* failure = std::get_if<CloseEntryFailure>(&work)) return *failure;
  entries.peak_bytes = std::max(entries.peak_bytes, retained + expected.peak_bytes);
  entries.work += std::get<std::uint64_t>(work);
  return derived;
}
}  // namespace abcd::source
