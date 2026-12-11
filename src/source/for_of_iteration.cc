// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "for_of_iteration.h"
#include "for_of_derivation.h"
#include "exception_topology.h"
#include "abcd/analysis/dominators.h"
#include "../analysis/idf_scratch.h"
#include <map>
#include <deque>
#include <algorithm>
#include <stdexcept>
#include <set>
#include <tuple>
namespace abcd::source {
namespace {
using namespace analysis;
struct Quota {
  analysis::detail::IdfScratch memory;
  std::uint64_t left,initial;
  ForOfIterationFailure witness{ForOfIterationError::kCorrespondence};
  explicit Quota(SemanticBudget b):memory(b.bytes),left(b.work),initial(b.work){}
  void Step(std::uint64_t n=1){if(n>left)Fail(ForOfIterationError::kWorkLimit);left-=n;}
  [[noreturn]] void Fail(ForOfIterationError e){witness.kind=e;throw witness;}
  void Require(bool yes,ForOfIterationError e=ForOfIterationError::kCorrespondence){if(!yes)Fail(e);}
  SemanticBudget Remaining()const{return {memory.Available(),left};}
  template<class T>void Reserve(std::vector<T>& v,std::size_t n){Require(n<=UINT32_MAX && n<=memory.Available()/sizeof(T),ForOfIterationError::kResourceLimit);Step(n);memory.Retain(n*sizeof(T));v.reserve(n);memory.Retain((v.capacity()-n)*sizeof(T));}
};
ForOfIterationError Resource(ForOfIdentityError e){return e==ForOfIdentityError::kAcquisitionSemantics?ForOfIterationError::kAcquisitionSemantics:e==ForOfIdentityError::kResourceLimit?ForOfIterationError::kResourceLimit:e==ForOfIdentityError::kWorkLimit?ForOfIterationError::kWorkLimit:ForOfIterationError::kIdentity;}
// Sparse (protocol,node) closure, finite phase domain {unadvanced,advanced,value-read}. A dense
// set of queries refuses before allocation; exhaustion is never a proof. Each
// state can change only three times, with bounded normal fanout. Ordered keys
// give O((V+E) log V) admitted work with a linear prepaid state allowance.
using Query=std::pair<std::uint32_t,std::uint32_t>;
struct Count {std::uint8_t bits=0;};
constexpr std::uint8_t kUnadvanced=1, kAdvanced=2, kValueRead=4;
// Resource admission for sparse query pairs, not a semantic selection limit.
constexpr std::size_t kSparseQueriesPerNode=8;
class PhasePredecessors {
 public:
  PhasePredecessors(const ValueProgram& graph, Quota& quota)
      : offsets_(graph.blocks.size() + 1, 0, &quota.memory),
        edges_(graph.edges.size(), {}, &quota.memory) {
    for (const auto& edge : graph.edges) {
      quota.Step();
      ++offsets_[edge.target.value + 1];
    }
    for (std::size_t i = 1; i < offsets_.size(); ++i) {
      quota.Step();
      offsets_[i] += offsets_[i - 1];
    }
    auto cursor = std::pmr::vector<std::uint32_t>(offsets_, &quota.memory);
    quota.Step(cursor.size());
    for (std::uint32_t i = 0; i < graph.edges.size(); ++i) {
      quota.Step();
      edges_[cursor[graph.edges[i].target.value]++] = EdgeId{i};
    }
  }
  std::span<const EdgeId> Into(WorkBlockId block) const {
    const auto begin = offsets_[block.value];
    return std::span{edges_}.subspan(begin, offsets_[block.value + 1] - begin);
  }

 private:
  std::pmr::vector<std::uint32_t> offsets_;
  std::pmr::vector<EdgeId> edges_;
};

// Projection removes sealed close code and transparent forwarding handlers.
// Their scalar transport inherits the iterator state on original incoming
// edges. A different iterator's close cannot establish that state itself.
class IterationKeyPhases {
 public:
  IterationKeyPhases(const ValueProgram& graph, const PhasePredecessors& predecessors,
      std::span<const std::optional<ControlNodeId>> phase,
      std::span<const std::optional<ControlNodeId>> raw,
      const std::pmr::map<Query, Count>& counts,
      const VerifiedProtocolRegionOwnership& ownership, Quota& quota)
      : graph_(graph), predecessors_(predecessors), phase_(phase), counts_(counts), quota_(quota),
        forwarding_(ownership.Forwarding()),
        close_members_(&quota.memory), proven_(&quota.memory),
        pending_(&quota.memory), invalid_(&quota.memory) {
    for (const auto& close : ownership.Summary().regions) for (const auto& member : close.members) {
      quota_.Step();
      if (!raw[member.node.value]) close_members_.emplace(member.node.value, close.protocol.value);
    }
  }

  bool TransportOnly(OpId id) const {
    return InsideClose(graph_.ops[id.value].block) ||
        (!forwarding_.operations.empty() && forwarding_.operations[id.value]);
  }

  bool AfterKey(IteratorProtocolId protocol, WorkBlockId block) {
    if (const auto known = Boundary(protocol, block)) return *known;
    if (const auto found = proven_.find({protocol.value, block.value}); found != proven_.end())
      return found->second == State::kCurrent;
    pending_.clear();
    invalid_.clear();
    Discover(protocol, block);
    for (std::size_t i = 0; i < pending_.size(); ++i) {
      const auto node = pending_[i];
      bool incoming = false;
      for (const auto edge : predecessors_.Into(node)) {
        quota_.Step();
        const auto from = graph_.edges[edge.value].source;
        if (graph_.phases[from.value].reachability == PhaseReachability::kUnreachable) continue;
        incoming = true;
        if (const auto value = Boundary(protocol, from)) {
          if (!*value) Invalidate(protocol, node);
          continue;
        }
        const auto found = proven_.find({protocol.value, from.value});
        if (found == proven_.end()) Discover(protocol, from);
        else if (found->second == State::kInvalid) Invalidate(protocol, node);
      }
      if (!incoming) Invalidate(protocol, node);
    }
    // Propagate bad ingress through the discovered slice, including cycles.
    // Every (protocol, phase) and original edge is visited at most once in
    // each direction across all queries. Exhaustion cannot certify a subset.
    for (std::size_t i = 0; i < invalid_.size(); ++i) {
      const auto& source = graph_.blocks[invalid_[i].value];
      for (std::uint32_t e = 0; e < source.edge_count; ++e) {
        quota_.Step();
        Invalidate(protocol, graph_.edges[source.first_edge.value + e].target);
      }
    }
    for (const auto node : pending_) {
      quota_.Step();
      auto& state = proven_.at({protocol.value, node.value});
      if (state == State::kPending) state = State::kCurrent;
    }
    return proven_.at({protocol.value, block.value}) == State::kCurrent;
  }

 private:
  enum class State : std::uint8_t { kPending, kInvalid, kCurrent };

  bool InsideClose(WorkBlockId block) const {
    const auto node = graph_.phases[block.value].input.value;
    const auto owner = close_members_.lower_bound({node, 0});
    return owner != close_members_.end() && owner->first == node;
  }

  std::optional<bool> Boundary(IteratorProtocolId protocol, WorkBlockId block) const {
    if (const auto where = phase_[block.value]) {
      const auto state = counts_.find({protocol.value, where->value});
      return state != counts_.end() && state->second.bits == kValueRead;
    }
    // The original owner is already certified to enter its close after its
    // key read. Other owners must inherit the fact from their physical edges.
    if (close_members_.contains({graph_.phases[block.value].input.value, protocol.value})) return true;
    if (!InsideClose(block) && (forwarding_.blocks.empty() || !forwarding_.blocks[block.value])) return false;
    return std::nullopt;
  }

