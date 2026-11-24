#include "for_of_identity.h"
#include "completion_ports.h"
#include "../analysis/idf_scratch.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_phi.h"
#include "abcd/analysis/dominators.h"
#include <algorithm>
#include <bit>
#include <stdexcept>

namespace abcd::source {
namespace {
using namespace analysis;
struct Quota {
  analysis::detail::IdfScratch memory;
  std::uint64_t left, initial;
  ForOfIdentityFailure witness{ForOfIdentityError::kCorrespondence};
  explicit Quota(SemanticBudget b):memory(b.bytes),left(b.work),initial(b.work) {}
  void Step(std::uint64_t n=1) {if(n>left)Fail(ForOfIdentityError::kWorkLimit);left-=n;}
  [[noreturn]] void Fail(ForOfIdentityError e) {witness.kind=e;throw witness;}
  void Require(bool ok,ForOfIdentityError e=ForOfIdentityError::kCorrespondence) {if(!ok)Fail(e);}
  SemanticBudget Remaining() const {return {memory.Available(),left};}
  template<class T> void Size(std::vector<T>& v,std::size_t n) {
    Require(n<=UINT32_MAX && n<=memory.Available()/sizeof(T),ForOfIdentityError::kResourceLimit);
    Step(n);memory.Retain(n*sizeof(T));v.resize(n);memory.Retain((v.capacity()-n)*sizeof(T));
  }
};
bool StepMethod(ForOfRole role) {
  return role==ForOfRole::kCachedNext || role==ForOfRole::kAdvanceCallee;
}
class Proof {
 public:
  Proof(const ValueProgram& graph,const PhasedValueInput& input,Quota& quota)
      :g(graph),in(input),q(quota),commits(&q.memory),keys(&q.memory),
       original_ops(&q.memory),instruction_ops(&q.memory),close(&q.memory),offsets(&q.memory),targets(&q.memory) {}
  void Index(const IteratorKeys& names,const CloseCompletionSummary& summary) {
    ports=summary.completion_ports.get();
    q.Require(g.phases.size()==g.blocks.size());
    q.Require(names.revision==g.revision && names.cfg_revision==g.cfg_revision);
    auto canonical=AnalyzeValueIdentities(g,q.Remaining());
    if(const auto* e=std::get_if<ValueSimplifyError>(&canonical))
      q.Fail(*e==ValueSimplifyError::kResourceLimit?ForOfIdentityError::kResourceLimit:
          *e==ValueSimplifyError::kWorkLimit?ForOfIdentityError::kWorkLimit:ForOfIdentityError::kIdentity);
    ids=std::get<ValueIdentities>(std::move(canonical));q.memory.Retain(ids.allocated_bytes);q.Step(ids.work);
    commits.resize(g.ops.size());keys.resize(g.ops.size());close.resize(g.ops.size());
    original_ops.resize(in.flow.nodes.size());instruction_ops.resize(in.flow.instructions.size());
    for(std::uint32_t o=0;o<g.ops.size();++o) {
      q.Step();const auto& op=g.ops[o];
      q.Require(op.block.value<g.phases.size());
      const auto n=g.phases[op.block.value].input;
      q.Require(n.value<original_ops.size());
      if(op.life==ValueLife::kLive){q.Require(!original_ops[n.value]);original_ops[n.value]=OpId{o};
        const auto site=g.origins[op.origin.value].site.value;q.Require(site<instruction_ops.size() && !instruction_ops[site]);instruction_ops[site]=OpId{o};}
    }
    for(std::uint32_t b=0;b<g.phases.size();++b) {
      q.Step();const auto& p=g.phases[b];
      if(p.phase==ExceptionPhase::kCommit && p.operation){q.Require(p.operation->value<commits.size() && !commits[p.operation->value]);commits[p.operation->value]=WorkBlockId{b};}
    }
    for(const auto& key:names.uses){q.Step();q.Require(key.operation.value<keys.size() && key.origin<names.origins.size());keys[key.operation.value]=names.origins[key.origin].key;}
    for(const auto& r:summary.regions)for(const auto& member:r.members) {
      q.Step();q.Require(member.node.value<original_ops.size());
      if(const auto op=original_ops[member.node.value]) {
        if(close[op->value] && close[op->value]!=r.protocol) {
          q.Step(2*(1+std::bit_width(ports?ports->members.size():0)));
          q.Require(ports && CompletionPortOwns(*ports,member.node,*close[op->value]) &&
              CompletionPortOwns(*ports,member.node,r.protocol));
          close[op->value]=std::min(*close[op->value],r.protocol);
        } else close[op->value]=r.protocol;
      }
    }
    offsets.resize(g.blocks.size()+1);
    targets.resize(g.edges.size());
    for(const auto& e:g.edges){q.Step();q.Require(e.source.value<g.blocks.size() && e.target.value<g.blocks.size());++offsets[e.source.value+1];}
    for(std::size_t i=1;i<offsets.size();++i){q.Step();offsets[i]+=offsets[i-1];}
    auto cursor=std::pmr::vector<std::uint32_t>(offsets,&q.memory);
    for(const auto& e:g.edges){q.Step();targets[cursor[e.source.value]++]={e.target.value};}
    auto dominated=BuildDominators({offsets,targets},{},{q.memory.Available(),q.left});
    if(const auto* e=std::get_if<DominatorError>(&dominated))q.Fail(*e==DominatorError::kResourceLimit?ForOfIdentityError::kResourceLimit:*e==DominatorError::kWorkLimit?ForOfIdentityError::kWorkLimit:ForOfIdentityError::kCorrespondence);
    dom=std::get<DominatorTree>(std::move(dominated));q.memory.Retain(dom.work.allocated_bytes);q.Step(dom.work.steps);
  }
  ValueId Canon(ValueId v) {q.Require(v.value<ids.canonical.size());return ids.canonical[v.value];}
  std::optional<ValueId> ReadOperand(OpId o,OperandRole role) {
    const auto& op=g.ops[o.value];std::optional<ValueId> result;
    for(std::uint32_t u=0;u<op.use_count;++u){q.Step();const auto& use=g.uses[op.first_use.value+u];if(use.role!=role)continue;
      q.Require(!result);if(const auto* v=std::get_if<ValueId>(&use.operand))result=*v;
    }return result;
  }
  std::optional<ValueId> Operand(OpId o,OperandRole role) {
    const auto value=ReadOperand(o,role);
    return value ? std::optional{Canon(*value)} : std::nullopt;
  }
  ValueId Result(OpId o) {q.witness.operation=o;q.Require(g.ops[o.value].result.has_value(),ForOfIdentityError::kIdentity);return Canon(*g.ops[o.value].result);}
  OpId Original(ExceptionNodeId n) {
    q.Require(n.value<in.flow.nodes.size());
    // Entry evidence may identify the Commit of a decision. Resolve by the
    // immutable instruction identity; never choose a neighbouring PC.
    const auto instruction=in.flow.nodes[n.value].instruction;
    q.Require(instruction.value<instruction_ops.size() && instruction_ops[instruction.value]);
    return *instruction_ops[instruction.value];
  }
  WorkBlockId Commit(OpId o) {q.witness.operation=o;q.Require(commits[o.value].has_value(),ForOfIdentityError::kExceptionCorrespondence);return *commits[o.value];}
  bool Dominates(WorkBlockId a,WorkBlockId b) {q.Step();return dom.Dominates({a.value},{b.value});}
  bool Before(OpId a,OpId b) {return Dominates(Commit(a),g.ops[b.value].block);}
  void Mark(ForOfIdentityIndex& plan,OpId o,IteratorProtocolId p,ForOfRole role) {
    auto& m=plan.operations[o.value];q.Require(!m || *m==ForOfMember{p,role},ForOfIdentityError::kIdentity);m=ForOfMember{p,role};
  }
  void Build(ForOfIdentityIndex& plan,const IteratorProtocolScan& scan,const CloseCompletionSummary& summary) {
    const auto& iterations=summary.iterations;
    q.Require(iterations.size()==scan.candidates.size());
    q.Size(plan.loops,scan.candidates.size());q.Size(plan.operations,g.ops.size());q.Size(plan.values,g.values.size());q.Size(plan.uses,g.uses.size());
    std::pmr::vector<std::optional<std::uint32_t>> nexts(g.values.size(),{},&q.memory),results(g.values.size(),{},&q.memory);
    std::pmr::vector<std::optional<OpId>> calls(scan.candidates.size(),{},&q.memory),checks(scan.candidates.size(),{},&q.memory),done(scan.candidates.size(),{},&q.memory);
    for(const auto& c:scan.candidates) {
      q.Step();q.witness.acquisition=c.acquisition.operation;
      q.Require(c.id.value<plan.loops.size() && c.next,ForOfIdentityError::kCachedNext);
      q.Require(Canon(c.iterator)==Result(c.acquisition.operation),ForOfIdentityError::kIdentity);
      q.Require(Operand(*c.next,OperandRole::kBase)==Canon(c.iterator) && Before(c.acquisition.operation,*c.next),ForOfIdentityError::kCachedNext);
      const auto n=Result(*c.next);q.Require(!nexts[n.value],ForOfIdentityError::kIdentity);nexts[n.value]=c.id.value;
    }
    for(const auto& mixed:summary.mixed_advances) {
      q.Step();const auto p=mixed.protocol.value;
      q.Require(p<calls.size() && !calls[p]);
      const auto& c=scan.candidates[p];
      const auto advance=mixed.call.operation;
      q.witness.acquisition=c.acquisition.operation;q.witness.operation=advance;
      q.Require(mixed.sources==AdvanceCalleeSources::kProtocolReads &&
          advance.value<g.ops.size() && c.next==mixed.cached_next &&
          mixed.callee.value<g.values.size() && mixed.receiver.value<g.values.size(),ForOfIdentityError::kIdentity);
      const auto& op=g.ops[advance.value];
      const auto* invoke=std::get_if<ValueInvoke>(&op.operation);
      q.Require(op.life==ValueLife::kLive && invoke && invoke->receiver==InvokeReceiver::kExplicit &&
          invoke->form==CallArgumentForm::kRegisters && invoke->arguments==0 &&
          g.phases[op.block.value].input==mixed.call.before && Before(mixed.cached_next,advance) &&
          ReadOperand(advance,OperandRole::kCallee)==mixed.callee &&
          ReadOperand(advance,OperandRole::kReceiver)==mixed.receiver && Canon(mixed.receiver)==Canon(c.iterator),
          ForOfIdentityError::kIdentity);
      calls[p]=advance;
      plan.loops[p].advance_callee=mixed.callee;
    }
    for(std::uint32_t o=0;o<g.ops.size();++o) {
      q.Step();const auto& op=g.ops[o];if(op.life!=ValueLife::kLive || !std::holds_alternative<ValueInvoke>(op.operation))continue;
      const auto callee=Operand({o},OperandRole::kCallee);if(!callee || !nexts[callee->value])continue;
      const auto p=*nexts[callee->value];const auto& c=scan.candidates[p];q.witness.acquisition=c.acquisition.operation;q.witness.operation=OpId{o};
      q.Require(!calls[p],ForOfIdentityError::kAdvance);q.Require(std::get<ValueInvoke>(op.operation).arguments==0 &&
          Operand({o},OperandRole::kReceiver)==Canon(c.iterator),ForOfIdentityError::kIdentity);
      q.Require(Before(*c.next,{o}),ForOfIdentityError::kCachedNext);calls[p]=OpId{o};
    }
    for (const auto& candidate : scan.candidates) {
      q.Step(); const auto p = candidate.id.value;
      q.witness.acquisition = candidate.acquisition.operation;
      q.Require(calls[p].has_value(), ForOfIdentityError::kAdvance);
      const auto* acquisition = std::get_if<ValueIteratorAcquire>(&g.ops[candidate.acquisition.operation.value].operation);
      q.Require(acquisition, ForOfIdentityError::kAcquisitionSemantics);
      const auto await = iterations[p].await;
      q.Require(await.has_value() == (acquisition->mode == IteratorMode::kAsync), ForOfIdentityError::kAdvance);
      auto result = *calls[p];
      if (await) {
        result = Original(*await);
        q.Require(std::holds_alternative<ValueAwait>(g.ops[result.value].operation) &&
            g.phases[g.ops[result.value].block.value].input == *await &&
            Operand(result, OperandRole::kInput) == Result(*calls[p]) && Before(*calls[p], result),
            ForOfIdentityError::kAdvance);
        plan.loops[p].await = result;
      }
      auto& entry = results[Result(result).value];
      q.Require(!entry, ForOfIdentityError::kIdentity);
      entry = p;
    }
    for(std::uint32_t o=0;o<g.ops.size();++o) {
      q.Step();const auto& op=g.ops[o];if(op.life!=ValueLife::kLive)continue;
      if(std::holds_alternative<ValueObjectCheck>(op.operation)) {
        const auto input=Operand({o},OperandRole::kGuardValue);if(input && results[input->value]) {
          const auto p=*results[input->value];q.Require(!checks[p],ForOfIdentityError::kObjectCheck);checks[p]=OpId{o};
        }
      }
      if(keys[o]==IteratorKey::kDone) {
        const auto base=Operand({o},OperandRole::kBase);if(base && results[base->value]) {
          const auto p=*results[base->value];q.Require(!done[p],ForOfIdentityError::kDone);done[p]=OpId{o};
        }
      }
    }
    std::pmr::vector<std::optional<WorkBlockId>> phases(in.flow.nodes.size(),{},&q.memory);
    for(std::uint32_t b=0;b<g.phases.size();++b){q.Step();const auto n=g.phases[b].input;q.Require(n.value<phases.size() && !phases[n.value]);phases[n.value]=WorkBlockId{b};}
    for(const auto& c:scan.candidates) {
      q.Step();const auto p=c.id.value;q.witness.acquisition=c.acquisition.operation;
      q.Require(calls[p] && checks[p] && done[p],ForOfIdentityError::kObjectCheck);
      const auto& b=iterations[p];
      q.Require(b.value.has_value(),ForOfIdentityError::kValueOrder);
      const auto advance=Original(b.advance),decision=Original(b.exhausted.source),value=Original(*b.value);
      const auto await = plan.loops[p].await;
      const auto result = await.value_or(advance);
      q.Require(advance==*calls[p] && keys[value.value]==IteratorKey::kValue && Operand(value,OperandRole::kBase)==Result(result),ForOfIdentityError::kIdentity);
      q.Require(Before(result,*checks[p]) && Before(*checks[p],*done[p]),ForOfIdentityError::kObjectCheck);
      q.Require(Before(*done[p],decision) && Before(decision,value),ForOfIdentityError::kDone);
      q.Require(b.success.value<phases.size() && phases[b.success.value] &&
          Dominates(*phases[b.success.value],g.ops[value.value].block),ForOfIdentityError::kValueOrder);
      const auto advance_callee=plan.loops[p].advance_callee;
      plan.loops[p]={c.id,c.acquisition.operation,*c.next,advance,*checks[p],*done[p],decision,value,
        Canon(c.iterator),Result(*c.next),Result(result),Result(value),b.exhausted,b.success,b.loop_header,advance_callee,await};
      const auto& l=plan.loops[p];
      for(const auto [o,role]:{std::pair{l.acquisition,ForOfRole::kAcquisition},{l.next,ForOfRole::kCachedNext},{l.advance,ForOfRole::kAdvance},
          {l.check,ForOfRole::kObjectCheck},{l.done,ForOfRole::kDone},{l.decision,ForOfRole::kDecision},{l.value,ForOfRole::kValue}})Mark(plan,o,c.id,role);
      const auto mark_value = [&](ValueId v, ForOfRole role) {
        q.Require(!plan.values[v.value],ForOfIdentityError::kIdentity);plan.values[v.value]=ForOfMember{c.id,role};
      };
      mark_value(l.iterator, ForOfRole::kAcquisition);
      mark_value(l.cached_next, ForOfRole::kCachedNext);
      mark_value(Result(advance), ForOfRole::kAdvance);
      if (await) {
        Mark(plan, *await, c.id, ForOfRole::kAdvanceAwait);
        mark_value(l.result, ForOfRole::kAdvanceAwait);
      }
    }
    if(!summary.mixed_advances.empty()) ClaimMixedMethod(plan,summary);
    // Close facts come from the original phase analysis. Body ops stay absent.
    for(std::uint32_t o=0;o<close.size();++o){q.Step();if(close[o])Mark(plan,{o},*close[o],ForOfRole::kClose);}
    for(std::uint32_t v=0;v<g.values.size();++v) {
      q.Step();const auto& member=plan.values[Canon({v}).value];
      if(!member)continue;
      q.Require(!plan.values[v] || plan.values[v]==member,ForOfIdentityError::kIdentity);
      plan.values[v]=member;
    }
    for(std::uint32_t o=0;o<g.ops.size();++o){q.Step();const auto& op=g.ops[o];if(op.life!=ValueLife::kLive)continue;
      if(!plan.operations[o] && std::holds_alternative<ValueCopy>(op.operation) && op.result && plan.values[op.result->value])Mark(plan,{o},plan.values[op.result->value]->protocol,ForOfRole::kTransport);
    }
    for(std::uint32_t u=0;u<g.uses.size();++u) {
      q.Step();const auto& use=g.uses[u];if(use.life!=ValueLife::kLive)continue;
      const auto* value=std::get_if<ValueId>(&use.operand);if(!value || !plan.values[value->value])continue;
      q.witness.use=UseId{u};q.witness.value=*value;const auto member=*plan.values[value->value];
      if(const auto* phi=std::get_if<ValueId>(&use.owner)) {
        q.witness.operation.reset();
        const auto& target=plan.values[phi->value];
        q.Require(target && target->protocol==member.protocol && (target->role==member.role ||
            (StepMethod(member.role) && target->role==ForOfRole::kAdvanceCallee)),ForOfIdentityError::kEscape);
      }
      else {
        const auto owner=std::get<OpId>(use.owner);q.witness.operation=owner;
        bool supported=plan.operations[owner.value] && plan.operations[owner.value]->protocol==member.protocol;
        if(!supported && ports && plan.operations[owner.value] && plan.operations[owner.value]->role==ForOfRole::kClose) {
          q.Step(1+std::bit_width(ports->members.size()));
          supported=CompletionPortOwns(*ports,g.phases[g.ops[owner.value].block.value].input,member.protocol);
        }
        // Another close restoring this iterator only transports it. The copy's
        // value keeps this protocol's membership, so its own uses are checked.
        if(!supported && plan.operations[owner.value] && plan.operations[owner.value]->role==ForOfRole::kClose)
          supported=std::holds_alternative<ValueCopy>(g.ops[owner.value].operation);
        q.Require(supported,ForOfIdentityError::kEscape);
        const auto role=plan.operations[owner.value]->role;
        const auto result_role = plan.loops[member.protocol.value].await
            ? ForOfRole::kAdvanceAwait : ForOfRole::kAdvance;
        q.Require(role==ForOfRole::kTransport || role==ForOfRole::kClose ||
          (member.role==ForOfRole::kAcquisition && ((role==ForOfRole::kCachedNext && use.role==OperandRole::kBase)||(role==ForOfRole::kAdvance && use.role==OperandRole::kReceiver))) ||
          (StepMethod(member.role) && role==ForOfRole::kAdvance && use.role==OperandRole::kCallee) ||
          (member.role==ForOfRole::kAdvance && role==ForOfRole::kAdvanceAwait && use.role==OperandRole::kInput) ||
          (member.role==result_role && ((role==ForOfRole::kObjectCheck && use.role==OperandRole::kGuardValue)||((role==ForOfRole::kDone || role==ForOfRole::kValue)&&use.role==OperandRole::kBase))),ForOfIdentityError::kEscape);
      }
      plan.uses[u]=member;
    }
    plan.canonical = std::move(ids.canonical);
  }
 private:
  void ClaimMixedMethod(ForOfIdentityIndex& plan,const CloseCompletionSummary& summary) {
    q.Step(2*g.values.size()+g.uses.size()+g.ops.size());
    std::pmr::vector<std::optional<UseId>> first(g.values.size(),{},&q.memory), next(g.uses.size(),{},&q.memory);
    std::pmr::vector<std::optional<IteratorProtocolId>> reads(g.ops.size(),{},&q.memory), seen(g.values.size(),{},&q.memory);
    for(std::uint32_t u=0;u<g.uses.size();++u) {
      q.Step();const auto& use=g.uses[u];
      if(use.life!=ValueLife::kLive)continue;
      if(const auto* phi=std::get_if<ValueId>(&use.owner)) {
        next[u]=first[phi->value];first[phi->value]=UseId{u};
      }
    }
    for(const auto& region:summary.regions) {
      q.Step();
      if(region.boundary && region.boundary->advance_callee) {
        q.Require(region.read.value<reads.size() && region.protocol.value<plan.loops.size());
        const auto& loop=plan.loops[region.protocol.value];
        q.Require(loop.advance_callee && g.phases[g.ops[loop.advance.value].block.value].input==region.boundary->advance_callee &&
            region.boundary->private_state==CloseProofState::kVerified);
        auto& read=reads[region.read.value];
        q.Require(!read || read==region.protocol,ForOfIdentityError::kIdentity);
        read=region.protocol;
      }
    }
    std::pmr::vector<ValueId> pending(&q.memory), transports(&q.memory);
    for(const auto& mixed:summary.mixed_advances) {
      q.Step();const auto protocol=mixed.protocol;
      pending.clear();
      const auto add=[&](ValueId value) {
        q.Step();auto& assigned=seen[value.value];
        q.Require(!assigned || assigned==protocol,ForOfIdentityError::kIdentity);
        if(!assigned){assigned=protocol;pending.push_back(value);}
      };
      add(mixed.callee);
      bool cached=false,closed=false;
      // Only definitions that actually feed the advance are protocol values.
      // The shared use census still rejects an ordinary observation of one.
      for(std::size_t i=0;i<pending.size();++i) {
        q.Step();const auto value=pending[i];const auto& def=g.values[value.value].origin;
        q.witness.value=value;
        const auto kind=Canon(value)==plan.loops[protocol.value].cached_next
            ? ForOfRole::kCachedNext : ForOfRole::kAdvanceCallee;
        const auto member=ForOfMember{protocol,kind};
        q.Require(!plan.values[value.value] || plan.values[value.value]==member,ForOfIdentityError::kEscape);
        plan.values[value.value]=member;
        if(const auto* result=std::get_if<OpResult>(&def)) {
          if(result->op==mixed.cached_next){cached=true;continue;}
          if(reads[result->op.value]==protocol){closed=true;continue;}
          const auto& op=g.ops[result->op.value];
          q.Require(std::holds_alternative<ValueCopy>(op.operation) && CanErasePureOp(op) && op.use_count==1,ForOfIdentityError::kIdentity);
          const auto& input=g.uses[op.first_use.value];
          const auto* from=std::get_if<ValueId>(&input.operand);
          q.Require(input.role==OperandRole::kInput && input.life==ValueLife::kLive && from,ForOfIdentityError::kIdentity);
          add(*from);
          continue;
        }
        q.Require(std::holds_alternative<PhiDefinition>(def) && first[value.value],ForOfIdentityError::kIdentity);
        for(auto arm=first[value.value];arm;arm=next[arm->value]) {
          const auto* from=std::get_if<ValueId>(&g.uses[arm->value].operand);
          q.Require(from,ForOfIdentityError::kIdentity);add(*from);
        }
      }
      q.Require(cached && closed,ForOfIdentityError::kIdentity);
      q.Step(pending.size());
      transports.insert(transports.end(),pending.begin(),pending.end());
    }
    // Register reuse can also carry a method into a close-only join that
    // never reaches the step. Follow those SSA transports to their sinks.
    // This assigns use ownership, not additional roots for the invocation.
    for(std::size_t i=0;i<transports.size();++i) {
      q.Step();const auto value=transports[i];const auto protocol=plan.values[value.value]->protocol;
      for(auto u=g.values[value.value].first_use;u;u=g.uses[u->value].next) {
        q.Step();const auto& use=g.uses[u->value];
        if(use.life!=ValueLife::kLive)continue;
        std::optional<ValueId> output;
        if(const auto* phi=std::get_if<ValueId>(&use.owner))output=*phi;
        else {
          const auto& op=g.ops[std::get<OpId>(use.owner).value];
          if(use.role==OperandRole::kInput && std::holds_alternative<ValueCopy>(op.operation) &&
              CanErasePureOp(op))output=op.result;
        }
        if(!output || plan.values[output->value])continue;
        const auto role=Canon(*output)==plan.loops[protocol.value].cached_next
            ? ForOfRole::kCachedNext : ForOfRole::kAdvanceCallee;
        plan.values[output->value]=ForOfMember{protocol,role};
        transports.push_back(*output);
      }
    }
  }
  const ValueProgram& g;const PhasedValueInput& in;Quota& q;
  const CompletionPorts* ports=nullptr;
  ValueIdentities ids;DominatorTree dom;
  std::pmr::vector<std::optional<WorkBlockId>> commits;
  std::pmr::vector<std::optional<IteratorKey>> keys;
  std::pmr::vector<std::optional<OpId>> original_ops, instruction_ops;
  std::pmr::vector<std::optional<IteratorProtocolId>> close;
  std::pmr::vector<std::uint32_t> offsets;
  std::pmr::vector<BlockId> targets;
};
ForOfIdentityIndex BuildValueIndex(const ValueProgram& graph,const PhasedValueInput& input,
    const IteratorKeys& keys,const IteratorProtocolScan& scan,const CloseCompletionSummary& summary,Quota& q) {
  q.Require(scan.method==keys.method && summary.method==keys.method &&
      scan.revision==graph.revision && summary.revision==graph.revision &&
      scan.cfg_revision==graph.cfg_revision && summary.cfg_revision==graph.cfg_revision);
  ForOfIdentityIndex result{graph.revision,graph.cfg_revision};
  Proof proof(graph,input,q);proof.Index(keys,summary);proof.Build(result,scan,summary);
  result.allocated_bytes=result.loops.capacity()*sizeof(ForOfLoop)+
      (result.operations.capacity()+result.values.capacity()+result.uses.capacity())*sizeof(std::optional<ForOfMember>)+
      result.canonical.capacity()*sizeof(ValueId);
  result.peak_bytes=q.memory.Peak();result.work=q.initial-q.left;return result;
}
}
std::variant<ForOfIdentityIndex,ForOfIdentityFailure> IndexOriginalForOfValues(const ValueProgram& graph,
    const PhasedValueInput& input,const IteratorKeys& keys,const IteratorProtocolScan& scan,
    const CloseCompletionSummary& summary,SemanticBudget budget) {
  try {
    Quota q(budget);
    return BuildValueIndex(graph,input,keys,scan,summary,q);
  } catch(const ForOfIdentityFailure& f){return f;}
    catch(const std::bad_alloc&){return ForOfIdentityFailure{ForOfIdentityError::kResourceLimit};}
    catch(const std::length_error&){return ForOfIdentityFailure{ForOfIdentityError::kResourceLimit};}
}
std::variant<ForOfIdentityIndex,ForOfIdentityFailure> IndexForOfIdentities(const abc::MethodBody& body,const analysis::ValueProgram& graph,
    const analysis::PhasedValueInput& input,const ExceptionPlan& regions,const ExceptionControl& control,
    const VerifiedProtocolRegionOwnership& ownership,SourceContract contract,analysis::SemanticBudget budget) {
  try {
    Quota q(budget);
    if(IterationAcquisition(contract)!=IterationAcquisitionSemantics::kStandardV1)return ForOfIdentityFailure{ForOfIdentityError::kAcquisitionSemantics};
    q.Require(contract==ownership.Contract());
    auto checked=VerifyExceptionControl(body,graph,input,regions,control,q.Remaining(),&ownership);
    if(const auto* e=std::get_if<ExceptionControlError>(&checked))q.Fail(*e==ExceptionControlError::kResourceLimit?ForOfIdentityError::kResourceLimit:*e==ExceptionControlError::kWorkLimit?ForOfIdentityError::kWorkLimit:ForOfIdentityError::kCorrespondence);
    q.Step(std::get<std::uint64_t>(checked));
    // Independent ownership verification sealed these phase boundaries against
    // the same original input. Reuse them even for an iteration with no close.
    return BuildValueIndex(graph,input,ownership.Keys(),ownership.Scan(),ownership.Summary(),q);
  } catch(const ForOfIdentityFailure& f){return f;}
    catch(const std::bad_alloc&){return ForOfIdentityFailure{ForOfIdentityError::kResourceLimit};}
    catch(const std::length_error&){return ForOfIdentityFailure{ForOfIdentityError::kResourceLimit};}
}
std::variant<std::uint64_t,ForOfIdentityFailure> VerifyForOfIdentityIndex(const abc::MethodBody& body,const analysis::ValueProgram& graph,
    const analysis::PhasedValueInput& input,const ExceptionPlan& regions,const ExceptionControl& control,
    const VerifiedProtocolRegionOwnership& owner,SourceContract contract,const ForOfIdentityIndex& plan,analysis::SemanticBudget budget) {
  auto built=IndexForOfIdentities(body,graph,input,regions,control,owner,contract,budget);
  if(const auto* f=std::get_if<ForOfIdentityFailure>(&built))return *f;
  const auto& expected=std::get<ForOfIdentityIndex>(built);
  const auto comparisons=std::uint64_t{expected.loops.size()}+expected.operations.size()+expected.values.size()+expected.uses.size()+expected.canonical.size()+1;
  if(comparisons>budget.work-expected.work)return ForOfIdentityFailure{ForOfIdentityError::kWorkLimit};
  if(plan.revision!=graph.revision || plan.cfg_revision!=graph.cfg_revision || plan.loops!=expected.loops ||
      plan.operations!=expected.operations || plan.values!=expected.values || plan.uses!=expected.uses ||
      plan.canonical!=expected.canonical)return ForOfIdentityFailure{ForOfIdentityError::kCorrespondence};
  return expected.work+comparisons;
}
}  // namespace abcd::source
