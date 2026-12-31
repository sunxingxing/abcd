// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/method_analysis_context.h"
#include "default_body.h"
#include "evaluation_plan.h"
#include "recovery_scratch.h"
#include "../analysis/value_flow.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
namespace {
using namespace analysis;
using Error=DefaultBodyError;
void Require(bool ok,Error e=Error::kProof){if(!ok)throw e;}
ValueProgram Clone(const ValueProgram& g){
  Require(g.phases.empty(),Error::kShape);ValueProgram b;b.arguments=g.arguments;b.revision=g.revision;b.cfg_revision=g.cfg_revision;
  b.blocks = g.blocks;b.edges = g.edges;b.ops = g.ops;b.values = g.values;b.uses = g.uses;b.origins = g.origins;
  b.exceptional_exits = g.exceptional_exits;b.input.sites = g.input.sites;b.input.values = g.input.values;return b;
}
void CheckFailure(const CellParameterDefaultFailure& f){
  if(f.kind==CellParameterDefaultError::kResourceLimit)throw Error::kResourceLimit;
  if(f.kind==CellParameterDefaultError::kWorkLimit)throw Error::kWorkLimit;
  throw Error::kProof;
}
DefaultInitializer SignatureInitializer(const ValueProgram& graph, const CellParameterDefault& d) {
  const auto op=d.Initializer();
  if(const auto* literal=std::get_if<CellParameterLiteral>(&d.source)) {
    if(const auto* use=std::get_if<UseId>(&literal->value))
      return {d.parameter,graph.uses[use->value].operand,op,{},{}};
    if (const auto* folded = std::get_if<ValueOperand>(&literal->value))
      return {d.parameter, *folded, op, {}, {}};
    return {d.parameter,SpecialValue::kUndefined,op,std::get<abc::PoolIndex>(literal->value),{}};
  }
  const auto* allocation=std::get_if<CellParameterAllocation>(&d.source);
  return {d.parameter,*graph.ops[op.value].result,op,{},allocation?std::optional{allocation->kind}:std::nullopt};
}
bool SameOperand(const ValueOperand& a,const ValueOperand& b) {
  if(a.index()!=b.index())return false;
  return std::visit([&](const auto& x) {
    using T=std::decay_t<decltype(x)>;
    const auto& y=std::get<T>(b);
    if constexpr(std::is_same_v<T,SpecialValue>)return x==y;
    else return x.value==y.value;
  },a);
}
// IDs of operations/values/origins remain stable. Unreachable pure arm blocks
// become tombstones in the preceding block's arena; they acquire no execution.
// A value escaping a deleted arm is a proof failure, never a discarded phi.
ValueProgram Residual(const ValueProgram& g,const CellParameterDefaultProof& proof,
    std::vector<DefaultOpPlacement>& placements){
  std::vector<std::optional<std::uint32_t>> moved;std::vector<std::optional<EdgeId>> selected;
  std::vector<OpId> queue;std::vector<std::uint8_t> reachable;std::vector<WorkBlockId> blocks,work;
  std::vector<std::optional<EdgeId>> edges;std::vector<std::optional<UseId>> last;
  moved.resize(g.ops.size());selected.resize(g.blocks.size());queue.reserve(g.ops.size());
  const auto mark=[&](OpId op,std::uint32_t p){Require(op.value<moved.size());if(!moved[op.value]){moved[op.value]=p;queue.push_back(op);}else Require(*moved[op.value]==p);};
  for(const auto& d:proof.Defaults()){
    for(auto op:{d.test,d.comparison,d.branch,d.Initializer(),d.fallback_store})mark(op,d.parameter);
    if(const auto* source=std::get_if<CellParameterCapture>(&d.source))mark(source->guard,d.parameter);
    const auto* literal = std::get_if<CellParameterLiteral>(&d.source);
    const bool folded = literal && std::holds_alternative<ValueOperand>(literal->value);
    // The folded value now initializes the formal. Only the provided path
    // remains in the body; removed computations must be pure and unobserved.
    selected[g.ops[d.branch.value].block.value] = folded ? d.provided : d.missing;
  }
  for(std::size_t i=0;i<queue.size();++i){const auto id=queue[i];const auto& op=g.ops[id.value];if(!op.result)continue;
    auto use=g.values[op.result->value].first_use;
    while(use){const auto& u=g.uses[use->value];const auto* owner=std::get_if<OpId>(&u.owner);Require(owner);
      if(!moved[owner->value]){Require(std::holds_alternative<ValueCopy>(g.ops[owner->value].operation));mark(*owner,*moved[id.value]);}use=u.next;}
  }
  reachable.resize(g.blocks.size());blocks.resize(g.blocks.size());work.reserve(g.blocks.size());edges.resize(g.edges.size());
  reachable[0]=1;work.push_back({0});
  for(std::size_t i=0;i<work.size();++i){const auto id=work[i];const auto& b=g.blocks[id.value];
    for(std::uint32_t j=0;j<b.edge_count;++j){const EdgeId edge{b.first_edge.value+j};if(selected[id.value]&&*selected[id.value]!=edge)continue;
      const auto target=g.edges[edge.value].target;if(!reachable[target.value]){reachable[target.value]=1;work.push_back(target);}}
  }
  auto body=Clone(g);body.blocks.clear();body.edges.clear();body.exceptional_exits.clear();
  for(std::uint32_t i=0;i<g.blocks.size();++i){const auto& b=g.blocks[i];
    if(reachable[i]){blocks[i]={static_cast<std::uint32_t>(body.blocks.size())};body.blocks.push_back(b);body.blocks.back().first_edge={static_cast<std::uint32_t>(body.edges.size())};body.blocks.back().edge_count=0;
      for(std::uint32_t j=0;j<b.edge_count;++j){const EdgeId id{b.first_edge.value+j};if(selected[i]&&*selected[i]!=id)continue;
        edges[id.value]=EdgeId{static_cast<std::uint32_t>(body.edges.size())};auto e=g.edges[id.value];e.source=blocks[i];e.successor=body.blocks.back().edge_count++;if(selected[i])e.kind=FlowEdgeKind::kFallthrough;body.edges.push_back(e);}
    }else{Require(!body.blocks.empty(),Error::kFlow);blocks[i]={static_cast<std::uint32_t>(body.blocks.size()-1)};body.blocks.back().op_count+=b.op_count;}
  }
  for(auto& e:body.edges){e.target=blocks[e.target.value];}
  placements.reserve(g.ops.size());
  for(std::uint32_t i=0;i<g.ops.size();++i){auto& op=body.ops[i];const bool dead=!reachable[op.block.value];
    op.block=blocks[op.block.value];op.order=i-body.blocks[op.block.value].first_op.value;
    if(dead&&!moved[i]){Require(op.normal==LanguageEffect::kNone&&op.before_throw==LanguageEffect::kNone&&op.exceptional==ExceptionalCompletion::kImpossible,Error::kFlow);
      // A site removed before projection already carries its own reason.
      // In particular unreachable input must retain its original source PC.
      if (op.life == ValueLife::kLive) body.origins[op.origin.value].disposition=OriginDisposition::kElidedPure;}
    if(moved[i])placements.push_back({{i},*moved[i]});
    if(dead||moved[i]){op.life=ValueLife::kRemoved;if(op.result)body.values[op.result->value].life=ValueLife::kRemoved;
      op.operation=ValueNop{};op.normal=LanguageEffect::kNone;op.before_throw=LanguageEffect::kNone;op.exceptional=ExceptionalCompletion::kImpossible;op.exception_cause=ExceptionCause::kUnclassified;}
  }
  for(auto& v:body.values){v.first_use.reset();if(auto* p=std::get_if<PhiDefinition>(&v.origin)){if(!reachable[p->block.value])v.life=ValueLife::kRemoved;p->block=blocks[p->block.value];}}
  last.resize(body.values.size());
  for(std::uint32_t i=0;i<body.uses.size();++i){auto& u=body.uses[i];u.previous.reset();u.next.reset();
    const bool gone=std::holds_alternative<OpId>(u.owner)?body.ops[std::get<OpId>(u.owner).value].life!=ValueLife::kLive:body.values[std::get<ValueId>(u.owner).value].life!=ValueLife::kLive;
    if(gone)u.life=ValueLife::kRemoved;if(u.life!=ValueLife::kLive)continue;
    if(u.incoming)if(auto* e=std::get_if<EdgeId>(&*u.incoming)){Require(edges[e->value].has_value(),Error::kFlow);*e=*edges[e->value];}
    if(const auto* v=std::get_if<ValueId>(&u.operand)){Require(body.values[v->value].life==ValueLife::kLive,Error::kFlow);u.previous=last[v->value];if(u.previous)body.uses[u.previous->value].next=UseId{i};else body.values[v->value].first_use=UseId{i};last[v->value]=UseId{i};}
  }
  for(const auto& e:g.exceptional_exits){if(body.ops[e.op.value].life==ValueLife::kLive)body.exceptional_exits.push_back(e);}
  for(auto& site:body.input.sites){if(site&&body.ops[site->value].life!=ValueLife::kLive)site.reset();}
  body.input.values.clear();Require(g.revision.value<UINT64_MAX&&g.cfg_revision.value<UINT64_MAX,Error::kRevision);++body.revision.value;++body.cfg_revision.value;
  auto flow=VerifyValueFlow(body);if(!std::holds_alternative<ValueFlowProof>(flow)){const auto error=std::get<ValueAvailabilityError>(flow);throw error==ValueAvailabilityError::kResourceLimit?Error::kResourceLimit:error==ValueAvailabilityError::kWorkLimit?Error::kWorkLimit:Error::kFlow;}
  return body;
}
}
std::variant<DefaultBody,DefaultBodyError> DefaultBody::BuildCellParameter(const analysis::ValueProgram& g,
    const analysis::ValueEnvironments& env,const CellPlan& cells,const ParameterPlan& parameters,
    std::uint32_t length,const DefaultCaptureBindings* body_bindings,
    std::optional<RetainedCellParameterDefault>* retained){
  try{
    auto result=CellParameterDefaultProof::Build(g,env,cells,parameters,length,
        body_bindings ? retained : nullptr);

    if(const auto* e=std::get_if<CellParameterDefaultFailure>(&result))CheckFailure(*e);
    auto proof=std::get<CellParameterDefaultProof>(std::move(result));
    const auto independent=VerifyCellParameterDefaults(g,env,cells,parameters,length,proof.Defaults());
    if(const auto* e=std::get_if<CellParameterDefaultFailure>(&independent))CheckFailure(*e);
    if (body_bindings) Require(body_bindings->cells.revision == g.revision &&
        body_bindings->cells.cfg_revision == g.cfg_revision, Error::kRevision);
    if (body_bindings) for (const auto& entry : proof.Defaults()) {
      const auto* closure = std::get_if<CellParameterFunction>(&entry.source);
      if (!closure) continue;
      const auto functions = body_bindings->functions;
      const auto& capture_cells = body_bindings->cells.cells;
      const auto binding = std::ranges::lower_bound(functions, closure->creation, {}, &FunctionBinding::creation);
      Require(binding != functions.end() && binding->creation == closure->creation &&
          binding->property == kNoLiteralProperty, Error::kProof);
      const bool captures_body = std::ranges::any_of(binding->captures, [&](auto cell) {
        Require(cell.value < capture_cells.size(), Error::kProof);
        return std::holds_alternative<AllocatedCell>(capture_cells[cell.value].storage);
      });
      if (!captures_body) continue;
      // The original closure sees the allocated cell, which the source tree
      // declares in the body. Preserve the conditional creation and capture
      // there. The checked undefined test supplies the inert arity default.
      auto marker = MakeLengthMarker(g, static_cast<std::uint32_t>(parameters.formals.size()), length);
      return marker;
    }
    // Build once per owner, never once per child or captured variable. The
    // residual's environment IDs are a different namespace after projection.
    // Release planner scratch before the two retained graph copies are allocated.
    std::optional<ValueEnvironments> creation_environments;std::vector<OpId> creation_allocations;
    const bool has_creations=std::any_of(proof.Defaults().begin(),proof.Defaults().end(),[&](const auto& d){return std::holds_alternative<CellParameterFunction>(d.source);});
    if(has_creations) {
      auto built=BuildValueEnvironments(g);
      if(const auto* error=std::get_if<ValueEnvironmentError>(&built))
        throw *error==ValueEnvironmentError::kResourceLimit?Error::kResourceLimit:*error==ValueEnvironmentError::kWorkLimit?Error::kWorkLimit:Error::kProof;
      creation_environments.emplace(std::get<ValueEnvironments>(std::move(built)));
      creation_allocations.resize(creation_environments->flow.environments.Size());
      for(const auto& allocation:creation_environments->flow.allocations){creation_allocations[allocation.environment.value]={allocation.instruction};}
    }

    auto original_copy=Clone(g);
    auto original=std::make_shared<ValueProgram>(std::move(original_copy));
    std::vector<DefaultOpPlacement> operations;
    auto residual=Residual(g,proof,operations);
    std::vector<DefaultInitializer> initializers;std::vector<SignatureCapture> captures;std::vector<InitializedParameterCommit> commits;std::vector<std::uint32_t> sites;
    std::vector<SignatureConstant> strings;
    std::size_t string_count=0;
    for(const auto& d:proof.Defaults()) {
      const auto* literal=std::get_if<CellParameterLiteral>(&d.source);
      if(literal&&std::holds_alternative<abc::PoolIndex>(literal->value))++string_count;
    }
    strings.reserve(string_count);
    std::vector<SignatureCreation> creations;std::vector<std::uint32_t> creation_sites;
    creations.reserve(proof.Defaults().size());creation_sites.reserve(proof.Defaults().size());
    std::vector<ValueExceptionalExit> exceptions;std::vector<std::optional<std::uint32_t>> exits;
    commits.reserve(proof.Defaults().size());initializers.reserve(proof.Defaults().size());captures.reserve(proof.Defaults().size());sites.reserve(proof.Defaults().size());exceptions.reserve(proof.Defaults().size());exits.resize(g.ops.size());
    for(std::uint32_t i=0;i<g.exceptional_exits.size();++i){exits[g.exceptional_exits[i].op.value]=i;}
    for(const auto& d:proof.Defaults()){
      const auto initializer=d.Initializer();const auto& op=g.ops[initializer.value];const auto& origin=g.origins[op.origin.value];
      commits.push_back({d.parameter,d.entry,d.initial_store,d.destination});
      initializers.push_back(SignatureInitializer(g,d));
      if(const auto text=initializers.back().text)strings.push_back({initializer,*text});
      OpId exceptional=initializer;
      if(const auto* source=std::get_if<CellParameterCapture>(&d.source)) {
        const auto& load=std::get<ValueLexicalLoad>(op.operation);
        captures.push_back({d.parameter,source->read,source->guard,{origin.site.value},load.address,{source->identity.depth,source->identity.slot}});
        sites.push_back(static_cast<std::uint32_t>(sites.size()));exceptional=source->guard;
      } else if (std::holds_alternative<CellParameterFunction>(d.source)) {
        Require(origin.disposition==OriginDisposition::kRetained&&origin.site.value<g.input.sites.size()&&g.input.sites[origin.site.value]==initializer,Error::kOrigin);
        creations.push_back({d.parameter,initializer,{origin.site.value}});
        creation_sites.push_back(static_cast<std::uint32_t>(creation_sites.size()));
      }
      if(exits[exceptional.value])exceptions.push_back(g.exceptional_exits[*exits[exceptional.value]]);
    }
    std::sort(creation_sites.begin(),creation_sites.end(),[&](auto a,auto b){return creations[a].site.value<creations[b].site.value;});
    std::sort(sites.begin(),sites.end(),[&](auto a,auto b){return captures[a].site.value<captures[b].site.value;});
    DefaultBody body{std::move(residual),std::move(proof),std::move(initializers),std::move(strings),{}, {}};
    body.creation_environments_=std::move(creation_environments);body.creation_allocations_=std::move(creation_allocations);
    body.original_=std::move(original);body.joint_operations_=std::move(operations);body.captures_=std::move(captures);body.creations_=std::move(creations);body.creation_sites_=std::move(creation_sites);body.commits_=std::move(commits);body.capture_sites_=std::move(sites);body.exceptions_=std::move(exceptions);body.formal_count_=parameters.formals.size();body.length_=length;return body;
  }catch(TreeStructureError e){return e==TreeStructureError::kWorkLimit?Error::kWorkLimit:Error::kResourceLimit;}catch(Error e){return e;}catch(const std::bad_alloc&){return Error::kResourceLimit;}catch(const std::length_error&){return Error::kResourceLimit;}
}
const SignatureCreation* DefaultBody::CreationAt(analysis::InstructionId site) const {
  const auto it=std::lower_bound(creation_sites_.begin(),creation_sites_.end(),site.value,[&](auto i,auto s){return creations_[i].site.value<s;});
  return it!=creation_sites_.end()&&creations_[*it].site==site?&creations_[*it]:nullptr;
}
const SignatureCapture* DefaultBody::CaptureAt(analysis::InstructionId site) const {
  const auto it=std::lower_bound(capture_sites_.begin(),capture_sites_.end(),site.value,[&](auto i,auto s){return captures_[i].site.value<s;});
  return it!=capture_sites_.end()&&captures_[*it].site==site?&captures_[*it]:nullptr;
}
const SignatureCapture* DefaultBody::CaptureParameter(std::uint32_t p) const {
  const auto it=std::lower_bound(captures_.begin(),captures_.end(),p,[](const auto& c,auto n){return c.parameter<n;});return it!=captures_.end()&&it->parameter==p?&*it:nullptr;
}
std::variant<CellParameterDefaultCost,CellParameterDefaultFailure> DefaultBody::VerifyCellParameterSource() const {
  using E=CellParameterDefaultError;
  try {
    const auto fail=[](E e){throw CellParameterDefaultFailure{e};};
    const auto require=[&](bool v,E e){if(!v)fail(e);};
    require(original_&&CellParameters(),E::kCorrespondence);
    require(original_->revision==CellParameters()->Revision()&&original_->cfg_revision==CellParameters()->ControlRevision()&&
        graph_.revision.value==original_->revision.value+1&&graph_.cfg_revision.value==original_->cfg_revision.value+1,E::kCorrespondence);
    // Rebuild both storage interpretations; no original CellId is reused as a
    // residual CellId. The commit consumes the initialized FORMAL, never the
    // incoming default cell or the internal result of the guarded read.
    const analysis::EnsureMethodAnalysis original_analysis(*original_);
    auto env=BuildValueEnvironments(*original_);const auto* e=std::get_if<ValueEnvironments>(&env);
    if(!e){auto err=std::get<ValueEnvironmentError>(env);fail(err==ValueEnvironmentError::kResourceLimit?E::kResourceLimit:err==ValueEnvironmentError::kWorkLimit?E::kWorkLimit:E::kCorrespondence);}
    auto cells=BuildCellPlan(*original_,*e);const auto* c=std::get_if<CellPlan>(&cells);
    if(!c){auto err=std::get<CellError>(cells);fail(err==CellError::kResourceLimit?E::kResourceLimit:err==CellError::kWorkLimit?E::kWorkLimit:E::kCorrespondence);}
    auto parameters=BuildParameterPlan(*original_,formal_count_);const auto* p=std::get_if<ParameterPlan>(&parameters);
    if(!p){auto err=std::get<ParameterPlanError>(parameters);fail(err==ParameterPlanError::kResourceLimit?E::kResourceLimit:err==ParameterPlanError::kWorkLimit?E::kWorkLimit:E::kCorrespondence);}
    auto checked=VerifyCellParameterDefaults(*original_,*e,*c,*p,length_,CellParameters()->Defaults());
    if(const auto* f=std::get_if<CellParameterDefaultFailure>(&checked))return *f;
    require(creations_.empty()==!creation_environments_,E::kCorrespondence);
    if(creation_environments_) {
      auto verified=VerifyValueEnvironments(*original_,*creation_environments_);
      if(const auto* error=std::get_if<ValueEnvironmentError>(&verified))
        fail(*error==ValueEnvironmentError::kResourceLimit?E::kResourceLimit:*error==ValueEnvironmentError::kWorkLimit?E::kWorkLimit:E::kCorrespondence);
      require(creation_allocations_.size()==creation_environments_->flow.environments.Size(),E::kCorrespondence);
      for(const auto& allocation:creation_environments_->flow.allocations){require(creation_allocations_[allocation.environment.value]==OpId{allocation.instruction},E::kCorrespondence);}
    } else require(creation_allocations_.empty(),E::kCorrespondence);
    const analysis::EnsureMethodAnalysis residual_analysis(graph_);
    auto residual_env=BuildValueEnvironments(graph_);const auto* re=std::get_if<ValueEnvironments>(&residual_env);
    if(!re){const auto err=std::get<ValueEnvironmentError>(residual_env);fail(err==ValueEnvironmentError::kResourceLimit?E::kResourceLimit:err==ValueEnvironmentError::kWorkLimit?E::kWorkLimit:E::kBodyState);}
    auto residual_cells=BuildCellPlan(graph_,*re);const auto* rc=std::get_if<CellPlan>(&residual_cells);
    if(!rc){const auto err=std::get<CellError>(residual_cells);fail(err==CellError::kResourceLimit?E::kResourceLimit:err==CellError::kWorkLimit?E::kWorkLimit:E::kBodyState);}
    std::vector<std::optional<ValueId>> entry;std::vector<std::uint8_t> colors;std::vector<ValueId> path;
    entry.resize(graph_.values.size());colors.resize(graph_.values.size());path.reserve(graph_.values.size());
    for(std::uint32_t i=0;i<graph_.values.size();++i){if(colors[i])continue;ValueId v{i};path.clear();std::optional<ValueId> root;
      for(;;){if(colors[v.value]==2){root=entry[v.value];break;}require(colors[v.value]!=1,E::kBodyState);colors[v.value]=1;path.push_back(v);
        const auto& def=graph_.values[v.value];if(const auto* input=std::get_if<EntryDefinition>(&def.origin)){if(std::holds_alternative<ParameterEntry>(*input))root=v;break;}
        const auto* result=std::get_if<OpResult>(&def.origin);if(!result)break;const auto& op=graph_.ops[result->op.value];
        if(op.life!=ValueLife::kLive||!std::holds_alternative<ValueCopy>(op.operation))break;
        require(op.use_count==1,E::kBodyState);const auto* next=std::get_if<ValueId>(&graph_.uses[op.first_use.value].operand);if(!next)break;v=*next;
      }
      for(auto id:path){entry[id.value]=root;colors[id.value]=2;}
    }
    const auto defaults=CellParameters()->Defaults();require(commits_.size()==defaults.size()&&initializers_.size()==defaults.size(),E::kCorrespondence);
    std::vector<std::uint8_t> exits;exits.resize(graph_.ops.size());for(const auto& x:graph_.exceptional_exits){exits[x.op.value]=1;}
    std::size_t capture_index=0,creation_index=0,exception_index=0,string_index=0;
    std::vector<std::optional<std::uint32_t>> original_exits;original_exits.resize(original_->ops.size());
    for(std::uint32_t i=0;i<original_->exceptional_exits.size();++i){original_exits[original_->exceptional_exits[i].op.value]=i;}
    const auto removed=[&](OpId op) {
      require(op.value<graph_.ops.size(),E::kCorrespondence);
      const auto& residual=graph_.ops[op.value];const auto& input=original_->ops[op.value];
      require(residual.life==ValueLife::kRemoved&&std::holds_alternative<ValueNop>(residual.operation)&&residual.origin==input.origin&&
          residual.normal==LanguageEffect::kNone&&residual.before_throw==LanguageEffect::kNone&&residual.exceptional==ExceptionalCompletion::kImpossible,E::kCorrespondence);
      const auto& after=graph_.origins[residual.origin.value];const auto& before=original_->origins[input.origin.value];
      require(after.site==before.site&&after.pc==before.pc&&after.original==before.original&&after.disposition==before.disposition,E::kCorrespondence);
      if(input.result)require(graph_.values[input.result->value].life==ValueLife::kRemoved,E::kCorrespondence);
    };
    for(std::size_t i=0;i<defaults.size();++i){const auto& d=defaults[i];const auto& commit=commits_[i];
      require(commit.parameter==d.parameter&&commit.initialized_entry==d.entry&&commit.store==d.initial_store&&commit.destination==d.destination,E::kCorrespondence);
      const auto& store=graph_.ops[commit.store.value];const auto* store_op=std::get_if<ValueLexicalStore>(&store.operation);
      const auto local=FindCell(*rc,AllocatedCell{d.destination.allocation,d.destination.slot});
      require(local&&store.life==ValueLife::kLive&&store_op&&rc->operations[commit.store.value]==local,E::kBodyState);
      require(store.use_count==1,E::kBodyState);const auto* value=std::get_if<ValueId>(&graph_.uses[store.first_use.value].operand);
      require(value&&entry[value->value]==d.entry,E::kParameterIdentity);
      const auto initializer=d.Initializer();const auto& op=original_->ops[initializer.value];const auto& origin=original_->origins[op.origin.value];
      const auto& emitted=initializers_[i];
      const auto expected=SignatureInitializer(*original_,d);
      require(emitted.parameter==expected.parameter&&emitted.initializer==expected.initializer&&
          emitted.text==expected.text&&emitted.empty_aggregate==expected.empty_aggregate&&
          SameOperand(emitted.fallback,expected.fallback),E::kCorrespondence);
      if(expected.text) {
        require(string_index<constant_uses_.size(),E::kCorrespondence);
        const auto& text=constant_uses_[string_index++];
        require(text.operation==initializer&&text.reference==*expected.text&&
            text.kind==SignatureConstantKind::kString,E::kCorrespondence);
      }
      OpId exceptional=initializer;
      if(const auto* source=std::get_if<CellParameterCapture>(&d.source)) {
        require(capture_index<captures_.size(),E::kCorrespondence);const auto& capture=captures_[capture_index++];
        const auto& load=std::get<ValueLexicalLoad>(op.operation);
        require(capture.parameter==d.parameter&&capture.read==source->read&&capture.guard==source->guard&&capture.site.value==origin.site.value&&capture.address.depth.value==load.address.depth.value&&capture.address.slot.value==load.address.slot.value&&capture.storage.depth==source->identity.depth&&capture.storage.slot.value==source->identity.slot.value,E::kOuterBinding);
        exceptional=source->guard;removed(source->guard);
      } else if (std::holds_alternative<CellParameterFunction>(d.source)) {
        require(creation_index<creations_.size(),E::kCorrespondence);const auto& creation=creations_[creation_index++];
        require(creation.parameter==d.parameter&&creation.creation==initializer&&creation.site.value==origin.site.value&&
            origin.disposition==OriginDisposition::kRetained&&creation.site.value<original_->input.sites.size()&&original_->input.sites[creation.site.value]==initializer,E::kCorrespondence);
        require(CreationAt(creation.site)==&creation,E::kCorrespondence);
        require(creation.site.value<graph_.input.sites.size()&&!graph_.input.sites[creation.site.value],E::kCorrespondence);
      }
      if(original_exits[exceptional.value]) {
        require(exception_index<exceptions_.size(),E::kCatchState);const auto& x=exceptions_[exception_index++];
        const auto& input=original_->exceptional_exits[*original_exits[exceptional.value]];
        require(x.op==input.op&&x.origin==input.origin&&x.before_throw==input.before_throw&&!x.handler&&!exits[exceptional.value],E::kCatchState);
      }
      for(auto id:{d.test,d.comparison,d.branch,d.fallback_store})removed(id);
      if(initializer!=d.fallback_store)removed(initializer);
    }
    require(capture_index==captures_.size()&&creation_index==creations_.size()&&
        exception_index==exceptions_.size()&&string_index==constant_uses_.size(),E::kCorrespondence);
    return CellParameterDefaultCost{};
  }catch(const CellParameterDefaultFailure& f){return f;}catch(Error e){return CellParameterDefaultFailure{e==Error::kWorkLimit?E::kWorkLimit:e==Error::kResourceLimit?E::kResourceLimit:E::kCorrespondence};}
  catch(const std::bad_alloc&){return CellParameterDefaultFailure{E::kResourceLimit};}catch(const std::length_error&){return CellParameterDefaultFailure{E::kResourceLimit};}
}
}