  void Discover(IteratorProtocolId protocol, WorkBlockId node) {
    quota_.Step();
    quota_.Require(proven_.size() / kSparseQueriesPerNode < graph_.blocks.size(),
        ForOfIterationError::kResourceLimit);
    proven_.emplace(Query{protocol.value, node.value}, State::kPending);
    pending_.push_back(node);
  }

  void Invalidate(IteratorProtocolId protocol, WorkBlockId node) {
    const auto found = proven_.find({protocol.value, node.value});
    if (found == proven_.end() || found->second != State::kPending) return;
    found->second = State::kInvalid;
    invalid_.push_back(node);
  }

  const ValueProgram& graph_;
  const PhasePredecessors& predecessors_;
  std::span<const std::optional<ControlNodeId>> phase_;
  const std::pmr::map<Query, Count>& counts_;
  Quota& quota_;
  const ProtocolForwarding& forwarding_;
  std::pmr::set<Query> close_members_;
  std::pmr::map<Query, State> proven_;
  std::pmr::vector<WorkBlockId> pending_, invalid_;
};

WorkBlockId ResultCommit(const ValueProgram& g,OpId operation,Quota& q) {
  const auto& op=g.ops[operation.value];
  q.Require(op.result.has_value(),ForOfIterationError::kIdentity);
  const auto* result=std::get_if<OpResult>(&g.values[op.result->value].origin);
  q.Require(result && result->op==operation && result->commit && result->commit->value<g.phases.size() &&
      g.phases[result->commit->value].operation==operation &&
      g.phases[result->commit->value].phase==ExceptionPhase::kCommit,ForOfIterationError::kIdentity);
  return *result->commit;
}
// Dynamic reference proof. Walk the actual SSA operand backwards to its
// normal defining Commit, switching to copy inputs or physical phi edges.
// Crossing a fresh acquisition while carrying an older definition refuses;
// a matching canonical SCC alone cannot establish the activation epoch.
void GroundReferences(const ValueProgram& g,const ForOfIdentityIndex& identity,const CloseCompletionSummary& summary,
    const PhasePredecessors& predecessors, std::span<const std::optional<ControlNodeId>> phase,
    Quota& q,bool reverse,std::vector<ForOfReference>& references) {
  std::pmr::vector<std::optional<UseId>> phi_first(g.values.size(),{},&q.memory), phi_next(g.uses.size(),{},&q.memory);
  for(std::uint32_t u=0;u<g.uses.size();++u){q.Step();const auto& use=g.uses[u];if(use.life!=ValueLife::kLive)continue;if(const auto* phi=std::get_if<ValueId>(&use.owner)){phi_next[u]=phi_first[phi->value];phi_first[phi->value]=UseId{u};}}
  using State=std::tuple<std::uint32_t,std::uint32_t,std::uint32_t,std::uint32_t>;
  std::pmr::set<State> seen(&q.memory);std::pmr::deque<State> worklist(&q.memory);
  // Both states and scanned predecessor/use edges are bounded. High-fanout
  // repeated queries cannot turn the admitted algorithm quadratic.
  const auto dimension=g.blocks.size()+g.edges.size()+g.values.size()+g.uses.size();
  q.Require(dimension<=SIZE_MAX/kSparseQueriesPerNode,ForOfIterationError::kResourceLimit);
  const auto limit=dimension*kSparseQueriesPerNode;std::size_t visits=0;
  const auto charge=[&](){q.Step();q.Require(visits<limit,ForOfIterationError::kResourceLimit);++visits;};
  const auto offer=[&](State state){charge();if(seen.find(state)!=seen.end())return;q.Require(seen.size()<limit,ForOfIterationError::kResourceLimit);seen.insert(state);worklist.push_back(state);};
  struct CloseMethodWrite {
    IteratorProtocolId protocol;
    bool reaches_advance;
    bool operator==(const CloseMethodWrite&) const = default;
  };
  // Ark's method slot is updated by every successful return read. Even an
  // unqualified close is an overwrite if its Commit reaches the next call.
  std::pmr::vector<std::optional<CloseMethodWrite>> close_writes(&q.memory);
  std::pmr::vector<std::uint8_t> reached_close(&q.memory);
  std::size_t additional_roots=0;
  if(!summary.mixed_advances.empty()) {
    q.Step(2*g.ops.size());
    close_writes.resize(g.ops.size());
    reached_close.resize(g.ops.size());
    for(const auto& region:summary.regions) {
      q.Step();
      q.Require(region.protocol.value<identity.loops.size() && region.read.value<g.ops.size(),ForOfIterationError::kIdentity);
      const auto& loop=identity.loops[region.protocol.value];
      if(!loop.advance_callee)continue;
      const bool qualified=region.boundary && region.boundary->advance_callee.has_value();
      q.Require(!qualified || (g.phases[g.ops[loop.advance.value].block.value].input==region.boundary->advance_callee &&
          region.boundary->private_state==CloseProofState::kVerified),
          ForOfIterationError::kIdentity);
      auto& indexed=close_writes[region.read.value];
      const CloseMethodWrite method{region.protocol,qualified};
      q.Require(!indexed || indexed==method,ForOfIterationError::kIdentity);
      if(!indexed && qualified)++additional_roots;
      indexed=method;
    }
  }
  q.Reserve(references,identity.loops.size()*3+additional_roots);
  for(const auto& l:identity.loops) {
    for(const auto [operation,role,root]:{std::tuple{l.next,OperandRole::kBase,l.acquisition},std::tuple{l.advance,OperandRole::kCallee,l.next},std::tuple{l.advance,OperandRole::kReceiver,l.acquisition}}) {
      q.witness={ForOfIterationError::kIdentity,l.protocol,operation};
      std::optional<UseId> seed;const auto& op=g.ops[operation.value];
      for(std::uint32_t u=op.first_use.value;u<op.first_use.value+op.use_count;++u){q.Step();if(g.uses[u].role==role){q.Require(!seed,ForOfIterationError::kIdentity);seed=UseId{u};}}
      q.Require(seed.has_value(),ForOfIterationError::kIdentity);
      const auto* value=std::get_if<ValueId>(&g.uses[seed->value].operand);q.Require(value,ForOfIterationError::kIdentity);
      const auto root_value=g.ops[root.value].result;
      const auto root_commit=ResultCommit(g,root,q);
      const auto acquisition_commit=ResultCommit(g,l.acquisition,q);
      const bool mixed=l.advance_callee && role==OperandRole::kCallee;
      q.Require(!mixed || *value==*l.advance_callee,ForOfIterationError::kIdentity);
      const auto extra_begin=references.size();
      offer({seed->value,root.value,value->value,op.block.value});bool grounded=false;
      while(!worklist.empty()) {
        charge();const auto state=reverse?worklist.back():worklist.front();if(reverse)worklist.pop_back();else worklist.pop_front();
        const ValueId current{std::get<2>(state)};const WorkBlockId node{std::get<3>(state)};
        q.Require(current.value<g.values.size() && node.value<g.blocks.size(),ForOfIterationError::kIdentity);
        if(!phase.empty())q.witness.node=phase[node.value];
        q.witness.value=current;
        const auto& definition=g.values[current.value].origin;
        if(node==root_commit && current==*root_value){grounded=true;continue;}
        q.Require(node!=acquisition_commit && node!=root_commit,ForOfIterationError::kIdentity);
        const auto& raw_phase=g.phases[node.value];
        if(mixed && !close_writes.empty() && raw_phase.phase==ExceptionPhase::kCommit && raw_phase.operation) {
          const auto writer=*raw_phase.operation;
          const auto& write=close_writes[writer.value];
          if(write && write->protocol==l.protocol) {
            // On this physical path the current operand must be the value
            // written here. A getter throw does not reach this Commit.
            if(!write->reaches_advance || g.ops[writer.value].result!=current) {
              q.witness.operation=writer;
              q.Fail(ForOfIterationError::kIdentity);
            }
            if(!reached_close[writer.value]) {
              reached_close[writer.value]=1;
              references.push_back({l.protocol,*seed,writer,*value});
            }
            continue;
          }
        }
        if(const auto* result=std::get_if<OpResult>(&definition);result && result->commit==node) {
          const auto& producer=g.ops[result->op.value];q.Require(std::holds_alternative<ValueCopy>(producer.operation) && producer.use_count==1,ForOfIterationError::kIdentity);
          const auto* source=std::get_if<ValueId>(&g.uses[producer.first_use.value].operand);q.Require(source,ForOfIterationError::kIdentity);
          offer({seed->value,root.value,source->value,producer.block.value});continue;
        }
        if(const auto* phi=std::get_if<PhiDefinition>(&definition);phi && phi->block==node) {
          bool incoming=false;
          for(auto u=phi_first[current.value];u;u=phi_next[u->value]) {
            charge();const auto& use=g.uses[u->value];q.Require(use.incoming && std::holds_alternative<EdgeId>(*use.incoming),ForOfIterationError::kIdentity);
            const auto edge=std::get<EdgeId>(*use.incoming);q.Require(edge.value<g.edges.size() && g.edges[edge.value].target==node,ForOfIterationError::kIdentity);
            const auto from=g.edges[edge.value].source;if(g.phases[from.value].reachability==PhaseReachability::kUnreachable)continue;
            const auto* source=std::get_if<ValueId>(&use.operand);q.Require(source,ForOfIterationError::kIdentity);incoming=true;offer({seed->value,root.value,source->value,from.value});
          }
          q.Require(incoming,ForOfIterationError::kIdentity);continue;
        }
        bool incoming=false;
        for(const auto edge:predecessors.Into(node)){charge();const auto from=g.edges[edge.value].source;if(g.phases[from.value].reachability==PhaseReachability::kUnreachable)continue;incoming=true;offer({seed->value,root.value,current.value,from.value});}
        q.Require(incoming,ForOfIterationError::kIdentity);
      }
      q.Require(grounded && (!mixed || references.size()!=extra_begin),ForOfIterationError::kIdentity);
      // Worklist order must not change the independent verification result.
      if(mixed)std::sort(references.begin()+extra_begin,references.end(),[&](const auto& a,const auto& b){
        q.Step();return a.root<b.root;
      });
      references.push_back({l.protocol,*seed,root,*value});
    }
  }
}
// Natural loops are stored inner first. Heavy chains give logarithmic
// common-loop queries with a linear index and no per-iterator CFG walk.
class CommonNaturalLoop {
 public:
  CommonNaturalLoop(const LoopForest& forest, Quota& quota)
      : forest_(forest), quota_(quota), chains_(forest.loops.size(), {}, &quota.memory) {
    for (std::uint32_t i = 0; i < chains_.size(); ++i) {
      quota_.Step();
      const auto parent = forest_.loops[i].parent;
      if (!parent) continue;
      quota_.Require(parent->value > i && parent->value < chains_.size());
      auto& outer = chains_[parent->value];
      outer.size += chains_[i].size;
      if (!outer.heavy || chains_[outer.heavy->value].size < chains_[i].size) outer.heavy = LoopId{i};
    }
    for (std::size_t i = chains_.size(); i-- > 0;) {
      quota_.Step();
      const LoopId id{static_cast<std::uint32_t>(i)};
      const auto parent = forest_.loops[i].parent;
      chains_[i].head = parent && chains_[parent->value].heavy == id ? chains_[parent->value].head : id;
    }
  }

