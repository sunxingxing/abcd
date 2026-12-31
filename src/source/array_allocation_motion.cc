// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "array_allocation_motion.h"
#include "array_initialization.h"
#include "tree_checks.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_flow.h"
#include "../analysis/value_phi.h"
#include "abcd/analysis/value_simplify.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <numeric>
#include <tuple>
namespace abcd::source {
namespace {
using namespace analysis;
void Need(bool value) { RequireTree(value, TreeStructureError::kOwnership); }
struct MotionBlock {
  bool cyclic = false;
  bool join = false;
};
// Same iterative Kosaraju method as flow_cycles.cc, adapted to normal SSA
// blocks. A noncyclic block executes at most once per invocation. Cyclic sites
// need a separate per-iteration lifetime proof and are deliberately not moved.
std::vector<MotionBlock> MotionBlocks(const ValueProgram& g) {
  const auto n=g.blocks.size();
  std::vector<std::uint32_t> incoming, previous, finished, component;
  std::vector<std::uint8_t> seen;
  std::vector<MotionBlock> blocks;
  incoming.resize(n+1);previous.resize(g.edges.size());finished.resize(n);
  component.resize(n);seen.resize(n);blocks.resize(n);
  for(const auto& e:g.edges){Need(e.source.value<n&&e.target.value<n);++incoming[e.target.value+1];}
  for(std::size_t i=1;i<=n;++i){incoming[i]+=incoming[i-1];}
  for(const auto& e:g.edges){previous[incoming[e.target.value]++]=e.source.value;}
  for(std::size_t i=n;i;--i){incoming[i]=incoming[i-1];}incoming[0]=0;
  struct Frame {std::uint32_t block, next;};std::vector<Frame> stack;stack.resize(n);
  std::size_t count=0;
  for(std::uint32_t root=0;root<n;++root){
    if(seen[root])continue;std::size_t depth=1;seen[root]=1;stack[0]={root,0};
    while(depth){auto& f=stack[depth-1];const auto& b=g.blocks[f.block];
      if(f.next==b.edge_count){finished[count++]=f.block;--depth;continue;}
      const auto target=g.edges[b.first_edge.value+f.next++].target.value;
      if(seen[target])continue;seen[target]=1;stack[depth++]={target,0};
    }
  }
  std::fill(seen.begin(),seen.end(),0);
  while(count){const auto root=finished[--count];if(seen[root])continue;
    std::size_t head=0,size=1;component[0]=root;seen[root]=1;
    while(head<size){const auto b=component[head++];
      for(auto i=incoming[b];i<incoming[b+1];++i){const auto p=previous[i];if(seen[p])continue;seen[p]=1;component[size++]=p;}
    }
    bool cycle=size>1;const auto& block=g.blocks[root];
    for(std::uint32_t i=0;i<block.edge_count;++i){cycle|=g.edges[block.first_edge.value+i].target.value==root;}
    for (std::size_t i = 0; i < size; ++i) {
      const auto id = component[i];
      blocks[id] = {cycle, incoming[id + 1] - incoming[id] > 1};
    }
  }
  return blocks;
}
struct Ancestors {
  std::size_t n, levels;
  std::vector<std::uint32_t> up, depth;
  std::vector<std::optional<WorkBlockId>> joins;
  Ancestors(const DominatorTree& tree, std::span<const MotionBlock> blocks):n(tree.nodes.size()),levels(std::bit_width(n)){
    Need(n&&n<=std::numeric_limits<std::uint32_t>::max());
    up.resize(n*levels);depth.resize(n);joins.resize(n);
    std::vector<std::uint32_t> order;order.resize(n);
    for(std::uint32_t i=0;i<n;++i){Need(tree.nodes[i].begin&&tree.nodes[i].begin<=n);order[tree.nodes[i].begin-1]=i;up[i]=tree.nodes[i].parent?tree.nodes[i].parent->value:i;}
    for (const auto i : order) {
      if (up[i] != i) depth[i] = depth[up[i]] + 1;
      joins[i] = blocks[i].join ? std::optional{WorkBlockId{i}} : joins[up[i]];
    }
    for(std::size_t level=1;level<levels;++level)for(std::size_t i=0;i<n;++i){up[level*n+i]=up[(level-1)*n+up[(level-1)*n+i]];}
  }
  std::uint32_t Common(std::uint32_t a,std::uint32_t b){
    if(depth[a]<depth[b])std::swap(a,b);auto delta=depth[a]-depth[b];
    for(std::size_t l=0;delta;++l,delta>>=1){if(delta&1U)a=up[l*n+a];}
    if(a==b)return a;
    for(auto l=levels;l-->0;){if(up[l*n+a]!=up[l*n+b]){a=up[l*n+a];b=up[l*n+b];}}
    return up[a];
  }
};

// Only operation identities change. Block, edge, origin, and value IDs
// stay valid through this edit, including on a failed publication.
void RemapOperations(ValueProgram& graph, std::span<const OpId> operations) noexcept {
  for (auto& value : graph.values)
    if (auto* origin = std::get_if<OpResult>(&value.origin)) origin->op = operations[origin->op.value];
  for (auto& use : graph.uses)
    if (auto* owner = std::get_if<OpId>(&use.owner)) *owner = operations[owner->value];
  for (auto& exit : graph.exceptional_exits) exit.op = operations[exit.op.value];
  for (auto& site : graph.input.sites)
    if (site) site = operations[site->value];
}

struct MotionSite {
  WorkBlockId block;
  std::uint32_t order;
};

bool Precedes(const ValueOp& operation, MotionSite site, const DominatorTree& dominators) {
  return operation.block == site.block ? operation.order < site.order :
      dominators.Dominates({operation.block.value}, {site.block.value});
}

}
bool BufferedArrayAllocationOnly(const analysis::ValueOp& op) {
  const auto* array = std::get_if<ValueArrayAllocation>(&op.operation);
  // The pinned RuntimeCreateArrayWithBuffer clones the resolved internal
  // array literal. Neither cloning nor copying its backing store dispatches
  // a language property access, constructor, or conversion.
  return array && array->literal && op.normal == LanguageEffect::kAllocation &&
      op.before_throw == LanguageEffect::kAllocation &&
      op.exceptional == ExceptionalCompletion::kMayThrow;
}
std::variant<ArrayAllocationMotion,ArrayMotionError> SinkArrayAllocations(
    analysis::ValueProgram& g,SourceContract contract){
  try{
    ArrayAllocationMotion result;
    if(!IsSourceContract(contract)||kSourceResourceFailures!=ResourceFailureScope::kExcluded)return ArrayMotionError::kInput;
    if(!g.phases.empty()||g.guarded_catches||g.environment_renewal)return result;
    bool needed=false;
    for (const auto& op : g.ops) {
      if (op.life == ValueLife::kLive && std::holds_alternative<ValueArraySpread>(op.operation)) {
        needed = true;
        break;
      }
    }
    if(!needed){return result;}
    auto checked=VerifyValueFlow(g);
    if(const auto* error=std::get_if<ValueAvailabilityError>(&checked))return *error==ValueAvailabilityError::kResourceLimit?ArrayMotionError::kResourceLimit:*error==ValueAvailabilityError::kWorkLimit?ArrayMotionError::kWorkLimit:ArrayMotionError::kInput;
    const auto& flow=std::get<ValueFlowProof>(checked);
    auto identities=AnalyzeValueIdentities(g);
    if(const auto* error=std::get_if<ValueSimplifyError>(&identities))return *error==ValueSimplifyError::kResourceLimit?ArrayMotionError::kResourceLimit:*error==ValueSimplifyError::kWorkLimit?ArrayMotionError::kWorkLimit:ArrayMotionError::kInput;
    const auto& identity=std::get<ValueIdentities>(identities);
    const auto regions = MotionBlocks(g);
    bool any_candidate = false;
    std::vector<std::uint8_t> candidate;candidate.resize(g.ops.size());
    for(std::size_t i=0;i<g.ops.size();++i){const auto& op=g.ops[i];
      const auto* array = std::get_if<ValueArrayAllocation>(&op.operation);
      // RuntimeCreateArrayWithBuffer clones the resolved constant array.
      // Its allocation-only failure is excluded by the source contract.
      const bool resources_only = (op.normal == LanguageEffect::kAllocation &&
          op.before_throw == LanguageEffect::kNone && op.exceptional == ExceptionalCompletion::kImpossible) ||
          BufferedArrayAllocationOnly(op);
      candidate[i] = op.life == ValueLife::kLive && array && op.result && op.use_count == 0 &&
          resources_only && !regions[op.block.value].cyclic;
      any_candidate |= candidate[i] != 0;
    }
    if (!any_candidate) return result;
    // One canonical census, only if a late input or dependency actually
    // needs to distinguish a shared pure result from a private one.
    std::vector<std::uint8_t> observations;
    const auto index_observations = [&] {
      observations.resize(g.values.size());
      for (const auto& use : g.uses) {
        const auto* value = std::get_if<ValueId>(&use.operand);
        if (!value || use.life != ValueLife::kLive) continue;
        const auto canonical = identity.canonical[value->value];
        if (const auto* owner = std::get_if<OpId>(&use.owner)) {
          const auto& op = g.ops[owner->value];
          if (op.life != ValueLife::kLive || (op.result && CanErasePureOp(op) &&
              std::holds_alternative<ValueCopy>(op.operation) &&
              identity.canonical[op.result->value] == canonical)) continue;
        } else if (identity.canonical[std::get<ValueId>(use.owner).value] == canonical) {
          continue;
        }
        auto& count = observations[canonical.value];
        if (count < 2) ++count;
      }
    };
    const auto shared_pure = [&](ValueId value) {
      const auto* origin = std::get_if<OpResult>(&g.values[value.value].origin);
      if (!origin || !CanErasePureOp(g.ops[origin->op.value])) return false;
      if (observations.empty()) index_observations();
      return observations[value.value] > 1;
    };
    // An unavailable spread source may need a new allocation position. A late
    // shared pure result also needs a retained value outside the literal. Only
    // the allocation moves; the use and dependency bounds still govern it.
    constexpr std::uint8_t kLate = 2;
    bool any_late = false;
    for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
      const auto& op = g.ops[i];
      if (op.life != ValueLife::kLive) continue;
      const auto operand = ArrayInitializationOperand(g, OpId{i});
      if (!operand) continue;
      Need(op.use_count && operand->value - op.first_use.value < op.use_count);
      const auto* destination=std::get_if<ValueId>(&g.uses[op.first_use.value].operand);
      const auto* source=std::get_if<ValueId>(&g.uses[operand->value].operand);
      if(!destination||!source)continue;
      const auto* origin=std::get_if<OpResult>(&g.values[identity.canonical[destination->value].value].origin);
      if(!origin||!candidate[origin->op.value])continue;
      const auto value = identity.canonical[source->value];
      if (candidate[origin->op.value] == kLate) continue;
      const auto& allocation = g.ops[origin->op.value];
      if (ValueAvailableAt(g, flow.dominators, value, allocation.block, allocation.order)) continue;
      if (!std::holds_alternative<ValueArraySpread>(op.operation) && !shared_pure(value)) continue;
      candidate[origin->op.value] = kLate;
      any_late = true;
    }
    if (!any_late) return result;
    Ancestors ancestors(flow.dominators, regions);
    std::vector<std::optional<WorkBlockId>> targets(g.ops.size());
    const auto allocation=[&](const OperandUse& use)->std::optional<OpId>{
      const auto* value=std::get_if<ValueId>(&use.operand);if(!value||use.life!=ValueLife::kLive)return {};
      const auto canonical=identity.canonical[value->value];const auto* origin=std::get_if<OpResult>(&g.values[canonical.value].origin);
      if (!origin || candidate[origin->op.value] != kLate) return {};
      if(const auto* owner=std::get_if<OpId>(&use.owner)){
        const auto& op=g.ops[owner->value];if(op.life!=ValueLife::kLive)return {};
      }
      return origin->op;
    };
    const auto block_of=[&](const OperandUse& use){
      if(const auto* op=std::get_if<OpId>(&use.owner))return g.ops[op->value].block;
      Need(use.incoming.has_value());const auto* edge=std::get_if<EdgeId>(&*use.incoming);Need(edge);return g.edges[edge->value].source;
    };
    for(const auto& use:g.uses){const auto id=allocation(use);if(!id)continue;const auto b=block_of(use);auto& target=targets[id->value];target=target?WorkBlockId{ancestors.Common(target->value,b.value)}:b;}
    std::vector<std::uint32_t> orders;orders.resize(g.ops.size());
    for(std::size_t i=0;i<targets.size();++i){if(!targets[i])continue;const auto& b=g.blocks[targets[i]->value];Need(b.op_count);orders[i]=b.op_count-1;}
    for(const auto& use:g.uses){const auto id=allocation(use);if(!id||!targets[id->value]||block_of(use)!=*targets[id->value])continue;
      if(const auto* op=std::get_if<OpId>(&use.owner))orders[id->value]=std::min(orders[id->value],g.ops[op->value].order);
    }
    // Keep the evaluation dependencies of each construction after its fresh
    // allocation. This preserves native expression ownership when sinking;
    // moving the allocation past a getter would turn that getter into a snapshot.
    // Shared dependency forests stay at their original placement, bounding the
    // traversal to one visit per operation rather than one walk per allocation.
    struct Dependency { OpId operation, array; };
    std::vector<Dependency> pending; pending.resize(g.ops.size());
    std::vector<std::optional<OpId>> dependency_owner; dependency_owner.resize(g.ops.size());
    std::vector<std::uint8_t> retain, incompatible_joins;
    std::vector<std::optional<WorkBlockId>> late_join;
    retain.resize(g.ops.size()); late_join.resize(g.ops.size());
    incompatible_joins.resize(g.ops.size());
    std::size_t pending_count=0;
    bool has_late_join = false;
    bool has_late_element = false;
    const auto require_join = [&](OpId array, WorkBlockId block) {
      has_late_join = true;
      auto& join = late_join[array.value];
      if (!join || flow.dominators.Dominates({join->value}, {block.value})) join = block;
      else if (!flow.dominators.Dominates({block.value}, {join->value})) incompatible_joins[array.value] = 1;
    };
    // A completed element can be available at its definition while its
    // internal field evaluation crosses a join invisible to the value use
    // chain. A dominating join survives pure block splitting and is only a
    // motion opportunity. The original use and activation checks still apply.
    const auto element_join = [&](OpId array, OpId definition) -> std::optional<WorkBlockId> {
      const auto& op = g.ops[definition.value];
      const auto& original = g.ops[array.value];
      const auto join = ancestors.joins[op.block.value];
      if (!join || *join == original.block ||
          !flow.dominators.Dominates({original.block.value}, {join->value})) return {};
      const auto* value = std::get_if<ValueId>(&g.uses[op.first_use.value + 1].operand);
      if (!value || ValueAvailableAt(g, flow.dominators,
                        identity.canonical[value->value], original.block, original.order)) return {};
      return join;
    };
    const auto constrain=[&](OpId array,OpId dependency){
      const auto& op=g.ops[dependency.value];auto& target=targets[array.value];
      Need(target.has_value());const auto common=WorkBlockId{ancestors.Common(target->value,op.block.value)};
      if(common!=*target){target=common;orders[array.value]=g.blocks[common.value].op_count-1;}
      if(common==op.block)orders[array.value]=std::min(orders[array.value],op.order);
    };
    const auto dependency=[&](OpId array,const OperandUse& use){
      const auto* value=std::get_if<ValueId>(&use.operand);if(!value)return;
      const auto canonical=identity.canonical[value->value];
      const auto& original=g.ops[array.value];
      if(ValueAvailableAt(g,flow.dominators,canonical,original.block,original.order))return;
      const auto& definition = g.values[canonical.value].origin;
      if (const auto* phi = std::get_if<PhiDefinition>(&definition)) require_join(array, phi->block);
      const auto* origin=std::get_if<OpResult>(&definition);
      if(!origin||origin->op==array)return;
      // A shared pure producer must stay at its original definition. The
      // literal may read it only if it is available at the new allocation;
      // array initialization rechecks that fact and its original use census.
      if (shared_pure(canonical)) return;
      constrain(array,origin->op);
      auto& owner=dependency_owner[origin->op.value];
      if(owner){if(*owner!=array){retain[owner->value]=1;retain[array.value]=1;}return;}
      owner=array;Need(pending_count<pending.size());pending[pending_count++]={origin->op,array};
    };
    for(const auto& use:g.uses){const auto array=allocation(use);if(!array)continue;
      const auto* user=std::get_if<OpId>(&use.owner);if(!user)continue;
      // Only construction writes evaluate element inputs. An observing call or
      // return consumes the completed array and does not own its dependencies.
      const auto& op=g.ops[user->value];
      if(use.role!=OperandRole::kDestination&&use.role!=OperandRole::kBase)continue;
      has_late_element |= use.role == OperandRole::kBase &&
          PrivateArrayIndexDefinition(g, *user) && element_join(*array, *user).has_value();
      for(std::uint32_t i=0;i<op.use_count;++i)dependency(*array,g.uses[op.first_use.value+i]);
    }
    for(std::size_t i=0;i<pending_count;++i){const auto item=pending[i];
      const auto& op=g.ops[item.operation.value];
      for(std::uint32_t n=0;n<op.use_count;++n)dependency(item.array,g.uses[op.first_use.value+n]);
    }

    // At a late join, keep every operand at its original point. The same
    // private motion covers an allocation alone or with its early own writes.
    // Actual observations constrain the target,
    // including surviving copies, phi edges, length reads and escapes.
    std::vector<std::optional<MotionSite>> private_destinations;
    std::vector<std::optional<OpId>> first_write, last_write;
    std::vector<std::optional<OpId>> before,next;before.resize(g.ops.size());next.resize(g.ops.size());
    std::vector<std::uint8_t> moved;moved.resize(g.ops.size());
    if (has_late_join || has_late_element) {
      std::vector<std::optional<OpId>> private_writes;
      private_writes.resize(g.ops.size());
      const auto begins_before = [&](OpId operation, MotionSite site) {
        return Precedes(g.ops[operation.value], site, flow.dominators);
      };
      const auto include = [&](std::optional<MotionSite>& target, MotionSite use) {
        if (!target) { target = use; return; }
        const auto common = WorkBlockId{ancestors.Common(target->block.value, use.block.value)};
        const auto count = g.blocks[common.value].op_count;
        auto order = count ? count - 1 : 0;
        if (target->block == common) order = std::min(order, target->order);
        if (use.block == common) order = std::min(order, use.order);
        target = MotionSite{common, order};
      };
      std::vector<std::optional<MotionSite>> spreads;
      spreads.resize(g.ops.size()); private_destinations.resize(g.ops.size());
      for (const auto& use : g.uses) {
        const auto array = allocation(use);
        const auto* operation = std::get_if<OpId>(&use.owner);
        if (!array || !operation || use.role != OperandRole::kDestination) continue;
        const auto& op = g.ops[operation->value];
        if (std::holds_alternative<ValueArraySpread>(op.operation)) include(spreads[array->value], {op.block, op.order});
      }
      // Only writes before the common spread frontier are prefix members.
      // Indexed suffix writes keep their original ordering after iteration.
      for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
        const OpId id{i};
        const auto& op = g.ops[i];
        if (op.life != ValueLife::kLive || regions[op.block.value].cyclic ||
            !PrivateArrayIndexDefinition(g, id)) continue;
        const auto array = allocation(g.uses[op.first_use.value]);
        if (!array || !spreads[array->value] || !begins_before(id, *spreads[array->value])) continue;
        private_writes[i] = array;
        if (has_late_element) {
          if (const auto join = element_join(*array, id)) require_join(*array, *join);
        }
      }
      for (const auto& use : g.uses) {
        const auto array = allocation(use); if (!array) continue;
        if (!late_join[array->value] || incompatible_joins[array->value]) continue;
        const auto block = block_of(use);
        const auto* operation = std::get_if<OpId>(&use.owner);
        if (operation && use.role == OperandRole::kBase && private_writes[operation->value] == array) continue;
        const auto count = g.blocks[block.value].op_count;
        include(private_destinations[array->value], {block, operation ? g.ops[operation->value].order : count ? count - 1 : 0});
      }
      for (std::size_t i = 0; i < private_destinations.size(); ++i) {
        auto& at = private_destinations[i];
        if (!at) continue;
        // Keep a nested array's choice inside its initialization when an
        // earlier sibling already anchors the outer array before this one.
        // Sinking only the child to the join would expose the predicate
        // between that sibling and the first event of the inner literal.
        if (const auto outer = dependency_owner[i]; outer && !late_join[outer->value] &&
            targets[outer->value] == g.ops[i].block && orders[outer->value] < g.ops[i].order &&
            at->block != g.ops[i].block) {
          retain[i] = 1;
          at.reset();
          continue;
        }
        if (!g.blocks[at->block.value].op_count || regions[at->block.value].cyclic ||
            !begins_before(OpId{static_cast<std::uint32_t>(i)}, *at) ||
            !flow.dominators.Dominates({late_join[i]->value}, {at->block.value})) at.reset();
      }
      std::vector<OpId> ordered;
      ordered.resize(g.ops.size()); std::size_t count = 0;
      for (std::uint32_t i = 0; i < g.ops.size(); ++i) {
        const auto array = private_writes[i]; if (!array) continue;
        const auto& op = g.ops[i]; auto& at = private_destinations[array->value];
        if (!at) continue;
        const auto& stored = g.uses[op.first_use.value + 1].operand;
        const auto* value = std::get_if<ValueId>(&stored);
        // All first observations must follow every original prefix write.
        // Acyclic source/target sites retain one activation. Verify the raw
        // stored operand, since an alias's original read may still be live.
        if (!begins_before(OpId{i}, *at) ||
            (value && !ValueAvailableAt(g, flow.dominators, *value, at->block, at->order))) {
          at.reset(); continue;
        }
        ordered[count++] = OpId{i};
      }
      ordered.resize(count);
      const auto key = [&](OpId id) {
        const auto& op = g.ops[id.value];
        return std::tuple{flow.dominators.nodes[op.block.value].begin, op.order};
      };
      std::sort(ordered.begin(), ordered.end(), [&](OpId a, OpId b) { return key(a) < key(b); });
      first_write.resize(g.ops.size()); last_write.resize(g.ops.size());
      for (const auto write : ordered) {
        const auto array = private_writes[write.value]->value;
        if (!private_destinations[array]) continue;
        if (last_write[array]) next[last_write[array]->value] = write;
        else first_write[array] = write;
        last_write[array] = write;
        moved[write.value] = 1;
      }
    }
    for (std::size_t i = g.ops.size(); i-- > 0;) {
      if (!targets[i]) continue;
      OpId tail{static_cast<std::uint32_t>(i)};
      MotionSite at{*targets[i], orders[i]};
      const auto& op = g.ops[i];
      if (!private_destinations.empty() && private_destinations[i]) {
        at = *private_destinations[i];
        if (first_write[i]) {
          next[i] = first_write[i]; tail = *last_write[i];
        } else if (at.block == op.block && at.order == op.order + 1) continue;
      } else if (retain[i] || regions[at.block.value].cyclic ||
          !Precedes(op, at, flow.dominators) || (at.block == op.block && at.order == op.order + 1)) continue;
      const auto anchor = g.blocks[at.block.value].first_op.value + at.order;
      Need(anchor != i);
      next[tail.value] = before[anchor]; before[anchor] = OpId{static_cast<std::uint32_t>(i)};
      moved[i] = 1; ++result.moved;
    }
    if(!result.moved){return result;}
    Need(g.revision.value<std::numeric_limits<std::uint64_t>::max());
    std::vector<ValueOp> ops;
    std::vector<WorkBlock> blocks;
    std::vector<OpId> forward, reverse;
    ops.resize(g.ops.size());
    blocks.resize(g.blocks.size());
    forward.resize(g.ops.size());
    reverse.resize(g.ops.size());
    std::size_t cursor = 0;
    for (std::size_t b = 0; b < g.blocks.size(); ++b) {
      blocks[b] = g.blocks[b];
      blocks[b].first_op = OpId{static_cast<std::uint32_t>(cursor)};
      blocks[b].op_count = 0;
      const auto append = [&](OpId old) {
        Need(cursor < ops.size());
        forward[old.value] = OpId{static_cast<std::uint32_t>(cursor)};
        reverse[cursor] = old;
        ops[cursor] = g.ops[old.value];
        ops[cursor].block = WorkBlockId{static_cast<std::uint32_t>(b)};
        ops[cursor++].order = blocks[b].op_count++;
      };
      const auto& block = g.blocks[b];
      for (std::uint32_t o = 0; o < block.op_count; ++o) {
        const OpId id{block.first_op.value + o};
        for (auto at = before[id.value]; at; at = next[at->value]) append(*at);
        if (!moved[id.value]) append(id);
      }
    }
    Need(cursor == g.ops.size());
    for (std::uint32_t i = 0; i < forward.size(); ++i) {
      Need(reverse[forward[i].value] == OpId{i});
    }

    // This method still owns the unpublished graph exclusively. The candidate
    // borrows its unchanged topology and use chains in place. Reserve rollback
    // visits before editing so any verifier failure restores original IDs.
    for (const auto site : g.input.sites) {
      Need(!site || site->value < forward.size());
    }
    g.blocks.swap(blocks);
    g.ops.swap(ops);
    RemapOperations(g, forward);
    ++g.revision.value;
    try {
      const auto verified = VerifyValueFlow(g);
      if (const auto* error = std::get_if<ValueAvailabilityError>(&verified))
        throw *error == ValueAvailabilityError::kResourceLimit ? ArrayMotionError::kResourceLimit :
            *error == ValueAvailabilityError::kWorkLimit ? ArrayMotionError::kWorkLimit : ArrayMotionError::kInput;
      const auto& availability = std::get<ValueFlowProof>(verified);
    } catch (...) {
      --g.revision.value;
      RemapOperations(g, reverse);
      g.ops.swap(ops);
      g.blocks.swap(blocks);
      throw;
    }
    return result;
  } catch (ArrayMotionError error) {
    return error;
  } catch(TreeStructureError e){return e==TreeStructureError::kResourceLimit?ArrayMotionError::kResourceLimit:e==TreeStructureError::kWorkLimit?ArrayMotionError::kWorkLimit:ArrayMotionError::kInput;}
  catch(const std::bad_alloc&){return ArrayMotionError::kResourceLimit;}
  catch(const std::length_error&){return ArrayMotionError::kResourceLimit;}
}
}