  std::optional<LoopId> Meet(ControlNodeId left, ControlNodeId right) const {
    auto a = forest_.owners[left.value], b = forest_.owners[right.value];
    while (a && b) {
      quota_.Step();
      const auto x = chains_[a->value].head, y = chains_[b->value].head;
      if (x == y) return std::max(*a, *b);
      // Of two distinct heads, the earlier (inner-first) head cannot
      // enclose the later one. Cross its light edge toward the root.
      if (y < x) std::swap(a, b);
      a = forest_.loops[chains_[a->value].head.value].parent;
    }
    return {};
  }

 private:
  struct Chain {
    std::size_t size = 1;
    std::optional<LoopId> heavy;
    LoopId head{};
  };
  const LoopForest& forest_;
  Quota& quota_;
  std::pmr::vector<Chain> chains_;
};

void CheckCachedNext(const ValueProgram& graph, const ForOfIdentityIndex& identity,
    const LoopForest& loops, const DominatorTree& dominance,
    std::span<const std::optional<ControlNodeId>> phase,
    std::span<const std::optional<WorkBlockId>> commit,
    std::span<const ForOfIteration> iterations, Quota& quota) {
  const CommonNaturalLoop common_loop(loops, quota);
  const auto dominates = [&](ControlNodeId from, ControlNodeId to) {
    return dominance.Dominates(BlockId{from.value}, BlockId{to.value});
  };
  for (const auto& loop : identity.loops) {
    quota.Step();
    quota.witness = {ForOfIterationError::kIdentity, loop.protocol, loop.next};
    const auto acquired = commit[loop.acquisition.value], cached = commit[loop.next.value];
    quota.Require(acquired && phase[acquired->value] && cached && phase[cached->value]);
    const auto read = phase[graph.ops[loop.next.value].block.value];
    quota.Require(read.has_value());
    const auto acquisition = *phase[acquired->value], cache = *phase[cached->value];
    const auto advance = iterations[loop.protocol.value].advance;
    quota.witness.node = *read;
    // A successful property read commits that same operation. The projected
    // Commit must still be entered through its Before, including all roots.
    quota.Require(dominates(*read, cache), ForOfIterationError::kCorrespondence);
    quota.Require(dominates(acquisition, *read), ForOfIterationError::kIdentity);
    // Now Before can reach Commit without reacquiring (take a simple entry
    // path to Commit). A stale cache can reach Before without acquiring iff
    // they share a natural loop strictly below acquisition. Removing all
    // dominance backedges yields a DAG, so any such round trip visits the
    // header of a common loop without crossing acquisition.
    if (const auto shared = common_loop.Meet(*read, cache)) {
      const auto header = loops.loops[shared->value].header;
      quota.Require(header == acquisition || !dominates(acquisition, header),
          ForOfIterationError::kIdentity);
    }
    // Acquisition strictly dominates cache. A path from acquisition to
    // advance that bypasses cache would therefore contradict its dominance.
    quota.witness.operation = loop.advance;
    quota.witness.node = advance;
    quota.Require(dominates(cache, advance), ForOfIterationError::kIdentity);
  }
}

enum class IdentityCheck { kFresh, kBorrowedFromDerivation };
std::variant<ForOfIterationProof,ForOfIterationFailure> Analyze(
    const abc::MethodBody& body,const ValueProgram& g,const PhasedValueInput& input,
    const ExceptionPlan& regions,const ExceptionControl& control,const VerifiedProtocolRegionOwnership& owner,
    SourceContract contract,const ForOfIdentityIndex& identity,SemanticBudget budget,bool reverse,
    IdentityCheck identity_check = IdentityCheck::kFresh) {
  try {
    Quota q(budget);
    if (identity_check == IdentityCheck::kFresh) {
      // The delegated verifier exposes work, not scratch telemetry. Its entire
      // exclusive grant is a conservative peak; none is retained afterwards.
      q.memory.Observe(q.memory.Available());
      auto verified=VerifyForOfIdentityIndex(body,g,input,regions,control,owner,contract,identity,q.Remaining());
      if(const auto* e=std::get_if<ForOfIdentityFailure>(&verified))return ForOfIterationFailure{Resource(e->kind),{},e->operation};
      q.Step(std::get<std::uint64_t>(verified));
    } else {
      q.Require(identity.revision == g.revision && identity.cfg_revision == g.cfg_revision &&
          contract == owner.Contract(), ForOfIterationError::kIdentity);
    }
    const auto& canonical=identity.canonical;
    q.Require(canonical.size()==g.values.size(),ForOfIterationError::kIdentity);
    const auto retire = []<class T>(std::pmr::vector<T>& rows) {
      std::pmr::vector<T> expired(rows.get_allocator());
      expired.swap(rows);
    };
    ControlQuota topology_quota(q.Remaining());
    std::size_t topology_peak = 0;
    auto topology = ProjectProtocolControl(g, regions, input, owner, topology_quota, {}, &topology_peak);
    q.memory.Observe(topology_peak);
    const auto topology_bytes = q.Remaining().bytes - topology_quota.Remaining().bytes;
    q.memory.Retain(topology_bytes);
    q.Step(q.left-topology_quota.RemainingWork());
    std::pmr::vector<ControlNodeId> roots(&q.memory);
    roots.reserve(topology.entries.size());
    for(auto e:topology.entries){q.Step();roots.push_back({e.value});}
    // Like exception-loop discovery, an ordinary try wrapper reaches its body
    // and handler entries (through one fan-out node; two arcs per node). A try
    // left only by a continue/back edge still closes its loop. Back edges are
    // identified by their original arc IDs. Lexical exits are concrete
    // transfers in this analysis, while wrapper fan-out supplies arm entries.
    std::size_t wrappers=0;
    for(const auto& unit:topology.mapping.units){q.Step();wrappers+=std::holds_alternative<TryControlUnit>(unit);}
    std::pmr::vector<ControlVertex> nodes(&q.memory);std::pmr::vector<ControlLink> links(&q.memory);
    std::pmr::vector<std::optional<ControlArcId>> original(&q.memory);
    const auto arc_count=std::uint64_t(topology.edges.size())+topology.nested_transfers.size()+3*std::uint64_t(wrappers);
    q.Require(topology.blocks.size()<=UINT32_MAX-wrappers && arc_count<=UINT32_MAX,ForOfIterationError::kResourceLimit);
    nodes.reserve(topology.blocks.size()+wrappers);links.reserve(arc_count);original.reserve(arc_count);
    std::uint32_t fan=static_cast<std::uint32_t>(topology.blocks.size());
    std::size_t transfer=0;
    std::pmr::vector<std::pair<ControlId,ControlId>> fans(&q.memory);fans.reserve(wrappers);
    for(std::uint32_t n=0;n<topology.blocks.size();++n) {
      q.Step();auto v=topology.blocks[n];const auto first=v.first_arc.value;v.first_arc={static_cast<std::uint32_t>(links.size())};v.arc_count=0;
      for(std::uint32_t e=first;e<first+topology.blocks[n].arc_count;++e){q.Step();auto link=topology.edges[e];link.successor=v.arc_count++;links.push_back(link);original.push_back(ControlArcId{e});}
      // Exception-loop composition emits these ports in source node order.
      if(transfer<topology.nested_transfers.size() && topology.nested_transfers[transfer].source.value==n) {
        q.Step();const auto to=topology.nested_transfers[transfer++].exit.target;
        q.Require(v.arc_count==0 && to.value<topology.blocks.size());
        links.push_back({{n},to,FlowEdgeKind::kTaken,v.arc_count++});original.push_back(std::nullopt);
      }
      if(const auto* t=std::get_if<TryControlUnit>(&topology.mapping.units[n]);t && t->region.value<topology.mapping.regions.size() && topology.mapping.regions[t->region.value]) {
        q.Require(v.arc_count<analysis::kMaxNormalSuccessors,ForOfIterationError::kCorrespondence);
        links.push_back({{n},{fan},analysis::FlowEdgeKind::kTaken,v.arc_count++});original.push_back(std::nullopt);
        const auto& planned=*topology.mapping.regions[t->region.value];fans.push_back({planned.body,planned.handler});++fan;
      }
      nodes.push_back(v);
    }
    q.Require(transfer==topology.nested_transfers.size());
    for(const auto& [body_entry,handler_entry]:fans) {
      q.Step();const ControlNodeId self{static_cast<std::uint32_t>(nodes.size())};
      nodes.push_back({{static_cast<std::uint32_t>(links.size())},2});
      links.push_back({self,{body_entry.value},analysis::FlowEdgeKind::kTaken,0});original.push_back(std::nullopt);
      links.push_back({self,{handler_entry.value},analysis::FlowEdgeKind::kFallthrough,1});original.push_back(std::nullopt);
    }
    // Fanned body/handler entries inherit their wrapper's state.
    // Independent entries also participate in cached-next dominance.
    std::pmr::vector<ControlNodeId> forest_roots(&q.memory);forest_roots.reserve(roots.size());
    {
      std::pmr::vector<std::uint8_t> fanned(nodes.size(),0,&q.memory);
      for(const auto& [body_entry,handler_entry]:fans){q.Step();fanned[body_entry.value]=1;fanned[handler_entry.value]=1;}
      for(const auto root:roots){q.Step();if(!fanned[root.value])forest_roots.push_back(root);}
    }
    DominatorTree dominance;
    std::size_t forest_peak = 0;
    auto discovered=BuildLoopForest(ControlGraphView{ControlProjection{g.revision,g.cfg_revision,nodes,links}},
        forest_roots,q.Remaining(),&dominance,&forest_peak);
    if(const auto* e=std::get_if<LoopError>(&discovered))q.Fail(*e==LoopError::kResourceLimit?ForOfIterationError::kResourceLimit:*e==LoopError::kWorkLimit?ForOfIterationError::kWorkLimit:ForOfIterationError::kAdvance);
    q.memory.Observe(forest_peak);
    auto loops=std::get<LoopForest>(std::move(discovered));q.memory.Retain(loops.allocated_bytes);q.Step(loops.work);
    const auto dominance_bytes = dominance.nodes.capacity() * sizeof(DominatorNode);
    q.memory.Retain(dominance_bytes);
    retire(roots);
    retire(fans);
    retire(forest_roots);
    std::pmr::vector<std::optional<ControlNodeId>> phase(g.blocks.size(),{},&q.memory),raw(input.flow.nodes.size(),{},&q.memory);
    for(std::uint32_t n=0;n<topology.mapping.units.size();++n){q.Step();if(const auto* p=std::get_if<PhaseControlUnit>(&topology.mapping.units[n])){q.Require(p->block.value<phase.size());phase[p->block.value]=ControlNodeId{n};raw[g.phases[p->block.value].input.value]=ControlNodeId{n};}}
    std::pmr::vector<std::optional<WorkBlockId>> commit(g.ops.size(),{},&q.memory);
    for(std::uint32_t b=0;b<g.phases.size();++b){q.Step();const auto& p=g.phases[b];if(p.phase==ExceptionPhase::kCommit && p.operation)commit[p.operation->value]=WorkBlockId{b};}
    ForOfIterationProof out{g.revision,g.cfg_revision};q.Reserve(out.iterations,identity.loops.size());
    std::pmr::map<Query,Count> counts(&q.memory);
    std::pmr::deque<Query> queue(&q.memory);
    // One method-wide sparse arena, not a separate V-sized buffer per loop.
    q.Require(topology.blocks.size()<=UINT32_MAX/kSparseQueriesPerNode,ForOfIterationError::kResourceLimit);
    const auto max_states=topology.blocks.size()*kSparseQueriesPerNode;
    const auto add=[&](Query query,std::uint8_t bits){
      q.Step();auto found=counts.find(query);
      if(found==counts.end()){q.Require(counts.size()<max_states,ForOfIterationError::kResourceLimit);found=counts.emplace(query,Count{}).first;}
      if((found->second.bits|bits)!=found->second.bits){found->second.bits|=bits;queue.push_back(query);}
    };
    for(const auto& l:identity.loops){
      q.Step();q.witness={ForOfIterationError::kCorrespondence,l.protocol};
      const auto at=[&](OpId o){q.witness.operation=o;q.Require(o.value<g.ops.size() && phase[g.ops[o.value].block.value],ForOfIterationError::kIdentity);return *phase[g.ops[o.value].block.value];};
      const auto a=at(l.advance),v=at(l.value);
      q.Require(commit[l.decision.value] && phase[commit[l.decision.value]->value],ForOfIterationError::kDone);
      const auto d=*phase[commit[l.decision.value]->value];
      q.Require(l.exhausted.source.value<raw.size() && raw[l.exhausted.source.value]==d && l.success.value<raw.size() && raw[l.success.value],ForOfIterationError::kDone);
      std::optional<ControlArcId> success,exhausted;
      const auto& b=topology.blocks[d.value];
      for(std::uint32_t e=b.first_arc.value;e<b.first_arc.value+b.arc_count;++e){q.Step();const auto original=topology.mapping.arcs[e].edge;q.Require(original.has_value());
        const auto& edge=g.edges[original->value];if(edge.successor==l.exhausted.successor)exhausted=ControlArcId{e};else if(topology.edges[e].target==*raw[l.success.value])success=ControlArcId{e};}
      q.Require(success && exhausted && success!=exhausted,ForOfIterationError::kDone);
      const auto* single=control.single_pass && l.protocol.value<control.single_pass->scopes.size() && control.single_pass->scopes[l.protocol.value] ? &*control.single_pass->scopes[l.protocol.value] : nullptr;
      const auto loop=single?std::optional<LoopId>{}:loops.owners[a.value];
      const auto header=loop?loops.loops[loop->value].header:a;
      q.witness={ForOfIterationError::kEntry,l.protocol,l.advance,header};
      if(l.header)q.Require(l.header->value<raw.size() && raw[l.header->value]==header,ForOfIterationError::kEntry);
      else if(loop && !control.single_pass) {
        q.witness.scope=ForOfScopeWitness{ForOfScopeWitnessKind::kBorrowedHeader,
            ForOfIterationError::kEntry,l.protocol,l.acquisition,l.advance,loop};
        q.Fail(ForOfIterationError::kEntry);
      }
      out.iterations.push_back({l.protocol,header,a,v,d,*success,*exhausted,loop});
      if(single)out.iterations.back().scope=*single;
      else if(loop)out.iterations.back().scope=NaturalLoopScope{*loop};
      add({l.protocol.value,header.value},kUnadvanced);
    }
    std::pmr::vector<std::uint32_t> begin(loops.loops.size(),0,&q.memory),end(loops.loops.size(),0,&q.memory);
    std::pmr::vector<std::optional<LoopId>> first(loops.loops.size()+1,{},&q.memory),next(loops.loops.size(),{},&q.memory);
    struct Visit{LoopId loop;bool leave;};std::pmr::vector<Visit> stack(&q.memory);stack.reserve(loops.loops.size()*2);
    for(std::uint32_t l=0;l<loops.loops.size();++l){q.Step();const auto p=loops.loops[l].parent;const auto slot=p?p->value:loops.loops.size();next[l]=first[slot];first[slot]=LoopId{l};}
    for(auto l=first[loops.loops.size()];l;l=next[l->value]){q.Step();stack.push_back({*l,false});}
    std::uint32_t stamp=0;
    while(!stack.empty()){q.Step();const auto v=stack.back();stack.pop_back();if(v.leave){end[v.loop.value]=stamp;continue;}begin[v.loop.value]=stamp++;stack.push_back({v.loop,true});for(auto l=first[v.loop.value];l;l=next[l->value]){q.Step();stack.push_back({*l,false});}}
    const auto inside=[&](std::optional<LoopId> outer,ControlNodeId n){const auto inner=loops.owners[n.value];return outer && inner && begin[outer->value]<=begin[inner->value] && begin[inner->value]<end[outer->value];};
    for(const auto& p:out.iterations){q.Step();q.Require(!p.loop || !inside(p.loop,topology.edges[p.exhausted.value].target),ForOfIterationError::kDone);}
    // Natural-loop membership excludes terminal break/return arms. The
    // independently derived body split supplies their exact original extent;
    // count through those arms up to their certified close-entry unit.
    std::pmr::set<Query> body_nodes(&q.memory);
    std::pmr::vector<Query> body_entries(&q.memory);
    const auto body_member=[&](Query member) {
      q.Step();
      const auto [entry,added]=body_nodes.insert(member);
      if(!added)return;
      q.Require(body_nodes.size()<=max_states,ForOfIterationError::kResourceLimit);
      body_entries.push_back(*entry);
    };
    for(const auto& region:owner.Summary().regions)for(const auto& range:region.boundary->protected_ranges) {
      q.Step();if(range.role!=ProtectedRangeRole::kLoopBody)continue;
      for(const auto n:range.ordinary){q.Step();if(raw[n.value])body_member({region.protocol.value,raw[n.value]->value});}
    }
    // A nested try can head a terminal arm and lie outside the natural loop.
    // Its protected entry still inherits the enclosing loop's activation
    // from the verified body split. Index the reverse wrapper relation once.
    std::pmr::multimap<std::uint32_t,std::uint32_t> wrappers_by_body(&q.memory);
    for(const auto& projected:topology.mapping.regions) {
      q.Step();if(projected)wrappers_by_body.emplace(projected->body.value,projected->wrapper.value);
    }
    for(std::size_t at=0;at<body_entries.size();++at) {
      q.Step();const auto [protocol,entry]=body_entries[at];
      const auto [first,last]=wrappers_by_body.equal_range(entry);
      for(auto wrapper=first;wrapper!=last;++wrapper)body_member({protocol,wrapper->second});
    }
    std::pmr::set<Query> single_nodes(&q.memory);
    if(control.single_pass) {
      for(const auto& m:control.single_pass->coverage){q.Step();if(raw[m.node.value])single_nodes.insert({m.protocol.value,raw[m.node.value]->value});}
      std::pmr::vector<std::pair<std::uint32_t,std::uint32_t>> sources(&q.memory);
      sources.reserve(control.single_pass->coverage.size());
      for(const auto& m:control.single_pass->coverage){q.Step();sources.push_back({m.node.value,m.protocol.value});}
      std::sort(sources.begin(),sources.end(),[&](auto a,auto b){q.Step();return a<b;});
      for(std::uint32_t n=0;n<topology.mapping.units.size();++n) {
        q.Step();std::optional<ExceptionNodeId> source;
        if(const auto* c=std::get_if<ProtocolCloseUnit>(&topology.mapping.units[n]))source=c->entry.source;
        else if(const auto* t=std::get_if<TryControlUnit>(&topology.mapping.units[n]);t && topology.mapping.regions[t->region.value]) {
          const auto b=topology.mapping.regions[t->region.value]->body;
          if(const auto* p=std::get_if<PhaseControlUnit>(&topology.mapping.units[b.value]))source=g.phases[p->block.value].input;
        }
        if(!source)continue;
        auto at=std::lower_bound(sources.begin(),sources.end(),std::pair{source->value,std::uint32_t{0}},[&](auto a,auto b){q.Step();return a<b;});
        for(;at!=sources.end()&&at->first==source->value;++at){q.Step();q.Require(single_nodes.size()<max_states,ForOfIterationError::kResourceLimit);single_nodes.insert({at->second,n});}
      }
    }
    while(!queue.empty()){
      q.Step();const auto key=reverse?queue.back():queue.front();if(reverse)queue.pop_back();else queue.pop_front();
      const auto& proof=out.iterations[key.first];const ControlNodeId n{key.second};q.witness={ForOfIterationError::kCorrespondence,proof.protocol,{},n};
      if(const auto* unit=std::get_if<PhaseControlUnit>(&topology.mapping.units[n.value]))q.witness.operation=g.phases[unit->block.value].operation;
      auto bits=counts.find(key)->second.bits;
      if(n==proof.advance){q.Require(!(bits&(kAdvanced|kValueRead)),ForOfIterationError::kAdvance);bits=kAdvanced;}
      if(n==proof.value){q.Require(bits==kAdvanced,ForOfIterationError::kAdvance);bits=kValueRead;}
      if(n==proof.decision)q.Require(bits==kAdvanced,ForOfIterationError::kAdvance);
      const auto& b=nodes[n.value];
      if(const auto* close=std::get_if<ProtocolCloseUnit>(&topology.mapping.units[n.value]);
          close && close->protocol==proof.protocol) {
        q.Require(bits==kValueRead,ForOfIterationError::kAdvance);
        continue; // Completion-specific native exit, never another iteration.
      }
      // Every continuation must actually reach next. A normal abrupt exit,
      // or a possible exception before it, is not a completed iteration.
      if(bits&kUnadvanced){
        const bool has_transfer=b.arc_count!=0 && links[b.first_arc.value].target.value<topology.blocks.size();
        q.Require(has_transfer && b.termination!=ControlTermination::kAbrupt,ForOfIterationError::kAdvance);
        if(const auto* unit=std::get_if<PhaseControlUnit>(&topology.mapping.units[n.value])){
          const auto& site=g.phases[unit->block.value];if(site.phase==ExceptionPhase::kBefore && site.operation)q.Require(g.ops[site.operation->value].exceptional==ExceptionalCompletion::kImpossible,ForOfIterationError::kAdvance);
        }
      }
      // An ordinary user try nested in this iteration runs its protected body
      // (and, on a throw, its handler) exactly when its wrapper is reached:
      // those entries carry the wrapper's state, not a fresh root state.
      if(const auto* nested=std::get_if<TryControlUnit>(&topology.mapping.units[n.value]);
          nested && !(bits&kUnadvanced) && (inside(proof.loop,n) || body_nodes.contains(key) || single_nodes.contains(key))) {
        q.Require(nested->region.value<topology.mapping.regions.size() && topology.mapping.regions[nested->region.value],ForOfIterationError::kCorrespondence);
        const auto& planned=*topology.mapping.regions[nested->region.value];
        q.Require(planned.wrapper.value==n.value,ForOfIterationError::kCorrespondence);
        add({key.first,planned.body.value},bits);add({key.first,planned.handler.value},bits);
      }
      for(std::uint32_t e=b.first_arc.value;e<b.first_arc.value+b.arc_count;++e){
        q.Step();const auto to=links[e].target;
        // Arm entries are already propagated through the wrapper above.
        if(to.value>=topology.blocks.size())continue;
        q.witness.edge=original[e];
        if(q.witness.edge==proof.exhausted)continue;
        // A pre-advance cycle would diverge without calling next; read-free
        // cycles are not evidence permitting removal of that control.
        if((bits&kUnadvanced) && loops.backedges[e])q.Fail(ForOfIterationError::kAdvance);
        if(proof.loop && loops.backedges[e]==proof.loop){q.Require(bits==kValueRead && to==proof.header,ForOfIterationError::kAdvance);continue;}
        if(proof.loop && !inside(proof.loop,to)){
          q.Require(!(bits&kUnadvanced),ForOfIterationError::kAdvance);
          const auto* close=std::get_if<ProtocolCloseUnit>(&topology.mapping.units[to.value]);
          // A retained ordinary try can leave through a projected boundary
          // on its way to another body node outside the natural loop.
          const auto* exit = std::get_if<TryExitUnit>(&topology.mapping.units[to.value]);
          const auto target = exit ? raw[g.phases[exit->target.value].input.value] : std::nullopt;
          // A projected close with a continuation relays control. Closing
          // another iterator preserves this iterator's state along that arc.
          // The next phase still has to belong to this iteration's scope.
          const bool reaches_close = close &&
              (close->protocol == proof.protocol || nodes[to.value].arc_count != 0);
          if (!body_nodes.contains({key.first, to.value}) && !reaches_close &&
              !(target && body_nodes.contains({key.first, target->value}))) continue;
        }
        if(proof.scope && std::holds_alternative<SinglePassIteratorScope>(*proof.scope) && !single_nodes.contains({key.first,to.value})) {
          q.Require(!(bits&kUnadvanced),ForOfIterationError::kAdvance);continue;
        }
        add({key.first,to.value},bits);
      }
    }
    for(const auto& p:out.iterations){q.Step();const auto f=counts.find({p.protocol.value,p.value.value});q.Require(f!=counts.end() && f->second.bits==kAdvanced,ForOfIterationError::kAdvance);}
    CheckCachedNext(g, identity, loops, dominance, phase, commit, out.iterations, q);
    // The activation check has consumed the projected control and its loop
    // forest. Reference/SSA checks use stable phase IDs and sparse counts.
    retire(nodes);
    retire(links);
    retire(original);
    topology = {};
    q.memory.Release(topology_bytes);
    const auto loop_storage = loops.allocated_bytes - sizeof(LoopForest);
    loops = {};
    q.memory.Release(loop_storage);
    dominance = {};
    q.memory.Release(dominance_bytes);
    const PhasePredecessors predecessors(g, q);
    GroundReferences(g,identity,owner.Summary(),predecessors,phase,q,reverse,out.references);
    // Every ordinary protected body node must be reached AFTER this iteration's
    // value read. The body itself is never made a protocol-owned member.
    for(const auto& key:body_nodes) {
      q.Step();q.witness={ForOfIterationError::kBinding,IteratorProtocolId{key.first},{},ControlNodeId{key.second}};
      const auto proof=counts.find(key);
      q.Require(proof!=counts.end() && proof->second.bits==kValueRead,ForOfIterationError::kBinding);
    }
    // The original SSA already separates Commit from every exception edge.
    // Preserve exact key-carrying definitions and incoming phi edges. This is
    // transport evidence, not yet a native variable/activation certificate.
    // The verified identity index already owns canonical SSA for this graph.
    std::pmr::vector<std::optional<IteratorProtocolId>> keys(g.values.size(),{},&q.memory);
    for(const auto& l:identity.loops){q.Step();const auto key=canonical[l.key.value];q.Require(!keys[key.value]);keys[key.value]=l.protocol;}
    std::pmr::vector<std::optional<IteratorProtocolId>> current(g.values.size(), {}, &q.memory);
    IterationKeyPhases key_phases(g, predecessors, phase, raw, counts, owner, q);
    {
      // A cyclic phi may carry the current key through a nested loop. Start
      // from the successful key read, then discard every candidate with an
      // unproved input and propagate the loss. This requires a real seed and
      // accounts for every live incoming edge, including exceptional ingress.
      std::pmr::vector<std::uint32_t> incoming(g.values.size(), 0, &q.memory), known(g.values.size(), 0, &q.memory);
      std::pmr::vector<ValueId> transports(&q.memory);
      for (const auto& use : g.uses) {
        q.Step();
        if (use.life != ValueLife::kLive) continue;
        if (const auto* phi = std::get_if<ValueId>(&use.owner)) ++incoming[phi->value];
      }
      const auto mark_current = [&](ValueId value, IteratorProtocolId protocol) {
        if (current[value.value]) {
          q.Require(current[value.value] == protocol, ForOfIterationError::kIdentity);
          return;
        }
        current[value.value] = protocol;
        transports.push_back(value);
      };
      for (const auto& loop : identity.loops) {
        q.Step();
        q.Require(g.ops[loop.value.value].result.has_value());
        mark_current(*g.ops[loop.value.value].result, loop.protocol);
      }
      for (std::size_t at = 0; at < transports.size(); ++at) {
        q.Step();
        const auto value = transports[at];
        const auto protocol = *current[value.value];
        for (auto id = g.values[value.value].first_use; id; id = g.uses[id->value].next) {
          q.Step();
          const auto& use = g.uses[id->value];
          if (use.life != ValueLife::kLive) continue;
          if (const auto* phi = std::get_if<ValueId>(&use.owner)) {
            if (keys[canonical[phi->value].value] != protocol) continue;
            const auto* origin = std::get_if<PhiDefinition>(&g.values[phi->value].origin);
            q.Require(origin && use.incoming && std::holds_alternative<EdgeId>(*use.incoming));
            const auto from = g.edges[std::get<EdgeId>(*use.incoming).value].source;
            // The key read sets the phase at its successful commit. All other
            // predecessors must already belong to the same active iteration.
            const auto key_commit = commit[identity.loops[protocol.value].value.value];
            if (!key_phases.AfterKey(protocol, origin->block) ||
                (from != key_commit && !key_phases.AfterKey(protocol, from))) continue;
            ++known[phi->value];
            mark_current(*phi, protocol);
          } else {
            const auto& op = g.ops[std::get<OpId>(use.owner).value];
            if (!std::holds_alternative<ValueCopy>(op.operation) || !op.result || op.use_count != 1) continue;
            if (key_phases.AfterKey(protocol, op.block)) mark_current(*op.result, protocol);
          }
        }
      }
      const auto candidates = transports.size();
      const auto invalidate = [&](ValueId value) {
        if (!current[value.value]) return;
        current[value.value].reset();
        transports.push_back(value);
      };
      for (std::size_t at = 0; at < candidates; ++at) {
        q.Step();
        const auto value = transports[at];
        if (known[value.value] != incoming[value.value]) invalidate(value);
      }
      for (std::size_t at = candidates; at < transports.size(); ++at) {
        q.Step();
        const auto value = transports[at];
        for (auto id = g.values[value.value].first_use; id; id = g.uses[id->value].next) {
          q.Step();
          const auto& use = g.uses[id->value];
          if (use.life != ValueLife::kLive) continue;
          if (const auto* phi = std::get_if<ValueId>(&use.owner)) {
            invalidate(*phi);
          } else {
            const auto& op = g.ops[std::get<OpId>(use.owner).value];
            if (std::holds_alternative<ValueCopy>(op.operation) && op.result) invalidate(*op.result);
          }
        }
      }
    }
    q.Reserve(out.definitions,g.ops.size());q.Reserve(out.phis,g.uses.size());
    for(std::uint32_t o=0;o<g.ops.size();++o){q.Step();const auto& op=g.ops[o];if(op.life!=ValueLife::kLive || !op.result)continue;
      const auto p=keys[canonical[op.result->value].value];if(!p)continue;
      q.witness={ForOfIterationError::kBinding,*p,OpId{o},{},{},op.result};
      const auto where=phase[op.block.value];
      if(!where && identity.operations[o] && identity.operations[o]->role==ForOfRole::kClose)continue;
      // Projected-away scalar transport can feed an original phi edge. The
      // copy has no native binding of its own.
      if (!where && current[op.result->value] == p && key_phases.TransportOnly(OpId{o}) &&
          std::holds_alternative<ValueCopy>(op.operation)) continue;
      q.Require(where.has_value(),ForOfIterationError::kBinding);
      const auto state=counts.find({p->value,where->value});
      // Post-loop copies are ordinary live-out uses, not per-iteration binding
      // commits. Never claim them as protocol members merely by SSA identity.
      if(state==counts.end())continue;
      q.Require(state->second.bits==(OpId{o}==identity.loops[p->value].value?kAdvanced:kValueRead),ForOfIterationError::kBinding);
      q.Require(current[op.result->value]==p,ForOfIterationError::kBinding);
      q.witness.protocol=*p;q.witness.operation=OpId{o};q.Require(op.result->value<g.input.values.size());
      const auto original=g.input.values[op.result->value];q.Require(original.value<input.ssa.Values().size());
      const auto& def=input.ssa.Values()[original.value];
      const auto* site=std::get_if<InstructionValue>(&def.origin);q.Require(site && commit[o] && g.phases[commit[o]->value].input.value==site->instruction.value,ForOfIterationError::kBinding);
      // Result availability must originate in the success value event; copies
      // preserve that result, but their source-slot selection remains deferred.
      q.Require(OpId{o}==identity.loops[p->value].value || std::holds_alternative<ValueCopy>(op.operation),ForOfIterationError::kBinding);
      std::optional<abc::RegisterId> reg;if(const auto* r=std::get_if<abc::RegisterId>(&def.slot))reg=*r;
      out.definitions.push_back({*p,{o},*op.result,{original.value},reg});
    }
    std::pmr::map<std::pair<std::uint32_t,std::uint32_t>,bool> affected(&q.memory);
    std::pmr::map<Query,bool> lineage(&q.memory);std::pmr::deque<Query> lineage_queue(&q.memory);
    const auto mark=[&](Query query){q.Step();if(lineage.find(query)!=lineage.end())return;q.Require(lineage.size()<g.values.size()*kSparseQueriesPerNode,ForOfIterationError::kResourceLimit);lineage.emplace(query,true);lineage_queue.push_back(query);};
    for(const auto& l:identity.loops){q.Step();mark({l.protocol.value,l.key.value});}
    // A high-fanout SSA hub can be visited by several protocol queries. Bound
    // query-edge pairs as well as query-node pairs; a node cap alone would hide
    // quadratic propagation on dense joins. Refusal never certifies a subset.
    std::size_t lineage_visits=0;
    const auto lineage_limit=(g.values.size()+g.uses.size())*kSparseQueriesPerNode;
    while(!lineage_queue.empty()) {
      q.Step();const auto query=lineage_queue.front();lineage_queue.pop_front();
      for(auto id=g.values[query.second].first_use;id;id=g.uses[id->value].next){q.Require(lineage_visits<lineage_limit,ForOfIterationError::kResourceLimit);++lineage_visits;q.Step();const auto& use=g.uses[id->value];if(use.life!=ValueLife::kLive)continue;
        if(const auto* phi=std::get_if<ValueId>(&use.owner)){affected.emplace(std::pair{phi->value,query.first},true);mark({query.first,phi->value});}
        else {const auto& op=g.ops[std::get<OpId>(use.owner).value];if(std::holds_alternative<ValueCopy>(op.operation) && op.result)mark({query.first,op.result->value});}
      }
    }
    for(std::uint32_t u=0;u<g.uses.size();++u){q.Step();const auto& use=g.uses[u];if(use.life!=ValueLife::kLive)continue;const auto* phi=std::get_if<ValueId>(&use.owner);if(!phi)continue;
      auto p=affected.lower_bound({phi->value,0});for(;p!=affected.end() && p->first.first==phi->value;++p){q.Step();const auto* value=std::get_if<ValueId>(&use.operand);q.Require(value && use.incoming && std::holds_alternative<EdgeId>(*use.incoming),ForOfIterationError::kBinding);q.Require(out.phis.size()<out.phis.capacity(),ForOfIterationError::kResourceLimit);out.phis.push_back({{p->first.second},*phi,{u},std::get<EdgeId>(*use.incoming),*value});}
    }
    out.allocated_bytes=out.iterations.capacity()*sizeof(ForOfIteration)+out.definitions.capacity()*sizeof(ForOfKeyDefinition)+out.phis.capacity()*sizeof(ForOfKeyPhi)+out.references.capacity()*sizeof(ForOfReference);
    out.peak_bytes=q.memory.Peak();out.work=q.initial-q.left;return out;
  }catch(const ForOfIterationFailure& e){return e;}catch(ControlError e){return ForOfIterationFailure{e==ControlError::kWorkLimit?ForOfIterationError::kWorkLimit:e==ControlError::kResourceLimit?ForOfIterationError::kResourceLimit:ForOfIterationError::kCorrespondence};}
  catch(ExceptionControlError error){return ForOfIterationFailure{
      error==ExceptionControlError::kResourceLimit?ForOfIterationError::kResourceLimit:
      error==ExceptionControlError::kWorkLimit?ForOfIterationError::kWorkLimit:ForOfIterationError::kCorrespondence};}
  catch(const std::bad_alloc&){return ForOfIterationFailure{ForOfIterationError::kResourceLimit};}
  catch(const std::length_error&){return ForOfIterationFailure{ForOfIterationError::kResourceLimit};}
}
std::variant<std::uint64_t,ForOfIterationFailure> VerifyIterationProof(
    const abc::MethodBody& b,const analysis::ValueProgram& g,const analysis::PhasedValueInput& i,
    const ExceptionPlan& r,const ExceptionControl& c,const VerifiedProtocolRegionOwnership& o,
    SourceContract s,const ForOfIdentityIndex& x,const ForOfIterationProof& p,analysis::SemanticBudget q,
    IdentityCheck identity_check){
  auto rebuilt=Analyze(b,g,i,r,c,o,s,x,q,true,identity_check);if(const auto* f=std::get_if<ForOfIterationFailure>(&rebuilt))return *f;
  const auto& expected=std::get<ForOfIterationProof>(rebuilt);const auto cost=expected.iterations.size()+expected.definitions.size()+expected.phis.size()+expected.references.size()+1;
  if(cost>q.work-expected.work)return ForOfIterationFailure{ForOfIterationError::kWorkLimit};
  if(p.revision!=g.revision || p.cfg_revision!=g.cfg_revision || p.iterations!=expected.iterations || p.definitions!=expected.definitions || p.phis!=expected.phis || p.references!=expected.references)return ForOfIterationFailure{ForOfIterationError::kCorrespondence};
  return expected.work+cost;
}
}
std::variant<std::vector<ForOfReference>,ForOfIterationFailure> ProveOriginalForOfReferences(
    const analysis::ValueProgram& g,const ForOfIdentityIndex& identity,const CloseCompletionSummary& summary,
    analysis::SemanticBudget budget) {
  try {
    Quota q(budget);
    q.Require(g.revision==identity.revision && g.cfg_revision==identity.cfg_revision &&
        g.revision==summary.revision && g.cfg_revision==summary.cfg_revision,ForOfIterationError::kIdentity);
    std::vector<ForOfReference> references;
    const PhasePredecessors predecessors(g, q);
    GroundReferences(g,identity,summary,predecessors,{},q,false,references);
    return references;
  } catch(const ForOfIterationFailure& f){return f;}
    catch(const std::bad_alloc&){return ForOfIterationFailure{ForOfIterationError::kResourceLimit};}
    catch(const std::length_error&){return ForOfIterationFailure{ForOfIterationError::kResourceLimit};}
}
std::variant<ForOfIterationProof,ForOfIterationFailure> ProveForOfIterations(
    const abc::MethodBody& b,const analysis::ValueProgram& g,const analysis::PhasedValueInput& i,
    const ExceptionPlan& r,const ExceptionControl& c,const VerifiedProtocolRegionOwnership& o,
    SourceContract s,const ForOfIdentityIndex& x,analysis::SemanticBudget q){return Analyze(b,g,i,r,c,o,s,x,q,false);}
std::variant<std::uint64_t,ForOfIterationFailure> VerifyForOfIterations(
    const abc::MethodBody& b,const analysis::ValueProgram& g,const analysis::PhasedValueInput& i,
    const ExceptionPlan& r,const ExceptionControl& c,const VerifiedProtocolRegionOwnership& o,
    SourceContract s,const ForOfIdentityIndex& x,const ForOfIterationProof& p,analysis::SemanticBudget q){
  return VerifyIterationProof(b,g,i,r,c,o,s,x,p,q,IdentityCheck::kFresh);
}
std::variant<ForOfIterationProof, ForOfIterationFailure> ForOfEvaluationProofs::ProveIterations(
    analysis::SemanticBudget budget) const {
  return Analyze(input_.body, graph_, input_.input, input_.regions, input_.control,
      input_.ownership, input_.contract, identity_, budget, false, IdentityCheck::kBorrowedFromDerivation);
}
std::variant<std::uint64_t, ForOfIterationFailure> ForOfEvaluationProofs::VerifyIterations(
    const ForOfIterationProof& proof, analysis::SemanticBudget budget) const {
  // The reverse worklist still independently verifies the iteration proof.
  return VerifyIterationProof(input_.body, graph_, input_.input, input_.regions,
      input_.control, input_.ownership, input_.contract, identity_, proof, budget,
      IdentityCheck::kBorrowedFromDerivation);
}
}
